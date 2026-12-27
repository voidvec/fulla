// CR-3.4 (W1): Coroutine implementation of GoogleController::login.
// Dispatched via fulla::drogon::coro::dispatchCoro when
// CoroSwitch::isMigratedRoutesEnabled() is true; shares SocialLoginGuard,
// GoogleAuthService, and SocialTokenIssuer with the frozen callback twin.

#include <fulla/drogon/controllers/GoogleController.h>
#include <fulla/drogon/controllers/SocialTokenIssuer.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <json/json.h>

#ifdef WITH_SOCIAL
#include <fulla/identity/SocialAuthService.h>
#endif  // WITH_SOCIAL

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fulla::drogon::controllers
{

namespace
{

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

::drogon::HttpResponsePtr buildGuardError(
  const ::drogon::HttpRequestPtr &req,
  const std::string &code
)
{
    ::drogon::HttpResponsePtr out;
    services::SocialLoginGuard::error(
      req, [&out](const ::drogon::HttpResponsePtr &r) { out = r; }, code
    );
    return out;
}

struct GuardValidationResult
{
    std::string code;
    std::string error;
};

}  // namespace

::drogon::Task<::drogon::HttpResponsePtr> GoogleController::loginCoro(
  const ::drogon::HttpRequestPtr &req
)
{
    using fulla::drogon::coro::await_cb;

    auto validated = co_await await_cb<GuardValidationResult>(
      [this, req](std::function<void(GuardValidationResult)> &&cb) {
          auto shared = std::make_shared<std::function<void(GuardValidationResult)>>(std::move(cb));
          loginGuard_->validate(
            req,
            "google",
            [shared](const std::string &code, const std::string &error) {
                (*shared)(GuardValidationResult{code, error});
            }
          );
      }
    );
    if (!validated.error.empty())
    {
        co_return buildGuardError(req, validated.error);
    }

#ifdef WITH_SOCIAL
    if (!googleAuthService_)
    {
        co_return buildEnvelopeError(
          req, "INTERNAL_ERROR", "google login: GoogleAuthService is not wired"
        );
    }

    auto loginRes = co_await await_cb<fulla::identity::GoogleLoginResult>(
      [this, code = validated.code](std::function<void(fulla::identity::GoogleLoginResult)> &&cb) {
          googleAuthService_->login(code, std::move(cb));
      }
    );
    if (!loginRes.errorCode.empty())
    {
        co_return buildEnvelopeError(
          req, loginRes.errorCode, "google login: " + loginRes.errorCode
        );
    }

    if (!loginRes.publicSub.empty())
    {
        auto *plugin = resolvePlugin();
        if (!plugin)
        {
            co_return buildEnvelopeError(
              req, "INTERNAL_ERROR", "google login: OAuth2Plugin not available"
            );
        }

        auto resp = co_await await_cb<::drogon::HttpResponsePtr>(
          [req, plugin, userId = loginRes.userId, publicSub = loginRes.publicSub](
            std::function<void(::drogon::HttpResponsePtr)> &&cb
          ) {
              auto shared =
                std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
                  [inner = std::move(cb)](const ::drogon::HttpResponsePtr &r) mutable {
                      inner(r);
                  }
                );
              ::fulla::drogon::controllers::SocialTokenIssuer::issueTokensForUser(
                req, shared, plugin, "google", userId, publicSub
              );
          }
        );
        co_return resp;
    }

    // Degraded (service constructed without a repository -- direct
    // construction/tests): preserve the pre-#70 profile-only response shape.
    Json::Value filteredJson;
    filteredJson["sub"] = loginRes.profile.sub;
    filteredJson["name"] = loginRes.profile.name;
    filteredJson["email"] = loginRes.profile.email;
    filteredJson["picture"] = loginRes.profile.picture;
    co_return ::drogon::HttpResponse::newHttpJsonResponse(filteredJson);
#else
    co_return buildEnvelopeError(
      req, "INTERNAL_ERROR", "google login: GoogleAuthService is not wired"
    );
#endif  // WITH_SOCIAL
}

}  // namespace fulla::drogon::controllers
