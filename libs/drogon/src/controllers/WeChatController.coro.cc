// CR-3.4 (W1): Coroutine implementation of WeChatController::login.
// Dispatched via fulla::drogon::coro::dispatchCoro when
// CoroSwitch::isMigratedRoutesEnabled() is true; shares SocialLoginGuard,
// WeChatAuthService, and SocialTokenIssuer with the frozen callback twin.

#include <fulla/drogon/controllers/SocialTokenIssuer.h>
#include <fulla/drogon/controllers/WeChatController.h>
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

::drogon::Task<::drogon::HttpResponsePtr> WeChatController::loginCoro(
  const ::drogon::HttpRequestPtr &req
)
{
    using fulla::drogon::coro::await_cb;

    auto validated = co_await await_cb<GuardValidationResult>(
      [this, req](std::function<void(GuardValidationResult)> &&cb) {
          auto shared = std::make_shared<std::function<void(GuardValidationResult)>>(std::move(cb));
          loginGuard_->validate(
            req,
            "wechat",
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
    if (!weChatAuthService_)
    {
        co_return buildEnvelopeError(
          req, "INTERNAL_ERROR", "wechat login: WeChatAuthService is not wired"
        );
    }

    auto loginRes = co_await await_cb<fulla::identity::WeChatLoginResult>(
      [this, code = validated.code](std::function<void(fulla::identity::WeChatLoginResult)> &&cb) {
          weChatAuthService_->login(code, std::move(cb));
      }
    );
    if (!loginRes.errorCode.empty())
    {
        co_return buildEnvelopeError(
          req, loginRes.errorCode, "wechat login: " + loginRes.errorCode
        );
    }

    if (!loginRes.publicSub.empty())
    {
        auto *plugin = resolvePlugin();
        if (!plugin)
        {
            co_return buildEnvelopeError(
              req, "INTERNAL_ERROR", "wechat login: OAuth2Plugin not available"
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
                req, shared, plugin, "wechat", userId, publicSub
              );
          }
        );
        co_return resp;
    }

    // Degraded (service constructed without a repository -- direct
    // construction/tests): preserve the pre-#70 profile-only response shape.
    Json::Value filteredJson;
    filteredJson["openid"] = loginRes.profile.openid;
    filteredJson["nickname"] = loginRes.profile.nickname;
    filteredJson["headimgurl"] = loginRes.profile.headimgurl;
    filteredJson["sex"] = loginRes.profile.sex;
    filteredJson["city"] = loginRes.profile.city;
    filteredJson["province"] = loginRes.profile.province;
    filteredJson["country"] = loginRes.profile.country;
    co_return ::drogon::HttpResponse::newHttpJsonResponse(filteredJson);
#else
    co_return buildEnvelopeError(
      req, "INTERNAL_ERROR", "wechat login: WeChatAuthService is not wired"
    );
#endif  // WITH_SOCIAL
}

}  // namespace fulla::drogon::controllers
