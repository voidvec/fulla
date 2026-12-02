#include <fulla/drogon/services/RegistrationInvitationService.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/utils/EmailNormalizer.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/storage/postgres/models/RegistrationInvitations.h>
#include <fulla/storage/postgres/models/Users.h>

#include <drogon/drogon.h>
#include <trantor/utils/Date.h>

#include <algorithm>
#include <memory>

namespace ae = ::fulla::common::observability::audit_events;

namespace fulla::drogon::services
{

namespace
{
using namespace ::drogon::orm;
using InvitationModel = ::drogon_model::fulla_db::RegistrationInvitations;
using UserModel = ::drogon_model::fulla_db::Users;
using ResponseCallback = RegistrationInvitationService::ResponseCallback;

// Code TTL defaults (the organization-invitation window, admin-overridable).
constexpr int kDefaultExpiresInHours = 48;
constexpr int kMinExpiresInHours = 1;
constexpr int kMaxExpiresInHours = 24 * 365;
constexpr int kMaxUsesCap = 1000;
// List bound: a page is enough for triage; the audit trail holds history.
constexpr std::size_t kListLimit = 200;

void respondError(
  const ::drogon::HttpRequestPtr &req,
  const ResponseCallback &cb,
  std::string code,
  std::string detailForLog = ""
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb](const ::drogon::HttpResponsePtr &r) { (*cb)(r); },
      std::move(code),
      std::move(detailForLog)
    );
}

bool memoryMode()
{
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    return plugin != nullptr && plugin->getStorageType() == "memory";
}

std::string actorIdOf(const ::drogon::HttpRequestPtr &req)
{
    try
    {
        return req->getAttributes()->get<std::string>("userId");
    }
    catch (...)
    {
        return "";
    }
}

void auditFromRequest(
  const ::drogon::HttpRequestPtr &req,
  const char *action,
  const std::string &targetId,
  const Json::Value &details = Json::Value()
)
{
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    if (!plugin)
        return;
    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
      plugin->getAuditSink(), action, "success", req, actorIdOf(req),
      "registration_invitation", targetId, details
    );
}

::drogon::orm::DbClientPtr getDbOrRespond(
  const ::drogon::HttpRequestPtr &req,
  const ResponseCallback &cb
)
{
    if (memoryMode())
    {
        respondError(
          req, cb, "VALIDATION_RESOURCE_NOT_FOUND",
          "registration invitations require a database"
        );
        return nullptr;
    }
    try
    {
        return ::drogon::app().getDbClient();
    }
    catch (...)
    {
        respondError(req, cb, "DB_CONNECTION_ERROR", "Database unavailable");
        return nullptr;
    }
}

