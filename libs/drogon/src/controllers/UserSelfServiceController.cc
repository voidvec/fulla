#include "../utils/TokenCacheInvalidation.h"
#include <fulla/drogon/controllers/UserSelfServiceController.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/storage/postgres/models/AuditLogs.h>
#include <fulla/storage/postgres/models/Oauth2AccessTokens.h>
#include <fulla/storage/postgres/models/Oauth2Clients.h>
#include <fulla/storage/postgres/models/Oauth2RefreshTokens.h>
#include <fulla/storage/postgres/models/Oauth2UserConsents.h>
#include <fulla/storage/postgres/models/OrganizationMembers.h>
#include <fulla/storage/postgres/models/Users.h>
#include <fulla/drogon/utils/ClaimMappingValidator.h>

#include <sstream>
#include <fulla/drogon/utils/PasswordHasher.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/SuccessionGuard.h>
#include <fulla/drogon/utils/SessionStoreHelper.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/admin/UserAdminService.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/identity/ISessionStore.h>
#include <drogon/drogon.h>
#include <trantor/utils/Date.h>
#include <chrono>

namespace ae = ::fulla::common::observability::audit_events;

#ifdef WITH_SOCIAL
// B2 social link/unlink: orchestration service + audit sink. The service is
// injected by IdentityAssembly (or SocialMockFixture in tests).
#include <fulla/identity/SocialLinkService.h>
// Shared server-side provider authorize-URL builder (link flow passes a
// one-time #71 state; the login discovery in AuthProvidersController calls
// the same builder statelessly).
#include "SocialAuthorizeUrl.h"
#endif  // WITH_SOCIAL

namespace fulla::drogon::controllers
{

using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;

namespace
{
// Forward an ErrorResponder-built response through a shared callback. Application
// errors are emitted exclusively via the unified ErrorResponder entry point so
// every body is an Error Envelope (Requirement 7.1 / 7.3 / 7.5).
void respondError(
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &cb,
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

namespace openapi = ::fulla::drogon::observability::openapi;

// #43 resource-scope authorization: all /api/me routes require the OIDC
// `profile` scope. NO impliedBy -- a bare `admin` token does NOT satisfy
// these (a self-service request always needs an actual user token, per
// RFC 6749 §3.3 / OIDC Core §5.4).
openapi::EndpointInfo selfServiceEp(
  const char *path, const char *method, const char *summary, const char *description)
{
    openapi::EndpointInfo ep;
    ep.path = path;
    ep.method = method;
    ep.summary = summary;
    ep.description = description;
    ep.tags = {"User Profile"};
    ep.requiresAuth = true;
    ep.requiredScopes = {"profile"};
    // impliedBy intentionally empty (see comment above).
    return ep;
}
}  // namespace

void UserSelfServiceController::initApiDocs()
{
    static std::once_flag docsOnce;
    std::call_once(docsOnce, [] { initApiDocsImpl(); });
}

void UserSelfServiceController::initApiDocsImpl()
{
    openapi::OpenApiGenerator::addEndpoint(
      selfServiceEp("/api/me", "GET", "Get User Profile", "Get current user's profile information."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/profile", "PATCH", "Update User Profile",
      "Update the current user's editable profile fields. Body (JSON, both "
      "keys optional; an absent key leaves the field unchanged, an empty "
      "string clears it): display_name (<=100 chars), avatar_url (https-only, "
      "<=2048 chars)."));
    openapi::OpenApiGenerator::addEndpoint(
      selfServiceEp("/api/me", "DELETE", "Delete Account", "Soft-delete the current user's account."));
    openapi::OpenApiGenerator::addEndpoint(
      selfServiceEp("/api/me/password", "PUT", "Change Password", "Change the current user's password."));
    // P1-3 (#280): claims-mapping source data (self-service).
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/profile/custom-attributes", "GET", "Get Custom Attributes",
      "P1-3 (#280): the caller's custom-attributes document (claims-mapping "
      "source data). Memory deployments answer 404."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/profile/custom-attributes", "PUT", "Replace Custom Attributes",
      "P1-3 (#280): FULL-REPLACE the document. Validation: JSON object, depth "
      "<= 2, serialized <= 8 KiB, keys ^[a-z][a-z0-9_]{0,63}$, prototype-"
      "pollution keys rejected (CUSTOM_ATTRIBUTES_INVALID)."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/authorized-apps", "GET", "List Authorized Apps",
      "List OAuth2 clients authorized by the current user."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/authorized-apps/{clientId}", "DELETE", "Revoke App Authorization",
      "Revoke the current user's authorization for a specific OAuth2 client."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/sessions", "GET", "List Active Sessions",
      "P2-3a: list active browser SSO sessions for the current user."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/sessions/{sessionId}", "DELETE", "Revoke Session",
      "P2-3a: terminate a specific browser SSO session owned by the current user."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/sessions", "DELETE", "Revoke All Sessions",
      "P2-3a: terminate all browser SSO sessions for the current user (optional "
      "exclude_current=true query flag keeps the caller's current session)."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/export", "GET", "Export Personal Data",
      "P3-8 C1 (GDPR Art. 20): export the authenticated user's personal data "
      "(profile, custom attributes, authorized apps, active session summaries, "
      "organization memberships, and up to 200 recent audit events) in a "
      "strict-allowlist JSON document."));
#ifdef WITH_SOCIAL
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/social/links", "GET", "List Linked Social Accounts",
      "List the social provider identities linked to the current user."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/social/links/{provider}/authorize", "POST", "Begin Social Link",
      "Mint the one-time link state (#71) and return the provider authorize "
      "URL the SPA must redirect to; the link-back POST must present the "
      "same state."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/social/links/{provider}", "POST", "Link Social Account",
      "Verify a provider authorization code and link that provider identity "
      "to the current user. Requires the state token from the authorize "
      "step (single use, bound to this user and provider)."));
    openapi::OpenApiGenerator::addEndpoint(selfServiceEp(
      "/api/me/social/links/{provider}", "DELETE", "Unlink Social Account",
      "Remove the current user's linked identity for a provider."));
#endif  // WITH_SOCIAL
}

void UserSelfServiceController::getProfile(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    try
    {
        auto db = ::drogon::app().getDbClient();
        // Task B5: replaced raw SQL with Mapper<Users>. #54: findBy (not
        // findOne) so "user missing/soft-deleted" (404) is distinguishable
        // from a DB exception (DB_QUERY_ERROR); deleted users are excluded
        // from all queries per the V024 soft-delete contract.
        Criteria crit(Users::Cols::_public_sub, CompareOperator::EQ, userId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        try
        {
            Mapper<Users>(db).findBy(
              crit && deletedCrit,
              [sharedCb, req](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "getProfile: user not found"
                      );
                      return;
                  }
                  const Users &user = users[0];
                  Json::Value json;
                  json["username"] = user.getValueOfUsername();
                  json["email"] = user.getValueOfEmail().empty() ? "" : user.getValueOfEmail();
                  json["email_verified"] = user.getValueOfEmailVerified();
                  json["mfa_enabled"] = user.getValueOfMfaEnabled();
                  json["must_change_password"] = user.getValueOfMustChangePassword();
                  // V033 profile minimal set (empty string = not set).
                  json["display_name"] = user.getValueOfDisplayName();
                  json["avatar_url"] = user.getValueOfAvatarUrl();
                  auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                  (*sharedCb)(resp);
              },
              [sharedCb, req](const DrogonDbException &e) {
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    std::string("getProfile failed: ") + e.base().what()
                  );
              }
            );
        }
        catch (...)
        {
            respondError(req, sharedCb, "DB_QUERY_ERROR", "getProfile: Mapper construction failed");
        }
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "getProfile: database unavailable");
    }
}

