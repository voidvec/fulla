#include "../utils/TokenCacheInvalidation.h"
#include <fulla/drogon/services/PasswordResetService.h>
#include <fulla/identity/ISessionStore.h>
#include <mutex>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/validation/RuleSet.h>

#include <fulla/storage/postgres/models/PasswordResetTokens.h>
#include <fulla/storage/postgres/models/Users.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/services/EmailTemplateService.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/common/utils/EmailNormalizer.h>
#include <fulla/drogon/utils/EmailService.h>
#include <fulla/drogon/utils/PasswordHasher.h>

#include <drogon/drogon.h>

#include <chrono>

namespace fulla::drogon::services
{

namespace
{
using fulla::common::error::Error;
using fulla::common::result::Result;

std::mutex g_passwordResetSessionStoreMu;
std::shared_ptr<fulla::identity::ISessionStore> g_passwordResetSessionStore;

std::shared_ptr<fulla::identity::ISessionStore> getPasswordResetSessionStore()
{
    std::lock_guard<std::mutex> lock(g_passwordResetSessionStoreMu);
    return g_passwordResetSessionStore;
}

void respondError(
  const ::drogon::HttpRequestPtr &req,
  const PasswordResetService::ResponseCallback &cb,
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

::drogon::orm::DbClientPtr getDbOrRespond(
  const ::drogon::HttpRequestPtr &req,
  const PasswordResetService::ResponseCallback &cb
)
{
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
}  // namespace

using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;

// ---- shared value-returning step primitives (Pilot 1 / CR-3.1) ----

void PasswordResetService::setSessionStore(std::shared_ptr<fulla::identity::ISessionStore> store)
{
    std::lock_guard<std::mutex> lock(g_passwordResetSessionStoreMu);
    g_passwordResetSessionStore = std::move(store);
}

void PasswordResetService::findActiveUserIdByEmail(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &normalizedEmail,
  std::function<void(Result<int32_t>)> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void(Result<int32_t>)>>(std::move(cb));
    try
    {
        Criteria crit =
          Criteria(Users::Cols::_email, CompareOperator::EQ, normalizedEmail) &&
          Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull);
        Mapper<Users> mapper(db);
        mapper.findOne(
          crit,
          [sharedCb](const Users &user) { (*sharedCb)(Result<int32_t>::ok(user.getValueOfId())); },
          [sharedCb](const DrogonDbException &e) {
              (*sharedCb)(Result<int32_t>::err(
                Error::fromCode("DB_QUERY_ERROR", e.base().what())
              ));
          }
        );
    }
    catch (const std::exception &e)
    {
        (*sharedCb)(Result<int32_t>::err(Error::fromCode("DB_QUERY_ERROR", e.what())));
    }
    catch (...)
    {
        (*sharedCb)(Result<int32_t>::err(
          Error::fromCode("DB_QUERY_ERROR", "Users Mapper construction failed")
        ));
    }
}

void PasswordResetService::insertResetToken(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  const std::string &tokenHash,
  int64_t expiresAt,
  std::function<void(Result<bool>)> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void(Result<bool>)>>(std::move(cb));
    try
    {
        PasswordResetTokens resetToken;
        resetToken.setTokenHash(tokenHash);
        resetToken.setUserId(userId);
        resetToken.setExpiresAt(expiresAt);

        Mapper<PasswordResetTokens>(db).insert(
          resetToken,
          [sharedCb](const PasswordResetTokens &) { (*sharedCb)(Result<bool>::ok(true)); },
          [sharedCb](const DrogonDbException &e) {
              (*sharedCb)(Result<bool>::err(
                Error::fromCode("DB_QUERY_ERROR", e.base().what())
              ));
          }
        );
    }
    catch (const std::exception &e)
    {
        (*sharedCb)(Result<bool>::err(Error::fromCode("DB_QUERY_ERROR", e.what())));
    }
    catch (...)
    {
        (*sharedCb)(Result<bool>::err(
          Error::fromCode("DB_QUERY_ERROR", "PasswordResetTokens Mapper construction failed")
        ));
    }
}

void PasswordResetService::consumeResetToken(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &tokenHash,
  int64_t nowEpochSec,
  std::function<void(Result<int32_t>)> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void(Result<int32_t>)>>(std::move(cb));
    // UPDATE...RETURNING is a documented raw-SQL exemption
    db->execSqlAsync(
      "UPDATE password_reset_tokens SET used = true "
      "WHERE token_hash = $1 AND used = false AND expires_at > $2 "
      "RETURNING user_id",
      [sharedCb](const ::drogon::orm::Result &r) {
          if (r.empty())
          {
              (*sharedCb)(Result<int32_t>::err(Error::fromCode(
                "VALIDATION_RESET_TOKEN_INVALID",
                "password-reset confirm: token is invalid, expired, or already used"
              )));
              return;
          }
          (*sharedCb)(Result<int32_t>::ok(r[0]["user_id"].as<int32_t>()));
      },
      [sharedCb](const DrogonDbException &e) {
          (*sharedCb)(Result<int32_t>::err(Error::fromCode(
            "DB_QUERY_ERROR", std::string("Reset token lookup failed: ") + e.base().what()
          )));
      },
      tokenHash,
      nowEpochSec
    );
}

void PasswordResetService::updateUserPassword(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  const std::string &newHash,
  std::function<void(Result<std::string>)> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void(Result<std::string>)>>(std::move(cb));
    try
    {
        Criteria userCrit =
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
          Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull);
        Mapper<Users>(db).findOne(
          userCrit,
          [sharedCb, db, newHash](const Users &user) {
              Users updated = user;
              updated.setPasswordHash(newHash);
              updated.setSalt("");
              std::string publicSub = user.getValueOfPublicSub();

              try
              {
                  Mapper<Users>(db).update(
                    updated,
                    [sharedCb, publicSub = std::move(publicSub)](const size_t) {
                        (*sharedCb)(Result<std::string>::ok(publicSub));
                    },
                    [sharedCb](const DrogonDbException &e) {
                        (*sharedCb)(Result<std::string>::err(Error::fromCode(
                          "DB_QUERY_ERROR",
                          std::string("Failed to update password: ") + e.base().what()
                        )));
                    }
                  );
              }
              catch (const std::exception &e)
              {
                  (*sharedCb)(Result<std::string>::err(Error::fromCode(
                    "DB_QUERY_ERROR", std::string("Failed to update password: ") + e.what()
                  )));
              }
              catch (...)
              {
                  (*sharedCb)(Result<std::string>::err(
                    Error::fromCode("DB_QUERY_ERROR", "Users update Mapper construction failed")
                  ));
              }
          },
          [sharedCb](const DrogonDbException &e) {
              (*sharedCb)(Result<std::string>::err(Error::fromCode(
                "DB_QUERY_ERROR",
                std::string("Failed to find user for password update: ") + e.base().what()
              )));
          }
        );
    }
    catch (const std::exception &e)
    {
        (*sharedCb)(Result<std::string>::err(Error::fromCode(
          "DB_QUERY_ERROR",
          std::string("Failed to find user for password update: ") + e.what()
        )));
    }
    catch (...)
    {
        (*sharedCb)(Result<std::string>::err(
          Error::fromCode("DB_QUERY_ERROR", "Users findOne Mapper construction failed")
        ));
    }
}

void PasswordResetService::revokeAccessTokens(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &publicSub,
  const std::string &userIdStr,
  std::function<void()> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void()>>(std::move(cb));
    // Bulk token revocation: documented raw-SQL exemption
    db->execSqlAsync(
      "UPDATE oauth2_access_tokens SET revoked = true "
      "WHERE (revoked = false OR revoked IS NULL) "
      "AND (user_id = $1 OR user_id = $2) RETURNING token",
      [sharedCb](const ::drogon::orm::Result &r) {
          ::fulla::drogon::utils::invalidateRevokedAccessTokensInRedis(r);
          (*sharedCb)();
      },
      [sharedCb](const DrogonDbException &) { (*sharedCb)(); },
      publicSub,
      userIdStr
    );
}

void PasswordResetService::revokeRefreshTokens(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &publicSub,
  const std::string &userIdStr,
  std::function<void()> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void()>>(std::move(cb));
    // Bulk token revocation: documented raw-SQL exemption
    db->execSqlAsync(
      "UPDATE oauth2_refresh_tokens SET revoked = true "
      "WHERE user_id = $1 OR user_id = $2",
      [sharedCb](const ::drogon::orm::Result &) { (*sharedCb)(); },
      [sharedCb](const DrogonDbException &) { (*sharedCb)(); },
      publicSub,
      userIdStr
    );
}

void PasswordResetService::invalidateOtherResetTokens(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  std::function<void()> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void()>>(std::move(cb));
    db->execSqlAsync(
      "UPDATE password_reset_tokens SET used = true "
      "WHERE user_id = $1 AND used = false",
      [sharedCb](const ::drogon::orm::Result &) { (*sharedCb)(); },
      [sharedCb](const DrogonDbException &) { (*sharedCb)(); },
      userId
    );
}

void PasswordResetService::revokeBrowserSessions(
  const std::string &sessionKey,
  std::function<void()> &&cb
)
{
    auto store = getPasswordResetSessionStore();
    if (store)
    {
        auto sharedCb = std::make_shared<std::function<void()>>(std::move(cb));
        store->revokeAllForUser(
          sessionKey,
          "",
          [sharedCb](fulla::identity::SessionStoreStatus, size_t) { (*sharedCb)(); }
        );
        return;
    }
    cb();
}

// ---- legacy callback orchestrations (frozen twin for CoroSwitch=false) ----

void PasswordResetService::requestReset(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback sharedCb
)
{
    std::string email;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json && json->isObject())
            email = json->get("email", "").asString();
    }
    else
    {
        email = req->getParameter("email");
    }

    if (email.empty())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "password-reset request: email is required"
        );
        return;
    }

    email = ::fulla::common::utils::normalizeEmail(email);

    auto db = getDbOrRespond(req, sharedCb);
    if (!db)
        return;

    findActiveUserIdByEmail(
      db,
      email,
      [sharedCb, email, db, req](Result<int32_t> userRes) {
          Json::Value json;
          json["message"] = "If the email exists, a reset link has been sent";

          if (!userRes.ok())
          {
              LOG_ERROR << "Password reset lookup failed: " << userRes.error().message;
              (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
              return;
          }

          int32_t userId = userRes.value();
          std::string rawToken = ::fulla::drogon::utils::generateSecureToken();
          std::string tokenHash = ::fulla::drogon::utils::hashToken(rawToken);
          auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
          )
                       .count();
          int64_t expiresAt = now + 900;  // 15 minutes

          insertResetToken(
            db,
            userId,
            tokenHash,
            expiresAt,
            [sharedCb, json, rawToken, email, req](Result<bool> insRes) {
                if (!insRes.ok())
                {
                    LOG_ERROR << "Failed to store reset token: " << insRes.error().message;
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                    return;
                }

                const auto &customConfig = ::drogon::app().getCustomConfig();
                std::string frontendUrl = "http://localhost:5173";
                if (customConfig.isMember("frontend") && customConfig["frontend"].isMember("url"))
                    frontendUrl = customConfig["frontend"]["url"].asString();
                std::string resetLink = frontendUrl + "/reset-password?token=" + rawToken;

                EmailTemplateService::send(
                  EmailTemplateService::kKeyPasswordReset,
                  EmailTemplateService::resolveLocale(req),
                  email,
                  {{"reset_link", resetLink}}
                );

                (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
            }
          );
      }
    );
}

