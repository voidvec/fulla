// Pilot 1 (CR-3.1): Coroutine implementation of PasswordResetController.
// Dispatched via fulla::drogon::coro::dispatchCoro when
// CoroSwitch::isMigratedRoutesEnabled() is true. Reuses every value-returning
// DB/session step from internal PasswordResetSteps.h via await_cb with zero
// nested callbacks and zero extra Mapper/execSqlAsync sites.

#include "../services/PasswordResetSteps.h"
#include <fulla/drogon/controllers/PasswordResetController.h>
#include <fulla/drogon/coro/AwaitCb.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/utils/EmailNormalizer.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/services/EmailTemplateService.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/PasswordHasher.h>
#include <fulla/drogon/validation/RuleSet.h>

#include <drogon/drogon.h>

#include <chrono>
#include <cstdint>
#include <string>

namespace fulla::drogon::controllers
{

namespace
{

using fulla::common::result::Result;
using fulla::drogon::coro::await_cb;
namespace steps = fulla::drogon::services::password_reset_internal;

::drogon::HttpResponsePtr buildEnvelopeError(
  const ::drogon::HttpRequestPtr &req,
  std::string code,
  std::string detailForLog = ""
)
{
    ::drogon::HttpResponsePtr out;
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [&out](const ::drogon::HttpResponsePtr &r) { out = r; },
      std::move(code),
      std::move(detailForLog)
    );
    return out;
}

::drogon::orm::DbClientPtr tryGetDbClient()
{
    try
    {
        return ::drogon::app().getDbClient();
    }
    catch (...)
    {
        return nullptr;
    }
}

}  // namespace

::drogon::Task<::drogon::HttpResponsePtr> PasswordResetController::requestCoro(
  const ::drogon::HttpRequestPtr &req
)
{
    std::string email;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json && json->isObject())
        {
            if (!steps::extractOptionalJsonString(*json, "email", email))
            {
                co_return buildEnvelopeError(
                  req,
                  "VALIDATION_INVALID_INPUT",
                  "password-reset request: email must be a string"
                );
            }
        }
    }
    else
    {
        email = req->getParameter("email");
    }

    if (email.empty())
    {
        co_return buildEnvelopeError(
          req,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "password-reset request: email is required"
        );
    }

    email = ::fulla::common::utils::normalizeEmail(email);

    auto db = tryGetDbClient();
    if (!db)
    {
        co_return buildEnvelopeError(req, "DB_CONNECTION_ERROR", "Database unavailable");
    }

    Json::Value okJson;
    okJson["message"] = "If the email exists, a reset link has been sent";

    auto userRes = co_await await_cb<Result<int32_t>>(
      [db, email](std::function<void(Result<int32_t>)> &&cb) {
          steps::findActiveUserIdByEmail(db, email, std::move(cb));
      }
    );
    if (!userRes.ok())
    {
        LOG_ERROR << "Password reset lookup failed: " << userRes.error().details;
        co_return ::drogon::HttpResponse::newHttpJsonResponse(okJson);
    }

    const int32_t userId = userRes.value();
    const std::string rawToken = ::fulla::drogon::utils::generateSecureToken();
    const std::string tokenHash = ::fulla::drogon::utils::hashToken(rawToken);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();
    const int64_t expiresAt = now + 900;  // 15 minutes

    auto insRes = co_await await_cb<Result<bool>>(
      [db, userId, tokenHash, expiresAt](std::function<void(Result<bool>)> &&cb) {
          steps::insertResetToken(db, userId, tokenHash, expiresAt, std::move(cb));
      }
    );
    if (!insRes.ok())
    {
        LOG_ERROR << "Failed to store reset token: " << insRes.error().details;
        co_return ::drogon::HttpResponse::newHttpJsonResponse(okJson);
    }

    const auto &customConfig = ::drogon::app().getCustomConfig();
    std::string frontendUrl = "http://localhost:5173";
    if (customConfig.isMember("frontend") && customConfig["frontend"].isMember("url"))
        frontendUrl = customConfig["frontend"]["url"].asString();
    const std::string resetLink = frontendUrl + "/reset-password?token=" + rawToken;

    services::EmailTemplateService::send(
      services::EmailTemplateService::kKeyPasswordReset,
      services::EmailTemplateService::resolveLocale(req),
      email,
      {{"reset_link", resetLink}}
    );

    co_return ::drogon::HttpResponse::newHttpJsonResponse(okJson);
}