// V033 profile minimal set: update the editable profile fields. Absent JSON
// keys leave the field unchanged; an explicit empty string clears the field.
// display_name: trimmed, <=100 chars (multi-language, no charset whitelist).
// avatar_url: https-only and <=2048 chars; served verbatim to clients, never
// fetched server-side (no SSRF surface).
void UserSelfServiceController::updateProfile(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    auto jsonBody = req->getJsonObject();
    if (!jsonBody)
    {
        respondError(req, sharedCb, "VALIDATION_INVALID_INPUT", "updateProfile: JSON body required");
        return;
    }

    constexpr size_t kMaxDisplayName = 100;
    constexpr size_t kMaxAvatarUrl = 2048;

    bool hasDisplayName = (*jsonBody).isMember("display_name");
    bool hasAvatarUrl = (*jsonBody).isMember("avatar_url");
    if (!hasDisplayName && !hasAvatarUrl)
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_INVALID_INPUT",
          "updateProfile: at least one of display_name / avatar_url is required"
        );
        return;
    }

    std::string displayName;
    if (hasDisplayName)
    {
        if (!(*jsonBody)["display_name"].isString())
        {
            respondError(
              req, sharedCb, "VALIDATION_INVALID_INPUT", "updateProfile: display_name must be a string"
            );
            return;
        }
        displayName = (*jsonBody)["display_name"].asString();
        // Trim leading/trailing whitespace, then validate.
        const auto first = displayName.find_first_not_of(" \t\r\n");
        const auto last = displayName.find_last_not_of(" \t\r\n");
        displayName = (first == std::string::npos) ? ""
                                                   : displayName.substr(first, last - first + 1);
        // Review minor: the cap counts CODE POINTS, not bytes (a byte cap
        // truncates CJK names to ~33 chars), and control characters are
        // rejected outright (displayName propagates into the `name` claim,
        // consent screens and emails).
        size_t codePoints = 0;
        bool hasControl = false;
        for (const char c : displayName)
        {
            if (static_cast<unsigned char>(c) < 0x20 || c == '\x7F')
            {
                hasControl = true;
                break;
            }
            // Count UTF-8 leading bytes only (0xxxxxxx / 11xxxxxx).
            if ((static_cast<unsigned char>(c) & 0xC0) != 0x80)
                ++codePoints;
        }
        if (hasControl || codePoints > kMaxDisplayName)
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_INVALID_INPUT",
              "updateProfile: display_name must be at most 100 characters "
              "(counted as code points) without control characters"
            );
            return;
        }
    }

    std::string avatarUrl;
    if (hasAvatarUrl)
    {
        if (!(*jsonBody)["avatar_url"].isString())
        {
            respondError(
              req, sharedCb, "VALIDATION_INVALID_INPUT", "updateProfile: avatar_url must be a string"
            );
            return;
        }
        avatarUrl = (*jsonBody)["avatar_url"].asString();
        if (!avatarUrl.empty())
        {
            if (avatarUrl.rfind("https://", 0) != 0)
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_INVALID_INPUT",
                  "updateProfile: avatar_url must be an https:// URL"
                );
                return;
            }
            if (avatarUrl.size() > kMaxAvatarUrl)
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_INVALID_INPUT",
                  "updateProfile: avatar_url must be at most 2048 characters"
                );
                return;
            }
        }
    }

    try
    {
        auto db = ::drogon::app().getDbClient();
        Criteria crit(Users::Cols::_public_sub, CompareOperator::EQ, userId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        try
        {
            Mapper<Users>(db).findBy(
              crit && deletedCrit,
              [sharedCb, req, userId, db, hasDisplayName, hasAvatarUrl, displayName,
               avatarUrl](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "updateProfile: user not found"
                      );
                      return;
                  }
                  Users updatedUser = users[0];
                  if (hasDisplayName)
                      updatedUser.setDisplayName(displayName);
                  if (hasAvatarUrl)
                      updatedUser.setAvatarUrl(avatarUrl);
                  try
                  {
                      Mapper<Users>(db).update(
                        updatedUser,
                        [sharedCb, req, userId](const std::size_t) {
                            ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                              ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                              ae::kProfileUpdated,
                              "success",
                              req,
                              userId,
                              "user",
                              userId
                            );
                            Json::Value json;
                            json["message"] = "Profile updated";
                            auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                            (*sharedCb)(resp);
                        },
                        [req, sharedCb](const DrogonDbException &e) {
                            respondError(
                              req,
                              sharedCb,
                              "DB_QUERY_ERROR",
                              std::string("updateProfile failed: ") + e.base().what()
                            );
                        }
                      );
                  }
                  catch (...)
                  {
                      respondError(
                        req, sharedCb, "DB_QUERY_ERROR", "updateProfile: Mapper construction failed"
                      );
                  }
              },
              [req, sharedCb](const DrogonDbException &e) {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR", std::string("updateProfile failed: ") + e.base().what()
                  );
              }
            );
        }
        catch (...)
        {
            respondError(req, sharedCb, "DB_QUERY_ERROR", "updateProfile: Mapper construction failed");
        }
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "updateProfile: database unavailable");
    }
}

void UserSelfServiceController::changePassword(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // Parse JSON body
    auto jsonBody = req->getJsonObject();
    if (!jsonBody)
    {
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT", "changePassword: JSON body is required"
        );
        return;
    }

    std::string oldPassword = jsonBody->get("old_password", "").asString();
    std::string newPassword = jsonBody->get("new_password", "").asString();

    if (oldPassword.empty() || newPassword.empty())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "changePassword: old_password and new_password are required"
        );
        return;
    }

    if (newPassword.length() < fulla::drogon::validation::RuleSet::passwordMinLength())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_PASSWORD_TOO_SHORT",
          "changePassword: new password must be at least " +
            std::to_string(fulla::drogon::validation::RuleSet::passwordMinLength()) + " characters"
        );
        return;
    }

    try
    {
        auto db = ::drogon::app().getDbClient();
        // Task B5: replaced raw SQL with Mapper<Users>. #54: findBy + deleted
        // filter — a soft-deleted user's token must not mutate their row
        // (V024: excluded from all queries); missing/deleted → 404.
        Criteria pwCrit(Users::Cols::_public_sub, CompareOperator::EQ, userId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        try
        {
            Mapper<Users>(db).findBy(
              pwCrit && deletedCrit,
              [sharedCb, oldPassword, newPassword, userId, req, db](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "changePassword: user not found"
                      );
                      return;
                  }
                  const Users &user = users[0];
              std::string storedHash = user.getValueOfPasswordHash();
              std::string salt = user.getValueOfSalt();

              // Verify old password
              if (!::fulla::common::utils::PasswordHasher::verify(
                    oldPassword, storedHash, salt
                  ))
              {
                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                    ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                    ae::kPasswordChangeFailed,
                    "failure",
                    req,
                    userId,
                    "user",
                    userId
                  );
                  respondError(
                    req,
                    sharedCb,
                    "AUTH_INVALID_CREDENTIALS",
                    "changePassword: current password is incorrect"
                  );
                  return;
              }

              // Hash new password
              std::string newHash;
              try
              {
                  newHash = ::fulla::common::utils::PasswordHasher::hash(newPassword);
              }
              catch (const std::exception &e)
              {
                  respondError(
                    req,
                    sharedCb,
                    "INTERNAL_ERROR",
                    std::string("Password hashing failed: ") + e.what()
                  );
                  return;
              }

              // Task B5: replaced UPDATE password with Mapper<Users>
              Users updatedUser = user;
              updatedUser.setPasswordHash(newHash);
              updatedUser.setSalt("");
              // #145: a successful password change retires the forced-change
              // flag (this is the normal Bearer-token path; the forced flow
              // goes through POST /oauth2/password/change).
              updatedUser.setMustChangePassword(false);
              auto db2 = ::drogon::app().getDbClient();
              try
              {
                  Mapper<Users>(db2).update(
                updatedUser,
                [sharedCb, userId, req, db2](const size_t) {
                    // Exemption (db-operations.md §3): Security-critical
                    // cascade revoke of ALL tokens for a user on password
                    // change. Splitting into individual Mapper updates per
                    // token would be O(n) round-trips with no benefit.
                    // Revoke all access tokens for this user
                    db2->execSqlAsync(
                      "UPDATE oauth2_access_tokens SET revoked = true "
                      "WHERE (revoked = false OR revoked IS NULL) AND user_id = $1 RETURNING token",
                      [sharedCb, userId, req, db2](const ::drogon::orm::Result &r) {
                          ::fulla::drogon::utils::invalidateRevokedAccessTokensInRedis(r);
                          // Revoke all refresh tokens for this user
                          db2->execSqlAsync(
                            "UPDATE oauth2_refresh_tokens SET revoked = true WHERE user_id = $1",
                            [sharedCb, userId, req](const ::drogon::orm::Result &) {
                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ae::kPasswordChanged,
                                  "success",
                                  req,
                                  userId,
                                  "user",
                                  userId
                                );
                                Json::Value json;
                                json["message"] = "Password changed successfully";
                                json["note"] = "All existing sessions have been revoked";
                                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                                (*sharedCb)(resp);
                            },
                            [sharedCb, userId, req](const ::drogon::orm::DrogonDbException &) {
                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ae::kPasswordChanged,
                                  "success",
                                  req,
                                  userId,
                                  "user",
                                  userId
                                );
                                Json::Value json;
                                json["message"] = "Password changed successfully";
                                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                                (*sharedCb)(resp);
                            },
                            userId
                          );
                      },
                      [sharedCb, userId, req, db2](const ::drogon::orm::DrogonDbException &) {
                          db2->execSqlAsync(
                            "UPDATE oauth2_refresh_tokens SET revoked = true WHERE user_id = $1",
                            [sharedCb, userId, req](const ::drogon::orm::Result &) {
                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ae::kPasswordChanged,
                                  "success",
                                  req,
                                  userId,
                                  "user",
                                  userId
                                );
                                Json::Value json;
                                json["message"] = "Password changed successfully";
                                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                                (*sharedCb)(resp);
                            },
                            [sharedCb, userId, req](const ::drogon::orm::DrogonDbException &) {
                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ae::kPasswordChanged,
                                  "success",
                                  req,
                                  userId,
                                  "user",
                                  userId
                                );
                                Json::Value json;
                                json["message"] = "Password changed successfully";
                                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                                (*sharedCb)(resp);
                            },
                            userId
                          );
                      },
                      userId
                    );
                },
                [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                    respondError(
                      req,
                      sharedCb,
                      "DB_QUERY_ERROR",
                      std::string("Password update failed: ") + e.base().what()
                    );
                }
              );
              }
              catch (...)
              {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR",
                    "changePassword: update Mapper construction failed"
                  );
                  return;
              }
          },
          [sharedCb, req](const DrogonDbException &e) {
              respondError(
                req,
                sharedCb,
                "DB_QUERY_ERROR",
                std::string("changePassword lookup failed: ") + e.base().what()
              );
          }
        );
        }
        catch (...)
        {
            respondError(
              req, sharedCb, "DB_QUERY_ERROR", "changePassword: find Mapper construction failed"
            );
        }
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "changePassword: database unavailable");
    }
}

