// CR-3.4 (W1): Coroutine implementation of UpstreamLoginController::login.
// Dispatched via fulla::drogon::coro::dispatchCoro when
// CoroSwitch::isMigratedRoutesEnabled() is true; shares SocialLoginGuard,
// UpstreamProviderRuntime, OidcUpstreamAuthService, and SocialTokenIssuer with
// the frozen callback twin. Every returned response applies
// SocialLoginGuard::noStore to match the callback twin's no-store wrapper.

#include <fulla/drogon/controllers/UpstreamLoginController.h>

#ifdef WITH_SOCIAL

#include <fulla/drogon/controllers/SocialTokenIssuer.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/services/SocialLoginGuard.h>
#include <fulla/drogon/services/UpstreamProviderRuntime.h>
#include <fulla/identity/OidcUpstreamAuthService.h>
#include <trantor/utils/Logger.h>

#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fulla::drogon::controllers
{

namespace
{

::drogon::HttpResponsePtr applyNoStore(const ::drogon::HttpResponsePtr &resp)
{
    if (!resp)
    {
        return resp;
    }
    ::drogon::HttpResponsePtr out;
    services::SocialLoginGuard::noStore(
      [&out](const ::drogon::HttpResponsePtr &wrapped) { out = wrapped; }
    )(resp);
    return out;
}

::drogon::HttpResponsePtr makeNoStoreError(
  const ::drogon::HttpRequestPtr &req,
  std::string code,
  std::string detailForLog = ""
)
{
    ::drogon::HttpResponsePtr out;
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [&out](const ::drogon::HttpResponsePtr &r) { out = applyNoStore(r); },
      std::move(code),
      std::move(detailForLog)
    );
    return out;
}

struct OidcGuardResult
{
    std::string code;
    std::string nonce;
    std::string codeVerifier;
    std::string error;
};

struct ProviderLookupResult
{
    bool ok = false;
    fulla::identity::UpstreamProviderRecord record;
};

}  // namespace

::drogon::Task<::drogon::HttpResponsePtr> UpstreamLoginController::loginCoro(
  const ::drogon::HttpRequestPtr &req,
  std::string provider
)
{
    using fulla::drogon::coro::await_cb;

    try
    {
        auto guard = loginGuard_;
        auto runtime = runtime_;
        if (!guard || !runtime)
        {
            co_return makeNoStoreError(
              req, "INTERNAL_ERROR", "upstream login: runtime not wired"
            );
        }

        // Hop 1: validate state/origin/cookie and extract OIDC nonce + PKCE verifier.
        auto validated = co_await await_cb<OidcGuardResult>(
          [guard, req, provider](std::function<void(OidcGuardResult)> &&cb) {
              guard->validateWithOidcParams(
                req,
                provider,
                [cb = std::move(cb)](
                  const std::string &code,
                  const std::string &nonce,
                  const std::string &codeVerifier,
                  const std::string &error
                ) { cb(OidcGuardResult{code, nonce, codeVerifier, error}); }
              );
          }
        );
        if (!validated.error.empty())
        {
            co_return makeNoStoreError(
              req, validated.error, "upstream login: " + validated.error
            );
        }

        // Hop 2: resolve enabled registry provider record.
        auto lookup = co_await await_cb<ProviderLookupResult>(
          [runtime, provider](std::function<void(ProviderLookupResult)> &&cb) {
              runtime->findForLogin(
                provider,
                [cb = std::move(cb)](bool ok, fulla::identity::UpstreamProviderRecord record) {
                    cb(ProviderLookupResult{ok, std::move(record)});
                }
              );
          }
        );
        if (!lookup.ok)
        {
            co_return makeNoStoreError(
              req,
              "VALIDATION_RESOURCE_NOT_FOUND",
              "upstream login: provider '" + provider + "' not enabled"
            );
        }

        auto *plugin = resolvePlugin();
        auto service = runtime->oidcService();
        if (!plugin || !service)
        {
            co_return makeNoStoreError(
              req, "INTERNAL_ERROR", "upstream login: plugin/service unavailable"
            );
        }

        const auto endpoints = runtime->endpointsFor(provider);
        // The redirect_uri used at authorize time lives in the guard's
        // dynamic-provider snapshot; the exchange MUST repeat the exact
        // same value (upstreams validate the match).
        std::string redirectUri;
        for (const auto &dynamic : guard->dynamicProviders())
        {
            if (dynamic.key == provider)
            {
                redirectUri = dynamic.redirectUri;
                break;
            }
        }
        if (redirectUri.empty() || endpoints.token.empty() || endpoints.userinfo.empty())
        {
            co_return makeNoStoreError(
              req,
              "INTERNAL_ERROR",
              "upstream login: endpoints unresolved for '" + provider + "'"
            );
        }

        // Hop 3: exchange authorization code and verify OIDC security claims.
        auto loginResult = co_await await_cb<fulla::identity::OidcUpstreamAuthService::LoginResult>(
          [service,
           record = std::move(lookup.record),
           endpoints,
           redirectUri,
           code = std::move(validated.code),
           expectedNonce = std::move(validated.nonce),
           codeVerifier = std::move(validated.codeVerifier)](
            std::function<void(fulla::identity::OidcUpstreamAuthService::LoginResult)> &&cb
          ) {
              service->loginWithSecurity(
                record, endpoints, redirectUri, code, expectedNonce, codeVerifier, std::move(cb)
              );
          }
        );
        if (!loginResult.errorCode.empty())
        {
            co_return makeNoStoreError(
              req,
              loginResult.errorCode,
              "upstream login (" + provider + "): " + loginResult.errorCode
            );
        }

        // Hop 4: issue first-party token pair and apply no-store headers.
        auto resp = co_await await_cb<::drogon::HttpResponsePtr>(
          [this,
           req,
           provider,
           userId = loginResult.userId,
           publicSub = std::move(loginResult.publicSub)](
            std::function<void(::drogon::HttpResponsePtr)> &&cb
          ) {
              auto shared =
                std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
                  [inner = std::move(cb)](const ::drogon::HttpResponsePtr &r) { inner(r); }
                );
              SocialTokenIssuer::issueTokensForUser(
                req, shared, resolvePlugin(), provider, userId, publicSub
              );
          }
        );
        co_return applyNoStore(resp);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "UpstreamLoginController::loginCoro exception: " << e.what();
        co_return makeNoStoreError(
          req, "INTERNAL_ERROR", "upstream login: " + std::string(e.what())
        );
    }
    catch (...)
    {
        LOG_ERROR << "UpstreamLoginController::loginCoro unknown exception";
        co_return makeNoStoreError(req, "INTERNAL_ERROR", "upstream login: unknown error");
    }
}

}  // namespace fulla::drogon::controllers

#endif  // WITH_SOCIAL
