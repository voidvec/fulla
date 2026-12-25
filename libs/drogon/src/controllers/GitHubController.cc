#include <fulla/drogon/controllers/GitHubController.h>
#include <drogon/drogon.h>
#include <fulla/drogon/controllers/SocialTokenIssuer.h>
#include <fulla/drogon/coro/CoroSwitch.h>
#include <fulla/drogon/coro/CoroTrampoline.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#ifdef WITH_SOCIAL
#include <fulla/identity/SocialAuthService.h>
#endif  // WITH_SOCIAL

#include "SocialAuthorizeUrl.h"

namespace fulla::drogon::controllers
{

namespace
{

// Emit an Application error via the unified ErrorResponder entry point so the
// body is always an Error Envelope (Requirement 7.1 / 7.3 / 7.5).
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

struct GitHubControllerDocs
{
    GitHubControllerDocs()
    {
        ::fulla::drogon::observability::openapi::EndpointInfo ep;
        ep.path = "/api/github/login";
        ep.method = "POST";
        ep.summary = "GitHub OAuth2 Login";
        ep.description = "Exchange GitHub authorization code for user information.";
        ep.tags = {"External Auth", "GitHub"};
        ep.requiresAuth = false;

        ep.requestBody = social_detail::socialLoginRequestBody();
        ep.description += " Requires code and one-time state in a JSON or form body, "
          "an allowed Origin and the browser binding cookie; query credentials are rejected.";

        ep.responses =
          {{200, "First-party token pair for the GitHub-linked account"},
           {400, "Missing, expired, mismatched or replayed transaction"},
           {404, "Provider unavailable"}, {500, "State service unavailable"},
           {403, "Not linked to a local account and auto-create disabled"},
           {502, "Failed to contact GitHub API"}};

        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(ep);
    }
};

GitHubControllerDocs docs_;

}  // namespace

OAuth2Plugin *GitHubController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<OAuth2Plugin>();
}

void GitHubController::login(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    if (req->method() == ::drogon::Options)
    {
        callback(::drogon::HttpResponse::newHttpResponse());
        return;
    }
    if (!loginGuard_)
    {
        services::SocialLoginGuard::error(req, std::move(callback), "INTERNAL_ERROR");
        return;
    }
    if (fulla::drogon::coro::CoroSwitch::isMigratedRoutesEnabled())
    {
        fulla::drogon::coro::dispatchCoro(
          req,
          services::SocialLoginGuard::noStore(std::move(callback)),
          &GitHubController::loginCoro,
          this
        );
        return;
    }
    auto sharedCb = std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
      services::SocialLoginGuard::noStore(std::move(callback)));
    loginGuard_->validate(req, "github",
      [this, req, sharedCb](const std::string &code, const std::string &error) {
          if (!error.empty())
          {
              services::SocialLoginGuard::error(req,
                [sharedCb](const auto &response) { (*sharedCb)(response); }, error);
              return;
          }
          loginValidated(req, [sharedCb](const auto &response) { (*sharedCb)(response); }, code);
      });
}

void GitHubController::loginValidated(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &code)
{
    auto callbackPtr = CallbackPtr(std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
      std::move(callback)));

#ifdef WITH_SOCIAL
    if (gitHubAuthService_)
    {
        gitHubAuthService_->login(
          code, [this, req, callbackPtr](fulla::identity::GitHubLoginResult result) {
              if (!result.errorCode.empty())
              {
                  respondError(
                    req, callbackPtr, result.errorCode, "github login: " + result.errorCode
                  );
                  return;
              }
              issueTokensForUser(req, callbackPtr, result.userId, result.publicSub);
          }
        );
        return;
    }
#endif  // WITH_SOCIAL

    // D10 (drogon-upgrade-roadmap): the legacy unwired raw-HttpClient fallback
    // path was removed; fail closed when GitHubAuthService is not wired.
    respondError(
      req, callbackPtr, "INTERNAL_ERROR", "github login: GitHubAuthService is not wired"
    );
}

void GitHubController::issueTokensForUser(
  const ::drogon::HttpRequestPtr &req,
  const CallbackPtr &callbackPtr,
  int64_t userId,
  const std::string &userPublicSub
)
{
    auto plugin = resolvePlugin();
    if (!plugin)
    {
        respondError(req, callbackPtr, "INTERNAL_ERROR", "github login: OAuth2Plugin not available");
        return;
    }
    ::fulla::drogon::controllers::SocialTokenIssuer::issueTokensForUser(
      req, callbackPtr, plugin, "github", userId, userPublicSub
    );
}

}  // namespace fulla::drogon::controllers