void UserSelfServiceController::listAuthorizedApps(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    try
    {
        auto db = ::drogon::app().getDbClient();
        // Split 3-way JOIN: resolve public_sub → user → consents → clients
        // #54: deleted_at filter — deleted users are excluded from all
        // queries (V024); a deleted/missing user is a 404, not an empty
        // app list.
        try
        {
            Mapper<Users>(db).findBy(
              Criteria(Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
                Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
              [sharedCb, db, req](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "listAuthorizedApps: user not found"
                      );
                      return;
                  }
                  int32_t internalId = users[0].getValueOfId();

                  try
                  {
                      Mapper<Oauth2UserConsents>(db).findBy(
                        Criteria(
                          Oauth2UserConsents::Cols::_internal_user_id, CompareOperator::EQ, internalId
                        ),
                        [sharedCb, db, req](const std::vector<Oauth2UserConsents> &consents) {
                            // Collect distinct client_ids for batch clients query
                            std::set<std::string> clientIdSet;
                            for (const auto &uc : consents)
                                clientIdSet.insert(uc.getValueOfClientId());

                            if (clientIdSet.empty())
                            {
                                Json::Value json;
                                json["authorized_apps"] = Json::Value(Json::arrayValue);
                                json["total"] = 0;
                                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                                (*sharedCb)(resp);
                                return;
                            }

                            std::vector<std::string> clientIds(clientIdSet.begin(), clientIdSet.end());
                            try
                            {
                                Mapper<Oauth2Clients>(db).findBy(
                                  Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::In, clientIds),
                                  [sharedCb](const std::vector<Oauth2Clients> &clients) {
                                      Json::Value json;
                                      Json::Value apps(Json::arrayValue);
                                      for (const auto &c : clients)
                                      {
                                          Json::Value app;
                                          app["client_id"] = c.getValueOfClientId();
                                          app["name"] = c.getValueOfName();
                                          apps.append(app);
                                      }
                                      json["authorized_apps"] = apps;
                                      json["total"] = static_cast<int>(apps.size());
                                      (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                                  },
                                  [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                                      respondError(
                                        req,
                                        sharedCb,
                                        "DB_QUERY_ERROR",
                                        std::string("listAuthorizedApps failed: ") + e.base().what()
                                      );
                                  }
                                );
                            }
                            catch (...)
                            {
                                respondError(
                                  req, sharedCb, "DB_QUERY_ERROR",
                                  "listAuthorizedApps: clients Mapper construction failed"
                                );
                            }
                        },
                        [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                            respondError(
                              req,
                              sharedCb,
                              "DB_QUERY_ERROR",
                              std::string("listAuthorizedApps failed: ") + e.base().what()
                            );
                        }
                      );
                  }
                  catch (...)
                  {
                      respondError(
                        req, sharedCb, "DB_QUERY_ERROR",
                        "listAuthorizedApps: consents Mapper construction failed"
                      );
                  }
              },
              [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    std::string("listAuthorizedApps failed: ") + e.base().what()
                  );
              }
            );
        }
        catch (...)
        {
            respondError(
              req, sharedCb, "DB_QUERY_ERROR",
              "listAuthorizedApps: users Mapper construction failed"
            );
        }
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_CONNECTION_ERROR", "listAuthorizedApps: database unavailable"
        );
    }
}

void UserSelfServiceController::revokeAuthorizedApp(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &clientId
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (clientId.empty())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "revokeAuthorizedApp: clientId is required"
        );
        return;
    }

    try
    {
        auto db = ::drogon::app().getDbClient();

        // First get the internal user id. #54: deleted_at filter — deleted
        // users are excluded from all queries (V024).
        try
        {
            Mapper<Users>(db).findBy(
              Criteria(Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
                Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
              [sharedCb, userId, clientId, req, db](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "revokeAuthorizedApp: user not found"
                      );
                      return;
                  }

                  int32_t internalUserId = users[0].getValueOfId();

                  // Delete consents
                  try
                  {
                      Mapper<Oauth2UserConsents>(db).deleteBy(
                Criteria(
                  Oauth2UserConsents::Cols::_internal_user_id, CompareOperator::EQ, internalUserId
                ) &&
                  Criteria(Oauth2UserConsents::Cols::_client_id, CompareOperator::EQ, clientId),
                [sharedCb, userId, clientId, req, db](const size_t) {
                    // Exemption (db-operations.md §3): Security-critical batch
                    // revoke of ALL tokens for user+client.  Per-token
                    // Mapper::update would be O(n) round-trips with no benefit.
                    db->execSqlAsync(
                      "UPDATE oauth2_access_tokens SET revoked = true "
                      "WHERE (revoked = false OR revoked IS NULL) "
                      "AND user_id = $1 AND client_id = $2 RETURNING token",
                      [sharedCb, userId, clientId, req](const ::drogon::orm::Result &r) {
                          ::fulla::drogon::utils::invalidateRevokedAccessTokensInRedis(r);
                          ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                            ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                            ae::kAppAuthorizationRevoked,
                            "success",
                            req,
                            userId,
                            "client",
                            clientId
                          );
                          Json::Value json;
                          json["message"] = "Authorization revoked successfully";
                          json["client_id"] = clientId;
                          auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                          (*sharedCb)(resp);
                      },
                      [sharedCb, userId, clientId, req](const ::drogon::orm::DrogonDbException &) {
                          ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                            ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                            ae::kAppAuthorizationRevoked,
                            "success",
                            req,
                            userId,
                            "client",
                            clientId
                          );
                          Json::Value json;
                          json["message"] = "Authorization revoked successfully";
                          json["client_id"] = clientId;
                          auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                          (*sharedCb)(resp);
                      },
                      userId,
                      clientId
                    );
                },
                [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                    respondError(
                      req,
                      sharedCb,
                      "DB_QUERY_ERROR",
                      std::string("revokeAuthorizedApp: consent DELETE failed: ") + e.base().what()
                    );
                }
                      );
                  }
                  catch (...)
                  {
                      respondError(
                        req, sharedCb, "DB_QUERY_ERROR",
                        "revokeAuthorizedApp: consents Mapper construction failed"
                      );
                  }
              },
              [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    std::string("revokeAuthorizedApp: user lookup failed: ") + e.base().what()
                  );
              }
            );
        }
        catch (...)
        {
            respondError(
              req, sharedCb, "DB_QUERY_ERROR",
              "revokeAuthorizedApp: users Mapper construction failed"
            );
        }
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_CONNECTION_ERROR", "revokeAuthorizedApp: database unavailable"
        );
    }
}

