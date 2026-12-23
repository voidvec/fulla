#pragma once

// B10 / Task 45 (fulla-sdk-refactor, design.md §5.8): split out of the
// former OAuth2StandardController (authorize portion). AutoCreation=false +
// explicit registerController (§5.5); plugin pointer via setPlugin() +
// resolvePlugin() fallback (HealthController pattern).

#include <drogon/HttpController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include <memory>

namespace fulla::identity
{
class ISessionStore;
}

namespace fulla::common::ports
{
class IConsentChallengeStore;
class IFailureRateLimiter;
}

namespace fulla::drogon::controllers
{

class AuthorizationEndpointController
    : public ::drogon::HttpController<AuthorizationEndpointController, false>
{
  public:
    static void initApiDocs();

    void setPlugin(::OAuth2Plugin *plugin)
    {
        plugin_ = plugin;
    }

    void setSessionStore(std::shared_ptr<fulla::identity::ISessionStore> store)
    {
        sessionStore_ = std::move(store);
    }

    void setConsentChallengeStore(
      std::shared_ptr<fulla::common::ports::IConsentChallengeStore> store
    )
    {
        consentChallengeStore_ = std::move(store);
    }

    void setFailureRateLimiter(
      std::shared_ptr<fulla::common::ports::IFailureRateLimiter> limiter
    )
    {
        failureRateLimiter_ = std::move(limiter);
    }

    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AuthorizationEndpointController::authorize, "/oauth2/authorize", ::drogon::Get);
    ADD_METHOD_TO(
      AuthorizationEndpointController::pushedAuthorizationRequest, "/oauth2/par", ::drogon::Post
    );
    METHOD_LIST_END

    void authorize(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    /// RFC 9126 Pushed Authorization Request (PAR) endpoint handler.
    void pushedAuthorizationRequest(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

  private:
    static void initApiDocsImpl();

    ::OAuth2Plugin *plugin_ = nullptr;
    std::shared_ptr<fulla::identity::ISessionStore> sessionStore_;
    std::shared_ptr<fulla::common::ports::IConsentChallengeStore> consentChallengeStore_;
    std::shared_ptr<fulla::common::ports::IFailureRateLimiter> failureRateLimiter_;

    ::OAuth2Plugin *resolvePlugin() const;
};

}  // namespace fulla::drogon::controllers