// The admin actor's INTERNAL id (created_by is an FK to users.id); the
// AuthorizationFilter stores the public_sub under "userId" (the dual-form
// contract), so resolve through the users table. Mirrors
// EmailTemplateAdminService::testSend's own-address lookup.
void resolveActorId(
  const ::drogon::orm::DbClientPtr &db,
  const ::drogon::HttpRequestPtr &req,
  const ResponseCallback &cb,
  std::function<void(int32_t)> &&onResolved
)
{
    const std::string adminSub = actorIdOf(req);
    try
    {
        Mapper<UserModel> mapper(db);
        mapper.findOne(
          Criteria(UserModel::Cols::_public_sub, CompareOperator::EQ, adminSub),
          [onResolved = std::move(onResolved)](const UserModel &admin) mutable {
              onResolved(admin.getValueOfId());
          },
          [req, cb](const DrogonDbException &) {
              respondError(
                req, cb, "INTERNAL_ERROR",
                "admin user row unresolvable for invitation creator"
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, cb, "DB_QUERY_ERROR", "admin lookup: Mapper construction failed");
    }
}

Json::Value invitationRowToJson(const InvitationModel &row)
{
    Json::Value json;
    json["id"] = row.getValueOfId();
    // The bound address is the one admin-manageable secret-free field; the
    // code hash never leaves the database.
    json["email"] = row.getValueOfEmail();
    json["max_uses"] = row.getValueOfMaxUses();
    json["used_count"] = row.getValueOfUsedCount();
    json["expires_at"] = row.getValueOfExpiresAt().toDbString();
    json["revoked"] = row.getValueOfRevokedAt().secondsSinceEpoch() != 0;
    json["used_at"] = row.getValueOfUsedAt().secondsSinceEpoch() != 0
                        ? Json::Value(row.getValueOfUsedAt().toDbString())
                        : Json::Value(Json::nullValue);
    json["created_at"] = row.getValueOfCreatedAt().toDbString();
    return json;
}
}  // namespace

namespace
{
// Test seam storage (setInviteOnlyForTesting). Null = config-driven.
std::optional<bool> g_inviteOnlyOverride;
std::mutex g_inviteOnlyMutex;
}

bool RegistrationInvitationService::inviteOnlyEnabled()
{
    {
        std::lock_guard<std::mutex> lock(g_inviteOnlyMutex);
        if (g_inviteOnlyOverride.has_value())
            return *g_inviteOnlyOverride;
    }
    const auto &config = ::drogon::app().getCustomConfig();
    return config.isMember("registration") &&
           config["registration"].isMember("invite_only") &&
           config["registration"]["invite_only"].isBool() &&
           config["registration"]["invite_only"].asBool();
}

void RegistrationInvitationService::setInviteOnlyForTesting(
  std::optional<bool> overrideValue
)
{
    std::lock_guard<std::mutex> lock(g_inviteOnlyMutex);
    g_inviteOnlyOverride = overrideValue;
}

void RegistrationInvitationService::consume(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &rawCode,
  const std::string &registrationEmail,
  std::function<void(bool consumed, int32_t invitationId)> &&done
)
{
    auto sharedCb =
      std::make_shared<std::function<void(bool, int32_t)>>(std::move(done));
    // Conditional UPDATE ... RETURNING (the documented exemption): the
    // WHERE re-checks every validity condition under the row lock -- expiry,
    // revocation, remaining uses AND the bound-address rule (an unbound
    // invitation accepts any registration; a bound one only its exact
    // normalized address) -- so two concurrent registrations with a
    // max_uses=1 code produce exactly one returning row and a mismatched
    // address consumes nothing. The loser is answered before any user row
    // exists. last_used_by is attributed AFTER the registration (the
    // redeeming user row does not exist yet at this point).
    db->execSqlAsync(
      "UPDATE registration_invitations "
      "SET used_count = used_count + 1, used_at = now() "
      "WHERE code_hash = $1 AND revoked_at IS NULL AND expires_at > now() "
      "AND used_count < max_uses "
      "AND (email IS NULL OR email = $2) "
      "RETURNING id",
      [sharedCb](const Result &rows) {
          (*sharedCb)(rows.size() == 1, rows.empty() ? 0 : rows[0]["id"].as<int32_t>());
      },
      [sharedCb](const DrogonDbException &e) {
          LOG_ERROR << "registration invitation consume failed: " << e.base().what();
          (*sharedCb)(false, 0);
      },
      ::fulla::drogon::utils::hashToken(rawCode),
      ::fulla::common::utils::normalizeEmail(registrationEmail)
    );
}

void RegistrationInvitationService::auditRedemption(
  const ::drogon::orm::DbClientPtr &db,
  const ::drogon::HttpRequestPtr &req,
  const std::string &registrationEmail,
  int32_t invitationId
)
{
    // Best-effort attribution + audit. The registration address is unique
    // (idx_users_email_unique), so the lookup resolves exactly the account
    // this invitation created; an address-less registration leaves
    // last_used_by NULL. Mapper + Criteria per db-operations.md; never
    // throws into the caller's flow.
    try
    {
        if (!registrationEmail.empty())
        {
            Mapper<UserModel> userMapper(db);
            userMapper.findOne(
              Criteria(UserModel::Cols::_email, CompareOperator::EQ,
                       ::fulla::common::utils::normalizeEmail(registrationEmail)) &&
                Criteria(UserModel::Cols::_deleted_at, CompareOperator::IsNull),
              [db, invitationId](const UserModel &user) {
                  try
                  {
                      Mapper<InvitationModel> invitationMapper(db);
                      invitationMapper.updateBy(
                        {"last_used_by"},
                        [invitationId](const std::size_t) {},
                        [](const DrogonDbException &e) {
                            LOG_ERROR << "registration invitation attribution update failed: "
                                      << e.base().what();
                        },
                        Criteria(InvitationModel::Cols::_id, CompareOperator::EQ, invitationId),
                        user.getValueOfId()
                      );
                  }
                  catch (...)
                  {
                      LOG_ERROR << "registration invitation attribution: update Mapper failed";
                  }
              },
              [](const DrogonDbException &) {
                  // Best effort: the user row is already durable, so a lost
                  // attribution only leaves last_used_by NULL.
              }
            );
        }
    }
    catch (...)
    {
        LOG_ERROR << "registration invitation attribution: lookup setup failed";
    }
    Json::Value details;
    details["invitation_id"] = invitationId;
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    if (!plugin)
        return;
    // Redemption is not tied to an authenticated session: no actor id, but
    // IP / user agent ride along for abuse triage. Counts only -- the code
    // itself never appears anywhere.
    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
      plugin->getAuditSink(), ae::kRegistrationInvitationUsed, "success", req,
      "", "registration_invitation", std::to_string(invitationId), details
    );
}