void UserSelfServiceController::deleteAccount(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    try
    {
        auto db = ::drogon::app().getDbClient();

        // #54: resolve the acting user first (deleted_at IS NULL — a deleted
        // account cannot be deleted again), then enforce the last-admin guard
        // (a sole active admin deleting their own account is a management-
        // plane lockout), then revoke + soft-delete.
        try
        {
            Mapper<Users>(db).findBy(
              Criteria(Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
                Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
              [sharedCb, userId, req, db](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req,
                        sharedCb,
                        "VALIDATION_RESOURCE_NOT_FOUND",
                        "deleteAccount: user not found"
                      );
                      return;
                  }
                  int32_t internalId = users[0].getValueOfId();

                  auto proceedWithDelete = [sharedCb, userId, req, db, internalId]() {
                      // Helper: anonymize + SOFT-DELETE the user record. V024
                      // contract: a deleted user is excluded from all queries
                      // and can no longer log in — anonymization alone (the
                      // old behavior) left a live row with a garbage username.
                      auto anonymizeAndSoftDelete =
                        [sharedCb, userId, req, internalId](
                          ::drogon::orm::DbClientPtr dbClient, const std::string &anonUsername
                        ) {
                            try
                            {
                                Mapper<Users>(dbClient).findBy(
                                  Criteria(Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
                                    Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
                                  [sharedCb, userId, req, anonUsername, dbClient](
                                    const std::vector<Users> &users
                                  ) {
                                      if (users.empty())
                                      {
                                          respondError(
                                            req,
                                            sharedCb,
                                            "VALIDATION_RESOURCE_NOT_FOUND",
                                            "deleteAccount: user not found"
                                          );
                                          return;
                                      }
                                      Users u = users[0];
                                      u.setUsername(anonUsername);
                                      u.setEmailToNull();
                                      u.setEmailBlindIndexToNull();
                                      u.setPasswordHash("DELETED");
                                      u.setDeletedAt(::trantor::Date::now());
                                      try
                                      {
                                          Mapper<Users>(dbClient).update(
                                            u,
                                            [sharedCb, userId, req](const size_t) {
                                                ::fulla::drogon::adapters::DrogonAuditSink::
                                                  logFromRequest(
                                                    ::drogon::app()
                                                      .getPlugin<::OAuth2Plugin>()
                                                      ->getAuditSink(),
                                                    ae::kAccountDeleted,
                                                    "success",
                                                    req,
                                                    userId,
                                                    "user",
                                                    userId
                                                  );
                                                Json::Value json;
                                                json["message"] = "Account deleted successfully";
                                                auto resp =
                                                  ::drogon::HttpResponse::newHttpJsonResponse(json);
                                                (*sharedCb)(resp);
                                            },
                                            [sharedCb, req](
                                              const ::drogon::orm::DrogonDbException &e
                                            ) {
                                                respondError(
                                                  req,
                                                  sharedCb,
                                                  "DB_QUERY_ERROR",
                                                  std::string("deleteAccount user update failed: ")
                                                    + e.base().what()
                                                );
                                            }
                                          );
                                      }
                                      catch (...)
                                      {
                                          respondError(
                                            req, sharedCb, "DB_QUERY_ERROR",
                                            "deleteAccount: update Mapper construction failed"
                                          );
                                      }
                                  },
                                  [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                                      respondError(
                                        req,
                                        sharedCb,
                                        "DB_QUERY_ERROR",
                                        std::string("deleteAccount user lookup failed: ")
                                          + e.base().what()
                                      );
                                  }
                                );
                            }
                            catch (...)
                            {
                                respondError(
                                  req, sharedCb, "DB_QUERY_ERROR",
                                  "deleteAccount: lookup Mapper construction failed"
                                );
                            }
                        };

                      auto makeAnonUsername = []() {
                          auto timestamp = std::to_string(
                            std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch()
                            )
                              .count()
                          );
                          return "deleted_" + timestamp;
                      };

                      // Exemption (db-operations.md §3): Security-critical cascade revoke
                      // of ALL tokens for a user on account deletion. Bulk UPDATE is the
                      // only correct approach — splitting into per-token Mapper::update
                      // would be O(n) round-trips with no benefit.
                      //
                      // Dual key (#54/#56): password-flow tokens store the public
                      // sub in user_id; social-flow tokens store the internal id.
                      // Revocation stays best-effort (anonymization proceeds on
                      // failure) but failures are now LOG_ERROR'd instead of
                      // silently swallowed.
                      db->execSqlAsync(
                        "UPDATE oauth2_access_tokens SET revoked = true "
                        "WHERE (revoked = false OR revoked IS NULL) "
                        "AND (user_id = $1 OR user_id = $2) RETURNING token",
                        [db, userId, internalId, anonymizeAndSoftDelete, makeAnonUsername](
                          const ::drogon::orm::Result &r
                        ) {
                            ::fulla::drogon::utils::invalidateRevokedAccessTokensInRedis(r);
                            db->execSqlAsync(
                              "UPDATE oauth2_refresh_tokens SET revoked = true "
                              "WHERE user_id = $1 OR user_id = $2",
                              [db, anonymizeAndSoftDelete, makeAnonUsername](
                                const ::drogon::orm::Result &
                              ) {
                                  anonymizeAndSoftDelete(db, makeAnonUsername());
                              },
                              [db, anonymizeAndSoftDelete, makeAnonUsername](
                                const ::drogon::orm::DrogonDbException &e
                              ) {
                                  LOG_ERROR << "deleteAccount: refresh-token revocation failed: "
                                            << e.base().what();
                                  anonymizeAndSoftDelete(db, makeAnonUsername());
                              },
                              userId,
                              std::to_string(internalId)
                            );
                        },
                        [db, anonymizeAndSoftDelete, makeAnonUsername](
                          const ::drogon::orm::DrogonDbException &e
                        ) {
                            LOG_ERROR << "deleteAccount: access-token revocation failed: "
                                      << e.base().what();
                            anonymizeAndSoftDelete(db, makeAnonUsername());
                        },
                        userId,
                        std::to_string(internalId)
                      );
                  };

                  // Last-admin guard (#60 item 2 / #54 review F3): without
                  // this, the sole active admin could delete their own
                  // account via /api/me and lock out the management plane.
                  ::fulla::drogon::admin::isLastActiveAdmin(
                    db,
                    internalId,
                    [proceedWithDelete, sharedCb, req, db, internalId](bool lastAdmin) {
                        if (lastAdmin)
                        {
                            respondError(
                              req,
                              sharedCb,
                              "VALIDATION_RESOURCE_CONFLICT",
                              "Cannot delete the last active admin account"
                            );
                            return;
                        }
                        // v1.4.0 M3 (R-M3-4): auto-effect any pending
                        // succession nomination the deleting owner holds
                        // BEFORE the soft delete lands; failure aborts the
                        // deletion (a frozen seat is the #221 deadlock).
                        // Orgs without a pending nomination fall to the
                        // admin-takeover state by design (#228 fallback).
                        ::fulla::drogon::utils::effectPendingSuccessionsForUser(
                          db,
                          internalId,
                          req,
                          [proceedWithDelete, sharedCb, req](bool ok, const std::string &detail) {
                              if (!ok)
                              {
                                  respondError(
                                    req,
                                    sharedCb,
                                    "DB_QUERY_ERROR",
                                    "deleteAccount: ownership succession failed for " + detail
                                  );
                                  return;
                              }
                              proceedWithDelete();
                          }
                        );
                    },
                    [sharedCb, req]() {
                        respondError(
                          req, sharedCb, "DB_QUERY_ERROR",
                          "deleteAccount: failed to evaluate last-admin guard"
                        );
                    }
                  );
              },
              [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    std::string("deleteAccount user lookup failed: ") + e.base().what()
                  );
              }
            );
        }
        catch (...)
        {
            respondError(
              req, sharedCb, "DB_QUERY_ERROR", "deleteAccount: lookup Mapper construction failed"
            );
        }
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "deleteAccount: database unavailable");
    }
}

// ---------------------------------------------------------------------------
// B2 social link/unlink (design doc §3/§4.5). All three handlers follow the
// same shape: fast pre-validation (no DB), numeric-dispatch user resolution,
// then the injected SocialLinkService does the orchestration.
// ---------------------------------------------------------------------------
#ifdef WITH_SOCIAL