void PasswordResetService::confirmReset(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback sharedCb
)
{
    std::string token, newPassword;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json && json->isObject())
        {
            token = json->get("token", "").asString();
            newPassword = json->get("new_password", "").asString();
        }
    }
    else
    {
        token = req->getParameter("token");
        newPassword = req->getParameter("new_password");
    }

    if (token.empty() || newPassword.empty())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "password-reset confirm: token and new_password are required"
        );
        return;
    }

    if (newPassword.length() < fulla::drogon::validation::RuleSet::passwordMinLength())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_PASSWORD_TOO_SHORT",
          "password-reset confirm: password must be at least " +
            std::to_string(fulla::drogon::validation::RuleSet::passwordMinLength()) + " characters"
        );
        return;
    }

    std::string tokenHash = ::fulla::drogon::utils::hashToken(token);
    auto now = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch()
    )
                 .count();

    auto db = getDbOrRespond(req, sharedCb);
    if (!db)
        return;

    consumeResetToken(
      db,
      tokenHash,
      now,
      [sharedCb, newPassword, db, req](Result<int32_t> tokenRes) {
          if (!tokenRes.ok())
          {
              respondError(req, sharedCb, tokenRes.error().code, tokenRes.error().message);
              return;
          }

          int32_t userId = tokenRes.value();
          std::string newHash;
          try
          {
              newHash = ::fulla::common::utils::PasswordHasher::hash(newPassword);
          }
          catch (const std::exception &e)
          {
              respondError(
                req, sharedCb, "INTERNAL_ERROR", std::string("Password hashing failed: ") + e.what()
              );
              return;
          }

          updateUserPassword(
            db,
            userId,
            newHash,
            [sharedCb, req, db, userId](Result<std::string> updateRes) {
                if (!updateRes.ok())
                {
                    respondError(req, sharedCb, updateRes.error().code, updateRes.error().message);
                    return;
                }

                const std::string publicSub = updateRes.value();
                const std::string userIdStr = std::to_string(userId);
                const std::string sessionKey = publicSub.empty() ? userIdStr : publicSub;

                auto respond = [sharedCb, req, userId]() {
                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                      ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                      ::fulla::common::observability::audit_events::kPasswordReset,
                      "success",
                      req,
                      std::to_string(userId),
                      "user",
                      std::to_string(userId)
                    );
                    Json::Value json;
                    json["message"] = "Password reset successful";
                    json["note"] = "All existing sessions have been revoked";
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                };

                revokeAccessTokens(
                  db,
                  publicSub,
                  userIdStr,
                  [db, publicSub, userIdStr, userId, req, sessionKey, respond]() {
                      revokeRefreshTokens(
                        db,
                        publicSub,
                        userIdStr,
                        [db, userId, req, sessionKey, respond]() {
                            invalidateOtherResetTokens(
                              db,
                              userId,
                              [req, sessionKey, respond]() {
                                  if (req->session())
                                      req->session()->clear();
                                  revokeBrowserSessions(sessionKey, [respond]() { respond(); });
                              }
                            );
                        }
                      );
                  }
                );
            }
          );
      }
    );
}

}  // namespace fulla::drogon::services