void RegistrationInvitationService::compensate(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &rawCode
)
{
    // Return one use after a failed registration. Documented batch UPDATE
    // (the counter adjustment cannot be expressed via Mapper::updateBy's
    // column setter form: GREATEST(...) + timestamp clearing). Best effort:
    // a lost compensation only burns one use; no callback, never throws.
    try
    {
        db->execSqlAsync(
          "UPDATE registration_invitations "
          "SET used_count = GREATEST(used_count - 1, 0), "
          "used_at = CASE WHEN used_count <= 1 THEN NULL ELSE used_at END "
          "WHERE code_hash = $1",
          [](const Result &) {},
          [](const DrogonDbException &e) {
              LOG_ERROR << "registration invitation compensate failed: " << e.base().what();
          },
          ::fulla::drogon::utils::hashToken(rawCode)
        );
    }
    catch (...)
    {
        LOG_ERROR << "registration invitation compensate: exec setup failed";
    }
}

// ---------------------------------------------------------------------------
// Admin surface
// ---------------------------------------------------------------------------

void RegistrationInvitationService::create(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb
)
{
    auto db = getDbOrRespond(req, cb);
    if (!db)
        return;

    auto body = req->getJsonObject();
    if (!body)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "invitation create: JSON body required");
        return;
    }
    if (body->isMember("email") && !(*body)["email"].isString())
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "email must be a string");
        return;
    }
    if (body->isMember("max_uses") && !(*body)["max_uses"].isInt())
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "max_uses must be an integer");
        return;
    }
    if (body->isMember("expires_in_hours") && !(*body)["expires_in_hours"].isInt())
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "expires_in_hours must be an integer");
        return;
    }

    std::string email;
    if (body->isMember("email"))
    {
        email = ::fulla::common::utils::normalizeEmail((*body)["email"].asString());
        if (!email.empty() && email.find('@') == std::string::npos)
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "email is not a valid address");
            return;
        }
    }
    const int maxUses = body->get("max_uses", 1).asInt();
    if (maxUses < 1 || maxUses > kMaxUsesCap)
    {
        respondError(
          req, cb, "VALIDATION_INVALID_INPUT",
          "max_uses must be between 1 and " + std::to_string(kMaxUsesCap)
        );
        return;
    }
    const int expiresHours = body->get("expires_in_hours", kDefaultExpiresInHours).asInt();
    if (expiresHours < kMinExpiresInHours || expiresHours > kMaxExpiresInHours)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "expires_in_hours out of range");
        return;
    }

    resolveActorId(
      db,
      req,
      cb,
      [db, req, cb, email, maxUses, expiresHours](int32_t actorId) mutable {
          // Raw code: single-use secrets are hex tokens (the org-invitation
          // generator); the table stores only its SHA-256.
          const std::string rawCode = ::fulla::drogon::utils::generateSecureToken(16);
          InvitationModel row;
          row.setCodeHash(::fulla::drogon::utils::hashToken(rawCode));
          row.setCreatedBy(actorId);
          if (!email.empty())
              row.setEmail(email);
          row.setMaxUses(maxUses);
          row.setUsedCount(0);
          const int64_t now = ::trantor::Date::now().secondsSinceEpoch();
          row.setExpiresAt(::trantor::Date((now + expiresHours * 3600) * 1000000));
          try
          {
              Mapper<InvitationModel> mapper(db);
              mapper.insert(
                row,
                [req, cb, rawCode, email, maxUses, expiresHours](
                  const InvitationModel &inserted
                ) {
                    Json::Value details;
                    details["email_bound"] = !email.empty();
                    details["max_uses"] = maxUses;
                    details["expires_in_hours"] = expiresHours;
                    auditFromRequest(
                      req, ae::kRegistrationInvitationCreated,
                      std::to_string(inserted.getValueOfId()), details
                    );
                    Json::Value json;
                    json["id"] = inserted.getValueOfId();
                    // The raw code appears exactly once -- here. It is never
                    // stored in clear, logged, or audited.
                    json["code"] = rawCode;
                    json["email"] = inserted.getValueOfEmail();
                    json["max_uses"] = inserted.getValueOfMaxUses();
                    json["expires_at"] = inserted.getValueOfExpiresAt().toDbString();
                    json["message"] = "Invitation created; deliver the code out-of-band";
                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(::drogon::k201Created);
                    (*cb)(resp);
                },
                [req, cb](const DrogonDbException &e) {
                    respondError(
                      req, cb, "DB_QUERY_ERROR",
                      std::string("invitation create failed: ") + e.base().what()
                    );
                }
              );
          }
          catch (...)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "invitation create: Mapper construction failed");
          }
      }
    );
}