namespace
{
// Mirror of OAuth2Plugin's userinfo dispatch (#54/#56 dual-key): password-flow
// tokens carry users.public_sub in the `userId` attribute; GitHub social-flow
// tokens carry the INTERNAL id as a string. Without the numeric branch, the
// primary persona of this feature (social-created users managing their own
// links) would 404 on every call. Both paths enforce the V024 soft-delete
// contract (deleted_at IS NULL).
using InternalUserCallback = std::function<void(bool found, int32_t internalId)>;

void resolveInternalUserId(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &userId,
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &sharedCb,
  InternalUserCallback &&onResolved
)
{
    bool isNumeric = false;
    int32_t numericId = 0;
    try
    {
        size_t pos = 0;
        int parsed = std::stoi(userId, &pos);
        isNumeric = (pos == userId.length());
        if (isNumeric)
        {
            numericId = parsed;
        }
    }
    catch (...)
    {
        isNumeric = false;
    }

    try
    {
        Mapper<Users>(db).findBy(
          (isNumeric ? Criteria(Users::Cols::_id, CompareOperator::EQ, numericId)
                     : Criteria(Users::Cols::_public_sub, CompareOperator::EQ, userId)) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb = sharedCb, req, onResolved = std::move(onResolved)](
            const std::vector<Users> &users) mutable {
              if (users.empty())
              {
                  respondError(
                    req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
                    "social links: user not found"
                  );
                  return;
              }
              onResolved(true, users[0].getValueOfId());
          },
          [sharedCb = sharedCb, req](const DrogonDbException &e) {
              respondError(
                req,
                sharedCb,
                "DB_QUERY_ERROR",
                std::string("social links: user lookup failed: ") + e.base().what()
              );
          }
        );
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_QUERY_ERROR", "social links: user lookup Mapper construction failed"
        );
    }
}

// Server-side provider authorize-URL builder: moved to the src-local shared
// header SocialAuthorizeUrl.h so the v1.4.0 login discovery endpoint
// (AuthProvidersController) emits URLs from the exact same redirect
// resolution (per-provider redirect_uri override, else frontend.url +
// /callback/{provider}) as this link flow. State stays mandatory here
// (#71 one-time link state); the login discovery calls it statelessly.
using social_detail::buildSocialAuthorizeUrl;

// SocialLinkOpStatus -> Error Envelope (design §3.4). Returns false when the
// status was an error (response sent); true for Ok (caller builds the 200).
bool respondLinkOpError(
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &sharedCb,
  const ::fulla::identity::SocialLinkOpResult &result,
  const std::string &provider
)
{
    using ::fulla::identity::SocialLinkOpStatus;
    switch (result.status)
    {
    case SocialLinkOpStatus::Ok:
        return false;
    case SocialLinkOpStatus::InvalidProvider:
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT",
          "social links: unsupported provider '" + provider + "'"
        );
        return true;
    case SocialLinkOpStatus::NotConfigured:
        respondError(
          req, sharedCb, "INTERNAL_ERROR",
          "social links: social linking is not configured"
        );
        return true;
    case SocialLinkOpStatus::ExchangeFailed:
        // Provider-level code (NET_CONNECTION_FAILED -> 502,
        // VALIDATION_INVALID_INPUT -> 400, ...) passes straight through the
        // catalog's category mapping.
        respondError(
          req, sharedCb, result.errorCode.empty() ? "NET_CONNECTION_FAILED" : result.errorCode,
          "social links: provider code verification failed"
        );
        return true;
    case SocialLinkOpStatus::AlreadyLinkedToSelf:
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_CONFLICT",
          "social links: this " + provider + " account is already linked to your account"
        );
        return true;
    case SocialLinkOpStatus::AlreadyLinkedToOtherUser:
        // Fixed wording -- no information about WHO owns the mapping.
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_CONFLICT",
          "social links: this " + provider + " account is already linked to another user"
        );
        return true;
    case SocialLinkOpStatus::ProviderConflictForUser:
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_CONFLICT",
          "social links: a different " + provider +
            " account is linked; unlink it before linking a new one"
        );
        return true;
    case SocialLinkOpStatus::NoLink:
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
          "social links: no linked " + provider + " account"
        );
        return true;
    case SocialLinkOpStatus::LastCredentialGuard:
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_CONFLICT",
          "social links: cannot remove your last sign-in method (set a password first)"
        );
        return true;
    case SocialLinkOpStatus::InvalidState:
        // #71: unknown/expired/replayed state token, or one bound to a
        // different user/provider. Deliberately generic -- no oracle about
        // WHICH check failed.
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT",
          "social links: invalid or expired link state; restart the link flow"
        );
        return true;
    case SocialLinkOpStatus::RepositoryError:
        respondError(req, sharedCb, "DB_QUERY_ERROR", "social links: repository failure");
        return true;
    }
    return false;  // unreachable; silences -Wreturn-type on some toolchains
}
}  // namespace