::drogon::Task<::drogon::HttpResponsePtr> PasswordResetController::confirmCoro(
  const ::drogon::HttpRequestPtr &req
)
{
    std::string token;
    std::string newPassword;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json && json->isObject())
        {
            if (
              !steps::extractOptionalJsonString(*json, "token", token) ||
              !steps::extractOptionalJsonString(*json, "new_password", newPassword)
            )
            {
                co_return buildEnvelopeError(
                  req,
                  "VALIDATION_INVALID_INPUT",
                  "password-reset confirm: token and new_password must be strings"
                );
            }
        }
    }
    else
    {
        token = req->getParameter("token");
        newPassword = req->getParameter("new_password");
    }

    if (token.empty() || newPassword.empty())
    {
        co_return buildEnvelopeError(
          req,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "password-reset confirm: token and new_password are required"
        );
    }

    if (newPassword.length() < fulla::drogon::validation::RuleSet::passwordMinLength())
    {
        co_return buildEnvelopeError(
          req,
          "VALIDATION_PASSWORD_TOO_SHORT",
          "password-reset confirm: password must be at least " +
            std::to_string(fulla::drogon::validation::RuleSet::passwordMinLength()) + " characters"
        );
    }

    const std::string tokenHash = ::fulla::drogon::utils::hashToken(token);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();

    auto db = tryGetDbClient();
    if (!db)
    {
        co_return buildEnvelopeError(req, "DB_CONNECTION_ERROR", "Database unavailable");
    }

    auto tokenRes = co_await await_cb<Result<int32_t>>(
      [db, tokenHash, now](std::function<void(Result<int32_t>)> &&cb) {
          steps::consumeResetToken(db, tokenHash, now, std::move(cb));
      }
    );
    if (!tokenRes.ok())
    {
        co_return buildEnvelopeError(req, tokenRes.error().code, tokenRes.error().details);
    }

    const int32_t userId = tokenRes.value();
    std::string newHash;
    try
    {
        newHash = ::fulla::common::utils::PasswordHasher::hash(newPassword);
    }
    catch (const std::exception &e)
    {
        co_return buildEnvelopeError(
          req, "INTERNAL_ERROR", std::string("Password hashing failed: ") + e.what()
        );
    }

    auto updateRes = co_await await_cb<Result<std::string>>(
      [db, userId, newHash](std::function<void(Result<std::string>)> &&cb) {
          steps::updateUserPassword(db, userId, newHash, std::move(cb));
      }
    );
    if (!updateRes.ok())
    {
        co_return buildEnvelopeError(req, updateRes.error().code, updateRes.error().details);
    }

    const std::string publicSub = updateRes.value();
    const std::string userIdStr = std::to_string(userId);
    const std::string sessionKey = publicSub.empty() ? userIdStr : publicSub;

    co_await await_cb<void>([db, publicSub, userIdStr](std::function<void()> &&cb) {
        steps::revokeAccessTokens(db, publicSub, userIdStr, std::move(cb));
    });
    co_await await_cb<void>([db, publicSub, userIdStr](std::function<void()> &&cb) {
        steps::revokeRefreshTokens(db, publicSub, userIdStr, std::move(cb));
    });
    co_await await_cb<void>([db, userId](std::function<void()> &&cb) {
        steps::invalidateOtherResetTokens(db, userId, std::move(cb));
    });

    // Note: Drogon Session::clear() is internally mutex-guarded and safe after
    // DB co_await resumption on a DB IO thread.
    if (req->session())
    {
        req->session()->clear();
    }

    co_await await_cb<void>([sessionKey](std::function<void()> &&cb) {
        steps::revokeBrowserSessions(sessionKey, std::move(cb));
    });

    if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>())
    {
        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
          plugin->getAuditSink(),
          ::fulla::common::observability::audit_events::kPasswordReset,
          "success",
          req,
          userIdStr,
          "user",
          userIdStr
        );
    }

    Json::Value respJson;
    respJson["message"] = "Password reset successful";
    respJson["note"] = "All existing sessions have been revoked";
    co_return ::drogon::HttpResponse::newHttpJsonResponse(respJson);
}

}  // namespace fulla::drogon::controllers