void RegistrationInvitationService::list(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb
)
{
    auto db = getDbOrRespond(req, cb);
    if (!db)
        return;
    try
    {
        Mapper<InvitationModel> mapper(db);
        mapper.orderBy(InvitationModel::Cols::_id, SortOrder::DESC)
          .limit(kListLimit)
          .findBy(
            Criteria(InvitationModel::Cols::_id, CompareOperator::GT, 0),
            [req, cb](const std::vector<InvitationModel> &rows) {
                Json::Value json;
                json["status"] = "success";
                Json::Value arr(Json::arrayValue);
                for (const auto &row : rows)
                    arr.append(invitationRowToJson(row));
                json["total"] = static_cast<Json::UInt64>(rows.size());
                json["invitations"] = arr;
                (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
            },
            [req, cb](const DrogonDbException &e) {
                respondError(
                  req, cb, "DB_QUERY_ERROR",
                  std::string("invitation list failed: ") + e.base().what()
                );
            }
          );
    }
    catch (...)
    {
        respondError(req, cb, "DB_QUERY_ERROR", "invitation list: Mapper construction failed");
    }
}

void RegistrationInvitationService::revoke(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &invitationId
)
{
    auto db = getDbOrRespond(req, cb);
    if (!db)
        return;
    int32_t id = 0;
    try
    {
        id = std::stoi(invitationId);
    }
    catch (...)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "invitationId must be an integer");
        return;
    }
    if (id <= 0)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "invitationId must be positive");
        return;
    }

    // Two hops: a missing id is 404; a present-but-revoked id is an
    // idempotent 200 with no audit row. The conditional UPDATE ... RETURNING
    // (the documented exemption) flips revoked_at only for the first caller.
    try
    {
        Mapper<InvitationModel> mapper(db);
        mapper.findOne(
          Criteria(InvitationModel::Cols::_id, CompareOperator::EQ, id),
          [db, req, cb, id](const InvitationModel &row) {
              const bool emailBound = !row.getValueOfEmail().empty();
              db->execSqlAsync(
                "UPDATE registration_invitations "
                "SET revoked_at = now() "
                "WHERE id = $1 AND revoked_at IS NULL "
                "RETURNING id",
                [req, cb, id, emailBound](const Result &rows) {
                    Json::Value json;
                    json["status"] = "success";
                    json["id"] = id;
                    if (rows.empty())
                    {
                        // Already revoked: idempotent success, no audit.
                        json["message"] = "Invitation was already revoked";
                        (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                        return;
                    }
                    Json::Value details;
                    details["email_bound"] = emailBound;
                    auditFromRequest(
                      req, ae::kRegistrationInvitationRevoked, std::to_string(id), details
                    );
                    json["message"] = "Invitation revoked";
                    (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                },
                [req, cb](const DrogonDbException &e) {
                    respondError(
                      req, cb, "DB_QUERY_ERROR",
                      std::string("invitation revoke failed: ") + e.base().what()
                    );
                },
                id
              );
          },
          [req, cb](const DrogonDbException &) {
              respondError(
                req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "invitation not found"
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, cb, "DB_QUERY_ERROR", "invitation revoke: Mapper construction failed");
    }
}

}  // namespace fulla::drogon::services