void UserSelfServiceController::listSocialLinks(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (!socialLinkService_)
    {
        respondError(
          req, sharedCb, "INTERNAL_ERROR", "social links: social linking is not configured"
        );
        return;
    }
    auto service = socialLinkService_;

    try
    {
        auto db = ::drogon::app().getDbClient();
        resolveInternalUserId(
          db,
          userId,
          req,
          sharedCb,
          [service, sharedCb, req](bool, int32_t internalId) mutable {
              service->listAccounts(
                internalId,
                [sharedCb, req](::fulla::identity::SocialLinkOpStatus status,
                           std::vector<::fulla::identity::SocialLinkEntry> entries) mutable {
                    if (status != ::fulla::identity::SocialLinkOpStatus::Ok)
                    {
                        respondError(req, sharedCb, "DB_QUERY_ERROR", "social links: repository failure");
                        return;
                    }
                    Json::Value json;
                    Json::Value links(Json::arrayValue);
                    for (const auto &e : entries)
                    {
                        Json::Value item;
                        item["provider"] = e.provider;
                        item["subject"] = e.subject;
                        item["linked_at"] = e.linkedAt;
                        links.append(item);
                    }
                    json["social_links"] = links;
                    json["total"] = static_cast<int>(links.size());
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                }
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "social links: database unavailable");
    }
}

void UserSelfServiceController::beginSocialLink(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &provider
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (!socialLinkService_)
    {
        respondError(
          req, sharedCb, "INTERNAL_ERROR", "social links: social linking is not configured"
        );
        return;
    }
    if (!::fulla::identity::SocialLinkService::isValidProvider(provider))
    {
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT",
          "social links: unsupported provider '" + provider + "'"
        );
        return;
    }

    auto service = socialLinkService_;
    try
    {
        auto db = ::drogon::app().getDbClient();
        resolveInternalUserId(
          db,
          userId,
          req,
          sharedCb,
          [service, sharedCb, provider, userId, req](bool, int32_t internalId) mutable {
              service->beginLink(
                provider,
                internalId,
                [sharedCb, provider, userId, req](
                  ::fulla::identity::SocialLinkOpResult result) mutable {
                    if (respondLinkOpError(req, sharedCb, result, provider))
                    {
                        return;
                    }
                    const std::string authorizeUrl =
                      buildSocialAuthorizeUrl(provider, result.state);
                    if (authorizeUrl.empty())
                    {
                        // Provider disabled/unconfigured (#111): beginLink
                        // normally never reaches here for unwired providers,
                        // but the URL builder double-checks credentials.
                        respondError(
                          req, sharedCb, "INTERNAL_ERROR",
                          "social links: provider '" + provider + "' is not configured"
                        );
                        return;
                    }
                    Json::Value json;
                    json["provider"] = provider;
                    json["state"] = result.state;
                    json["authorize_url"] = authorizeUrl;
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                }
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "social links: database unavailable");
    }
}

void UserSelfServiceController::linkSocialAccount(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &provider
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (!socialLinkService_)
    {
        respondError(
          req, sharedCb, "INTERNAL_ERROR", "social links: social linking is not configured"
        );
        return;
    }
    if (!::fulla::identity::SocialLinkService::isValidProvider(provider))
    {
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT",
          "social links: unsupported provider '" + provider + "'"
        );
        return;
    }
    std::string code;
    std::string state;
    auto jsonBody = req->getJsonObject();
    if (jsonBody && jsonBody->isMember("code"))
    {
        code = (*jsonBody)["code"].asString();
    }
    if (jsonBody && jsonBody->isMember("state"))
    {
        state = (*jsonBody)["state"].asString();
    }
    // JSON body only (per spec): codes carry provider credentials and must
    // not ride query strings into access/intermediary logs.
    if (code.empty())
    {
        respondError(
          req, sharedCb, "VALIDATION_MISSING_REQUIRED_FIELD",
          "social links: code is required"
        );
        return;
    }
    // #71: the one-time state from the authorize step is mandatory -- a
    // stateless link POST is exactly the provider-code injection surface
    // this flow closes.
    if (state.empty())
    {
        respondError(
          req, sharedCb, "VALIDATION_MISSING_REQUIRED_FIELD",
          "social links: state is required (start at /authorize)"
        );
        return;
    }

    auto service = socialLinkService_;
    try
    {
        auto db = ::drogon::app().getDbClient();
        resolveInternalUserId(
          db,
          userId,
          req,
          sharedCb,
          [service, sharedCb, provider, code, state, userId, req](bool, int32_t internalId) mutable {
              service->linkAccount(
                provider,
                code,
                state,
                internalId,
                [sharedCb, req, userId, provider](
                  ::fulla::identity::SocialLinkOpResult result) mutable {
                    auto plugin =
                      ::drogon::app().getPlugin<::OAuth2Plugin>();
                    if (plugin)
                    {
                        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                          plugin->getAuditSink(),
                          result.status == ::fulla::identity::SocialLinkOpStatus::Ok
                            ? ae::kSocialAccountLinked
                            : ae::kSocialAccountLinkFailed,
                          result.status == ::fulla::identity::SocialLinkOpStatus::Ok
                            ? "success"
                            : "failure",
                          req,
                          userId,
                          "user",
                          userId,
                          [&result, &provider]() {
                              Json::Value details;
                              details["provider"] = result.entry.provider.empty()
                                                      ? provider
                                                      : result.entry.provider;
                              if (!result.entry.subject.empty())
                              {
                                  details["subject"] = result.entry.subject;
                              }
                              return details;
                          }()
                        );
                    }
                    if (respondLinkOpError(req, sharedCb, result, provider))
                    {
                        return;
                    }
                    Json::Value json;
                    json["provider"] = result.entry.provider;
                    json["subject"] = result.entry.subject;
                    json["message"] = "Social account linked successfully";
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                }
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "social links: database unavailable");
    }
}

void UserSelfServiceController::unlinkSocialAccount(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &provider
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (!socialLinkService_)
    {
        respondError(
          req, sharedCb, "INTERNAL_ERROR", "social links: social linking is not configured"
        );
        return;
    }
    if (!::fulla::identity::SocialLinkService::isValidProvider(provider))
    {
        respondError(
          req, sharedCb, "VALIDATION_INVALID_INPUT",
          "social links: unsupported provider '" + provider + "'"
        );
        return;
    }

    auto service = socialLinkService_;
    try
    {
        auto db = ::drogon::app().getDbClient();
        resolveInternalUserId(
          db,
          userId,
          req,
          sharedCb,
          [service, sharedCb, provider, userId, req](bool, int32_t internalId) mutable {
              service->unlinkAccount(
                provider,
                internalId,
                [sharedCb, req, userId, provider](
                  ::fulla::identity::SocialLinkOpResult result) mutable {
                    auto plugin =
                      ::drogon::app().getPlugin<::OAuth2Plugin>();
                    if (plugin)
                    {
                        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                          plugin->getAuditSink(),
                          result.status == ::fulla::identity::SocialLinkOpStatus::Ok
                            ? ae::kSocialAccountUnlinked
                            : ae::kSocialAccountUnlinkBlocked,
                          result.status == ::fulla::identity::SocialLinkOpStatus::Ok
                            ? "success"
                            : "failure",
                          req,
                          userId,
                          "user",
                          userId,
                          [&provider]() {
                              Json::Value details;
                              details["provider"] = provider;
                              return details;
                          }()
                        );
                    }
                    if (respondLinkOpError(req, sharedCb, result, provider))
                    {
                        return;
                    }
                    // #73a: the delete raced a concurrent unlink of the user's
                    // other link and the post-delete re-check found no usable
                    // credential left. Nothing to roll back -- this is the
                    // support-actionable alert the design calls for.
                    if (result.lockoutRiskObserved)
                    {
                        LOG_ERROR << "social unlink: user '" << userId
                                  << "' was left with NO usable credential after unlinking '"
                                  << provider
                                  << "' (concurrent-unlink race beat the last-credential "
                                     "guard); admin password reset required";
                    }
                    Json::Value json;
                    json["provider"] = result.entry.provider;
                    json["subject"] = result.entry.subject;
                    json["message"] = "Social account unlinked successfully";
                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                }
              );
          }
        );
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "social links: database unavailable");
    }
}

#endif  // WITH_SOCIAL


// ---------------------------------------------------------------------------
// P1-3 (#280): self-service custom attributes (GET/PUT /api/me/profile/
// custom-attributes). The claims-mapping source whitelist only ever reads
// custom_attributes.<key>, so the store is flat-by-design data the user
// controls; write validation (depth/size/key grammar/prototype-pollution)
// lives in fulla::drogon::utils::validateCustomAttributes.
// ---------------------------------------------------------------------------

void UserSelfServiceController::getCustomAttributes(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
        p != nullptr && p->getStorageType() == "memory")
    {
        respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
                     "custom attributes require a database");
        return;
    }

    try
    {
        auto db = ::drogon::app().getDbClient();
        Criteria crit(Users::Cols::_public_sub, CompareOperator::EQ, userId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        Mapper<Users> mapper(db);
        mapper.findBy(
          crit && deletedCrit,
          [sharedCb, req](const std::vector<Users> &users) {
              if (users.empty())
              {
                  respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "user not found");
                  return;
              }
              Json::Value json;
              json["status"] = "success";
              const std::string &raw = users.front().getValueOfCustomAttributes();
              if (!raw.empty())
              {
                  Json::CharReaderBuilder rb;
                  std::string errs;
                  Json::Value parsed;
                  std::istringstream in(raw);
                  if (Json::parseFromStream(rb, in, &parsed, &errs) && parsed.isObject())
                      json["custom_attributes"] = parsed;
                  else
                      json["custom_attributes"] = Json::Value(Json::objectValue);
              }
              else
              {
                  json["custom_attributes"] = Json::Value(Json::objectValue);
              }
              (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
          },
          [sharedCb, req](const DrogonDbException &e) {
              respondError(req, sharedCb, "DB_QUERY_ERROR",
                           std::string("load custom attributes failed: ") + e.base().what());
          });
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_QUERY_ERROR", "custom attributes: Mapper construction failed");
    }
}

void UserSelfServiceController::putCustomAttributes(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
        p != nullptr && p->getStorageType() == "memory")
    {
        respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
                     "custom attributes require a database");
        return;
    }

    auto jsonBody = req->getJsonObject();
    if (!jsonBody || !jsonBody->isObject())
    {
        respondError(req, sharedCb, "CUSTOM_ATTRIBUTES_INVALID",
                     "a JSON object body is required");
        return;
    }
    // Validate the SERIALIZED document (the exact bytes that land in the
    // column) — depth, size, key grammar and the prototype-pollution trio
    // in one pass.
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    const std::string document = Json::writeString(wb, *jsonBody);
    const std::string rejection = ::fulla::drogon::utils::validateCustomAttributes(document);
    if (!rejection.empty())
    {
        respondError(req, sharedCb, "CUSTOM_ATTRIBUTES_INVALID", rejection);
        return;
    }

    try
    {
        auto db = ::drogon::app().getDbClient();
        Criteria crit(Users::Cols::_public_sub, CompareOperator::EQ, userId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        Mapper<Users> mapper(db);
        mapper.findBy(
          crit && deletedCrit,
          [sharedCb, req, db, document](const std::vector<Users> &users) {
              if (users.empty())
              {
                  respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "user not found");
                  return;
              }
              try
              {
                  Users row = users.front();
                  row.setCustomAttributes(document);
                  Mapper<Users> updateMapper(db);
                  updateMapper.update(
                    row,
                    [sharedCb, document](const std::size_t) {
                        Json::Value json;
                        json["status"] = "success";
                        json["message"] = "Custom attributes updated";
                        Json::CharReaderBuilder rb;
                        std::string errs;
                        Json::Value parsed;
                        std::istringstream in(document);
                        if (Json::parseFromStream(rb, in, &parsed, &errs) && parsed.isObject())
                            json["custom_attributes"] = parsed;
                        (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                    },
                    [sharedCb, req](const DrogonDbException &e) {
                        respondError(req, sharedCb, "DB_QUERY_ERROR",
                                     std::string("update custom attributes failed: ") +
                                       e.base().what());
                    });
              }
              catch (...)
              {
                  respondError(req, sharedCb, "DB_QUERY_ERROR",
                               "update custom attributes: Mapper construction failed");
              }
          },
          [sharedCb, req](const DrogonDbException &e) {
              respondError(req, sharedCb, "DB_QUERY_ERROR",
                           std::string("load for update failed: ") + e.base().what());
          });
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_QUERY_ERROR",
                     "update custom attributes: Mapper construction failed");
    }
}

void UserSelfServiceController::listSessions(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    if (!sessionStore_)
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "session store unavailable");
        return;
    }

    const std::string publicSub = req->getAttributes()->get<std::string>("userId");
    const std::string currentSid =
      ::fulla::drogon::utils::sessionStoreId(req->session());

    sessionStore_->listByUser(
      publicSub,
      [req, sharedCb, currentSid](
        fulla::identity::SessionStoreStatus status,
        std::vector<fulla::identity::SessionRecord> records
      ) {
          if (status != fulla::identity::SessionStoreStatus::Ok)
          {
              respondError(req, sharedCb, "INTERNAL_ERROR", "failed to list user sessions");
              return;
          }
          Json::Value json(Json::objectValue);
          json["status"] = "success";
          json["total"] = static_cast<Json::UInt64>(records.size());
          Json::Value sessionsArr(Json::arrayValue);
          for (const auto &rec : records)
          {
              Json::Value item(Json::objectValue);
              item["session_id"] = rec.sessionId;
              item["ip_address"] = rec.ipAddress;
              item["user_agent"] = rec.userAgent;
              item["amr"] = rec.amr;
              item["auth_time"] = static_cast<Json::Int64>(rec.authTime);
              item["created_at"] = static_cast<Json::Int64>(rec.createdAt);
              item["last_seen_at"] = static_cast<Json::Int64>(rec.lastSeenAt);
              item["expires_at"] = static_cast<Json::Int64>(rec.expiresAt);
              item["is_current"] = (!currentSid.empty() && rec.sessionId == currentSid);
              sessionsArr.append(item);
          }
          json["sessions"] = sessionsArr;
          (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
      }
    );
}

void UserSelfServiceController::revokeSession(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &sessionId
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    if (!sessionStore_)
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "session store unavailable");
        return;
    }
    if (sessionId.empty() || sessionId.size() > 128)
    {
        respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR", "invalid sessionId");
        return;
    }
    for (unsigned char c : sessionId)
    {
        if (c <= 0x20 || c >= 0x7F)
        {
            respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR", "invalid sessionId");
            return;
        }
    }

    const std::string publicSub = req->getAttributes()->get<std::string>("userId");
    sessionStore_->revokeForUser(
      publicSub,
      sessionId,
      [req, sharedCb, sessionId, publicSub](fulla::identity::SessionStoreStatus status) {
          if (status == fulla::identity::SessionStoreStatus::NotFound)
          {
              respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "session not found");
              return;
          }
          if (status != fulla::identity::SessionStoreStatus::Ok)
          {
              respondError(req, sharedCb, "INTERNAL_ERROR", "failed to revoke session");
              return;
          }
          if (req->session() &&
              ::fulla::drogon::utils::sessionStoreId(req->session()) == sessionId)
          {
              req->session()->clear();
          }
          if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
          {
              ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                plugin->getAuditSink(),
                ::fulla::common::observability::audit_events::kSessionRevoked,
                "success", req, publicSub, "session", sessionId);
          }
          Json::Value json(Json::objectValue);
          json["status"] = "success";
          json["session_id"] = sessionId;
          (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
      }
    );
}

void UserSelfServiceController::revokeAllSessions(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    if (!sessionStore_)
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "session store unavailable");
        return;
    }

    const std::string publicSub = req->getAttributes()->get<std::string>("userId");
    const std::string excludeParam = req->getParameter("exclude_current");
    const bool excludeCurrent = (excludeParam == "true" || excludeParam == "1");
    const std::string currentSid =
      ::fulla::drogon::utils::sessionStoreId(req->session());
    const std::string exceptSid = excludeCurrent ? currentSid : std::string();

    sessionStore_->revokeAllForUser(
      publicSub,
      exceptSid,
      [req, sharedCb, excludeCurrent, publicSub](fulla::identity::SessionStoreStatus status, size_t revokedCount) {
          if (status != fulla::identity::SessionStoreStatus::Ok)
          {
              respondError(req, sharedCb, "INTERNAL_ERROR", "failed to revoke sessions");
              return;
          }
          if (!excludeCurrent && req->session())
          {
              req->session()->clear();
          }
          if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
          {
              Json::Value details;
              details["revoked_count"] = static_cast<Json::UInt64>(revokedCount);
              details["exclude_current"] = excludeCurrent;
              ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                plugin->getAuditSink(),
                ::fulla::common::observability::audit_events::kSessionRevoked,
                "success", req, publicSub, "session", "all", details);
          }
          Json::Value json(Json::objectValue);
          json["status"] = "success";
          json["revoked_count"] = static_cast<Json::UInt64>(revokedCount);
          (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
      }
    );
}

void UserSelfServiceController::exportMyData(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    const std::string publicSub = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
        p != nullptr && p->getStorageType() == "memory")
    {
        respondError(
          req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "data export requires a database"
        );
        return;
    }

    // Per-user rate limit (max 5 exports / 60s) to prevent export-endpoint abuse.
    {
        static std::mutex exportRlMutex;
        static std::map<std::string, std::vector<int64_t>> exportHistory;
        const int64_t nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now().time_since_epoch()
        )
                                 .count();
        std::lock_guard<std::mutex> lock(exportRlMutex);
        auto &stamps = exportHistory[publicSub];
        stamps.erase(
          std::remove_if(
            stamps.begin(), stamps.end(), [nowSec](int64_t ts) { return nowSec - ts >= 60; }
          ),
          stamps.end()
        );
        if (stamps.size() >= 5)
        {
            respondError(
              req, sharedCb, "RATE_LIMIT_EXCEEDED", "export rate limit exceeded; retry later"
            );
            return;
        }
        stamps.push_back(nowSec);
    }

    struct ExportState
    {
        Json::Value payload{Json::objectValue};
        int32_t internalUserId = 0;
        std::string publicSub;
    };
    auto state = std::make_shared<ExportState>();
    state->publicSub = publicSub;

    auto finishExport = [req, sharedCb, state]() {
        state->payload["schema_version"] = "1.0";
        state->payload["exported_at"] =
          ::trantor::Date::now().toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ");

        // Audit the export event without ever logging the exported payload.
        if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
        {
            ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
              plugin->getAuditSink(),
              ae::kUserDataExported,
              "success",
              req,
              state->publicSub,
              "user",
              state->publicSub
            );
        }

        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(state->payload);
        resp->addHeader("Cache-Control", "no-store");
        resp->addHeader("Pragma", "no-cache");
        resp->addHeader("Content-Disposition", "attachment; filename=\"fulla-user-export.json\"");
        (*sharedCb)(resp);
    };

    auto loadSessionsAndFinish = [this, req, sharedCb, state, finishExport]() {
        if (!sessionStore_)
        {
            state->payload["sessions"] = Json::Value(Json::arrayValue);
            finishExport();
            return;
        }
        sessionStore_->listByUser(
          state->publicSub,
          [req, sharedCb, state, finishExport](
            fulla::identity::SessionStoreStatus status,
            std::vector<fulla::identity::SessionRecord> records
          ) {
              if (status != fulla::identity::SessionStoreStatus::Ok)
              {
                  LOG_ERROR << "exportMyData: session store unavailable for user="
                            << state->publicSub;
                  respondError(
                    req,
                    sharedCb,
                    "INTERNAL_ERROR",
                    "failed to load active sessions for data export"
                  );
                  return;
              }
              Json::Value sessionsArr(Json::arrayValue);
              for (const auto &rec : records)
              {
                  Json::Value item(Json::objectValue);
                  // Prefix-only session identifier so raw session IDs are never
                  // leaked in an offline export bundle.
                  if (rec.sessionId.size() > 8)
                      item["session_id_prefix"] = rec.sessionId.substr(0, 8) + "...";
                  else
                      item["session_id_prefix"] = rec.sessionId;
                  item["ip_address"] = rec.ipAddress;
                  item["user_agent"] = rec.userAgent;
                  item["amr"] = rec.amr;
                  item["created_at"] = static_cast<Json::Int64>(rec.createdAt);
                  item["last_seen_at"] = static_cast<Json::Int64>(rec.lastSeenAt);
                  item["expires_at"] = static_cast<Json::Int64>(rec.expiresAt);
                  sessionsArr.append(item);
              }
              state->payload["sessions"] = std::move(sessionsArr);
              finishExport();
          }
        );
    };

    try
    {
        auto db = ::drogon::app().getDbClient();
        Criteria userCrit(Users::Cols::_public_sub, CompareOperator::EQ, publicSub);
        Criteria activeCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        try
        {
            Mapper<Users>(db).findBy(
              userCrit && activeCrit,
              [req, sharedCb, db, state, loadSessionsAndFinish](const std::vector<Users> &users) {
                  if (users.empty())
                  {
                      respondError(
                        req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "exportMyData: user not found"
                      );
                      return;
                  }
                  const Users &user = users.front();
                  state->internalUserId = user.getValueOfId();

                  // Strict field allowlist: never export password_hash, salt,
                  // mfa_secret, mfa_backup_codes, or internal numeric primary key.
                  Json::Value profile(Json::objectValue);
                  profile["sub"] = user.getValueOfPublicSub();
                  profile["username"] = user.getValueOfUsername();
                  profile["email"] = user.getValueOfEmail();
                  profile["email_verified"] = user.getValueOfEmailVerified();
                  profile["display_name"] = user.getValueOfDisplayName();
                  profile["avatar_url"] = user.getValueOfAvatarUrl();
                  profile["mfa_enabled"] = user.getValueOfMfaEnabled();
                  profile["created_at"] =
                    user.getCreatedAt()
                      ? user.getCreatedAt()->toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ")
                      : "";
                  profile["updated_at"] =
                    user.getUpdatedAt()
                      ? user.getUpdatedAt()->toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ")
                      : "";
                  state->payload["profile"] = std::move(profile);

                  if (user.getCustomAttributes() && !user.getValueOfCustomAttributes().empty())
                  {
                      Json::CharReaderBuilder rb;
                      std::string errs;
                      Json::Value parsed;
                      std::istringstream in(user.getValueOfCustomAttributes());
                      if (Json::parseFromStream(rb, in, &parsed, &errs) && parsed.isObject())
                          state->payload["custom_attributes"] = std::move(parsed);
                      else
                          state->payload["custom_attributes"] = Json::Value(Json::objectValue);
                  }
                  else
                  {
                      state->payload["custom_attributes"] = Json::Value(Json::objectValue);
                  }

                  // Step 2: authorized_apps (Oauth2UserConsents).
                  try
                  {
                      Mapper<Oauth2UserConsents>(db).findBy(
                        Criteria(
                          Oauth2UserConsents::Cols::_internal_user_id,
                          CompareOperator::EQ,
                          state->internalUserId
                        ),
                        [req, sharedCb, db, state, loadSessionsAndFinish](
                          const std::vector<Oauth2UserConsents> &consents
                        ) {
                            struct AppConsent
                            {
                                std::vector<std::string> scopes;
                                std::string grantedAt;
                            };
                            std::map<std::string, AppConsent> byClient;
                            for (const auto &c : consents)
                            {
                                auto &entry = byClient[c.getValueOfClientId()];
                                if (!c.getValueOfScopeName().empty())
                                    entry.scopes.push_back(c.getValueOfScopeName());
                                if (c.getGrantedAt())
                                {
                                    const auto ts =
                                      c.getGrantedAt()->toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ");
                                    if (entry.grantedAt.empty() || ts > entry.grantedAt)
                                        entry.grantedAt = ts;
                                }
                            }
                            Json::Value appsArr(Json::arrayValue);
                            for (const auto &[cid, app] : byClient)
                            {
                                Json::Value item(Json::objectValue);
                                item["client_id"] = cid;
                                Json::Value scopesArr(Json::arrayValue);
                                for (const auto &s : app.scopes)
                                    scopesArr.append(s);
                                item["scopes"] = std::move(scopesArr);
                                item["granted_at"] = app.grantedAt;
                                appsArr.append(std::move(item));
                            }
                            state->payload["authorized_apps"] = std::move(appsArr);

                            // Step 3: organization memberships.
                            try
                            {
                                Mapper<OrganizationMembers>(db).findBy(
                                  Criteria(
                                    OrganizationMembers::Cols::_user_id,
                                    CompareOperator::EQ,
                                    state->internalUserId
                                  ),
                                  [req, sharedCb, db, state, loadSessionsAndFinish](
                                    const std::vector<OrganizationMembers> &memberships
                                  ) {
                                      Json::Value orgsArr(Json::arrayValue);
                                      for (const auto &m : memberships)
                                      {
                                          Json::Value item(Json::objectValue);
                                          item["organization_id"] = m.getValueOfOrganizationId();
                                          item["role"] = m.getValueOfRole();
                                          item["joined_at"] =
                                            m.getCreatedAt()
                                              ? m.getCreatedAt()->toCustomFormattedString(
                                                  "%Y-%m-%dT%H:%M:%SZ"
                                                )
                                              : "";
                                          orgsArr.append(std::move(item));
                                      }
                                      state->payload["organizations"] = std::move(orgsArr);

                                      // Step 4: recent audit events (bounded to 200, newest first).
                                      // Include leading actor_type='user' so idx_audit_actor
                                      // (actor_type, actor_id) is used, and match both public_sub
                                      // and internal numeric user_id (e.g. WebAuthn clone events).
                                      try
                                      {
                                          const std::vector<std::string> actorIds = {
                                            state->publicSub,
                                            std::to_string(state->internalUserId)
                                          };
                                          Mapper<AuditLogs>(db)
                                            .orderBy(AuditLogs::Cols::_timestamp, SortOrder::DESC)
                                            .limit(200)
                                            .findBy(
                                              Criteria(
                                                AuditLogs::Cols::_actor_type,
                                                CompareOperator::EQ,
                                                "user"
                                              ) &&
                                                Criteria(
                                                  AuditLogs::Cols::_actor_id,
                                                  CompareOperator::In,
                                                  actorIds
                                                ),
                                              [state, loadSessionsAndFinish](
                                                const std::vector<AuditLogs> &logs
                                              ) {
                                                  Json::Value logsArr(Json::arrayValue);
                                                  for (const auto &row : logs)
                                                  {
                                                      Json::Value item(Json::objectValue);
                                                      item["timestamp"] =
                                                        row.getTimestamp()
                                                          ? row.getTimestamp()
                                                              ->toCustomFormattedString(
                                                                "%Y-%m-%dT%H:%M:%SZ"
                                                              )
                                                          : "";
                                                      item["action"] = row.getValueOfAction();
                                                      item["outcome"] = row.getValueOfOutcome();
                                                      item["target_type"] =
                                                        row.getValueOfTargetType();
                                                      item["target_id"] = row.getValueOfTargetId();
                                                      item["ip"] = row.getValueOfIp();
                                                      item["request_id"] =
                                                        row.getValueOfRequestId();
                                                      logsArr.append(std::move(item));
                                                  }
                                                  state->payload["audit_events"] =
                                                    std::move(logsArr);
                                                  loadSessionsAndFinish();
                                              },
                                              [req, sharedCb](const DrogonDbException &e) {
                                                  LOG_ERROR << "exportMyData audit query failed: "
                                                            << e.base().what();
                                                  respondError(
                                                    req,
                                                    sharedCb,
                                                    "DB_QUERY_ERROR",
                                                    "failed to load audit events for data export"
                                                  );
                                              }
                                            );
                                      }
                                      catch (...)
                                      {
                                          respondError(
                                            req,
                                            sharedCb,
                                            "DB_QUERY_ERROR",
                                            "exportMyData: AuditLogs Mapper construction failed"
                                          );
                                      }
                                  },
                                  [req, sharedCb](const DrogonDbException &e) {
                                      LOG_ERROR << "exportMyData org query failed: "
                                                << e.base().what();
                                      respondError(
                                        req,
                                        sharedCb,
                                        "DB_QUERY_ERROR",
                                        "failed to load organizations for data export"
                                      );
                                  }
                                );
                            }
                            catch (...)
                            {
                                respondError(
                                  req,
                                  sharedCb,
                                  "DB_QUERY_ERROR",
                                  "exportMyData: OrganizationMembers Mapper construction failed"
                                );
                            }
                        },
                        [req, sharedCb](const DrogonDbException &e) {
                            LOG_ERROR << "exportMyData consents query failed: " << e.base().what();
                            respondError(
                              req,
                              sharedCb,
                              "DB_QUERY_ERROR",
                              "failed to load authorized applications for data export"
                            );
                        }
                      );
                  }
                  catch (...)
                  {
                      respondError(
                        req,
                        sharedCb,
                        "DB_QUERY_ERROR",
                        "exportMyData: Oauth2UserConsents Mapper construction failed"
                      );
                  }
              },
              [req, sharedCb](const DrogonDbException &e) {
                  LOG_ERROR << "exportMyData user query failed: " << e.base().what();
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    "failed to load user profile for data export"
                  );
              }
            );
        }
        catch (...)
        {
            respondError(
              req, sharedCb, "DB_QUERY_ERROR", "exportMyData: Users Mapper construction failed"
            );
        }
    }
    catch (...)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "exportMyData: database unavailable");
    }
}

}  // namespace fulla::drogon::controllers
