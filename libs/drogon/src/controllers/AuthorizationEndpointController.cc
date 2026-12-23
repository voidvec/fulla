#include <fulla/drogon/controllers/AuthorizationEndpointController.h>
#include "../observability/ControllerLatency.h"
#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/ports/IConsentChallengeStore.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>
#include <fulla/oauth2/access/ScopeDecision.h>
#include <fulla/drogon/authz/OrgContextGate.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/oauth2/protocol/ClientAssertionVerifier.h>
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ParService.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/drogon/utils/OrgContextSlots.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/drogon/validation/HttpResponder.h>
#include <fulla/drogon/error/OAuth2ErrorHandler.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/ConsentCsrfSlots.h>
#include <fulla/drogon/utils/PortalUrl.h>
#include <fulla/identity/ISessionStore.h>
#include "AuthorizationCodeResponse.h"
#include "ConsentRedirect.h"
#include "ParAuthTxStore.h"
#include "ResourceIndicatorRequest.h"
#include "SessionAuthority.h"
#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <sstream>

using namespace fulla::drogon::controllers;
using namespace fulla::drogon::observability::openapi;

namespace
{
bool allowInsecureResourceUriFromConfig()
{
    const auto &customConfig = ::drogon::app().getCustomConfig();
    if (
      customConfig.isMember("auth") &&
      customConfig["auth"].isMember("allow_insecure_resource_uri") &&
      customConfig["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return customConfig["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

// F-007 (RFC 6749 §4.1.2.1): once client_id and redirect_uri have been
// verified, every authorization-endpoint error MUST be delivered as a 302
// back to the client's redirect_uri with error/error_description/state in
// the query -- never as a direct JSON/HTML 4xx.
::drogon::HttpResponsePtr buildAuthorizeErrorRedirect(
  const std::string &redirectUri,
  const std::string &error,
  const std::string &description,
  const std::string &state,
  const std::string &issuer = ""
)
{
    // Each value belongs to the verified callback query, not a complete URI.
    std::string location =
      redirectUri + ::fulla::drogon::utils::authorizeUrlQuerySeparator(redirectUri) +
      "error=" + ::drogon::utils::urlEncodeComponent(error);
    if (!description.empty())
        location += "&error_description=" + ::drogon::utils::urlEncodeComponent(description);
    if (!state.empty())
        location += "&state=" + ::drogon::utils::urlEncodeComponent(state);
    if (!issuer.empty())
        location += "&iss=" + ::drogon::utils::urlEncodeComponent(issuer);
    return ::drogon::HttpResponse::newRedirectionResponse(location);
}
std::string extractCandidateClientIdFromAssertion(const std::string &assertion)
{
    size_t dot1 = assertion.find('.');
    if (dot1 == std::string::npos)
        return "";
    size_t dot2 = assertion.find('.', dot1 + 1);
    if (dot2 == std::string::npos || dot2 <= dot1 + 1)
        return "";
    std::string payloadB64 = assertion.substr(dot1 + 1, dot2 - dot1 - 1);
    for (char &c : payloadB64)
    {
        if (c == '-')
            c = '+';
        else if (c == '_')
            c = '/';
    }
    while (payloadB64.size() % 4 != 0)
        payloadB64.push_back('=');
    try
    {
        std::string decoded = ::drogon::utils::base64Decode(payloadB64);
        Json::Value payload;
        Json::CharReaderBuilder rb;
        std::string errs;
        std::istringstream iss(decoded);
        if (!Json::parseFromStream(rb, iss, &payload, &errs) || !payload.isObject())
            return "";
        if (payload.isMember("sub") && payload["sub"].isString())
            return payload["sub"].asString();
    }
    catch (...)
    {
        return "";
    }
    return "";
}

}  // namespace

namespace fulla::drogon::controllers
{

::OAuth2Plugin *AuthorizationEndpointController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<::OAuth2Plugin>();
}

void AuthorizationEndpointController::initApiDocs()
{
    static std::once_flag docsOnce;
    std::call_once(docsOnce, [] { initApiDocsImpl(); });
}

void AuthorizationEndpointController::initApiDocsImpl()
{
    // Authorize endpoint
    fulla::drogon::observability::openapi::EndpointInfo authorizeEndpoint;
    authorizeEndpoint.path = "/oauth2/authorize";
    authorizeEndpoint.method = "GET";
    authorizeEndpoint.summary = "Request authorization";
    authorizeEndpoint.description = "OAuth2 authorization endpoint - initiates authorization flow";
    authorizeEndpoint.tags = {"OAuth2", "Authorization"};
    authorizeEndpoint.parameters =
      {{"client_id",
        "Client identifier (required)",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        true},
       {"redirect_uri",
        "Redirect URI (required)",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        true},
       {"response_type",
        "Response type, must be 'code' (required)",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        true},
       {"scope",
        "Requested scope (optional)",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        false},
       {"state",
        "Opaque state (authorize requires 8-512 bytes). Query-component encoded on "
        "redirects and preserved after one standard query decode, including delimiters.",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        false},
       {"prompt",
        "Space-separated prompt values (none|login|consent). "
        "none forbids UI; login forces re-auth; consent forces the consent "
        "screen (OIDC Core §3.1.2.1).",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        false},
       {"max_age",
        "Maximum allowable age of the user's authentication in seconds. If "
        "the session auth_time is older, re-authentication is forced.",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        false},
       {"org_id",
        "Organization context hint (v1.4.0): integer id or slug of the "
        "organization this authorization is made in. Accepted only when "
        "the user is a current member and the client belongs to that "
        "organization; otherwise a uniform inline error (no redirect). "
        "Combine with the org scope to receive org_ctx claims.",
        fulla::drogon::observability::openapi::ParameterType::STRING,
        fulla::drogon::observability::openapi::ParameterLocation::QUERY,
        false}};
    authorizeEndpoint
      .responses = {{302, "Redirect to client with authorization code"}, {400, "Invalid request"}};
    authorizeEndpoint.requiresAuth = false;
    OpenApiGenerator::addEndpoint(authorizeEndpoint);

    // RFC 9126 Pushed Authorization Request (PAR) endpoint
    fulla::drogon::observability::openapi::EndpointInfo parEndpoint;
    parEndpoint.path = "/oauth2/par";
    parEndpoint.method = "POST";
    parEndpoint.summary = "Pushed Authorization Request (PAR)";
    parEndpoint.description =
      "RFC 9126 Pushed Authorization Request endpoint. Authenticates the client "
      "and stores authorization parameters, returning a single-use request_uri.";
    parEndpoint.tags = {"OAuth2", "Authorization"};
    parEndpoint.responses =
      {{201, "Pushed authorization request accepted"},
       {400, "Invalid request"},
       {401, "Client authentication failed"}};
    parEndpoint.requiresAuth = false;
    OpenApiGenerator::addEndpoint(parEndpoint);
}

void AuthorizationEndpointController::authorize(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    callback = ::fulla::drogon::observability::detail::observeControllerRequest(
      plugin_, "authorize", std::move(callback)
    );
    auto plugin = resolvePlugin();
    if (!plugin)
    {
        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(::drogon::k500InternalServerError);
        resp->setBody("OAuth2 Plugin not loaded");
        callback(resp);
        return;
    }

    auto params = req->getParameters();
    const std::string initialClientId = params["client_id"];
    const std::string requestUri = params["request_uri"];
    auto sharedTopCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    auto continueAuthorize =
      [this, plugin, req, sharedTopCb](
        fulla::oauth2::protocol::ParRequest resolvedParReq, bool usedPar) mutable {
        auto callback = [sharedTopCb](const ::drogon::HttpResponsePtr &r) { (*sharedTopCb)(r); };
        const std::string clientId = resolvedParReq.clientId;
        const std::string responseType = resolvedParReq.responseType;
        const std::string redirectUri = resolvedParReq.redirectUri;
        const std::string scope = resolvedParReq.scope;
        const std::string state = resolvedParReq.state;
        const std::string codeChallenge = resolvedParReq.codeChallenge;
        const std::string codeChallengeMethod = resolvedParReq.codeChallengeMethod;
        const std::string nonce = resolvedParReq.nonce;
        const std::string promptParam = resolvedParReq.prompt;
        const std::string maxAgeParam = resolvedParReq.maxAge;
        const std::string parOrgId = resolvedParReq.orgId;

    // Parse the prompt values once (space-separated).
    std::vector<std::string> promptValues;
    {
        std::stringstream pss(promptParam);
        std::string pitem;
        while (std::getline(pss, pitem, ' '))
        {
            if (!pitem.empty())
                promptValues.push_back(pitem);
        }
    }
    auto promptHas = [&promptValues](const std::string &v) {
        return std::find(promptValues.begin(), promptValues.end(), v) != promptValues.end();
    };

    // F-022 (OIDC Core §3.1.2.1): prompt=none combined with any other value
    // is a malformed request -> invalid_request direct 400 (not a redirect:
    // the request is self-contradictory before client_id/redirect_uri are
    // even validated, so this is a client error per F-007's "direct 4xx for
    // malformed-request" rule).
    if (promptHas("none") && promptValues.size() > 1)
    {
        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(::drogon::k400BadRequest);
        resp->setBody(
          "prompt=none cannot be combined with other prompt values (OIDC Core §3.1.2.1)"
        );
        callback(resp);
        return;
    }

    // P0-4: State Parameter Enforcement
    if (state.empty())
    {
        LOG_WARN
          << "Authorization request missing state parameter (CSRF vulnerability) for client: "
          << clientId;
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_requests_total",
              fulla::common::ports::MetricLabels{{"endpoint", "authorize"}, {"status", "400"}}
            );
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_login_failures_total",
              fulla::common::ports::MetricLabels{{"reason", "missing_state_parameter"}}
            );

        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(::drogon::k400BadRequest);
        resp->setBody(
          "state parameter is required for CSRF protection. "
          "Please include a state parameter in your authorization request."
        );
        callback(resp);
        return;
    }

    if (state.length() < 8 || state.length() > 512)
    {
        LOG_WARN << "Authorization request has invalid state parameter length (must be 8-512 "
                    "chars) for client: "
                 << clientId << ", state length: " << state.length();
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_requests_total",
              fulla::common::ports::MetricLabels{{"endpoint", "authorize"}, {"status", "400"}}
            );
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_login_failures_total",
              fulla::common::ports::MetricLabels{{"reason", "invalid_state_parameter"}}
            );

        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(::drogon::k400BadRequest);
        resp->setBody("state parameter must be between 8 and 512 characters.");
        callback(resp);
        return;
    }

    LOG_DEBUG << "Authorization request with valid state parameter for client: " << clientId
              << ", state: " << state.substr(0, 8) << "...";

    // F-022: collapse the parsed prompt/max_age into the booleans the
    // downstream branches act on, so the async chain only needs to thread a
    // few flags (not the raw strings).
    bool promptNone = promptHas("none");
    bool promptLogin = promptHas("login");
    bool promptConsent = promptHas("consent");
    // max_age: integer seconds. Invalid (non-numeric / negative) is treated
    // as absent to stay lenient with malformed clients (OIDC Core §3.1.2.1
    // only specifies the semantics for a valid max_age).
    int64_t maxAgeSeconds = -1;
    if (!maxAgeParam.empty())
    {
        try
        {
            maxAgeSeconds = std::stoll(maxAgeParam);
            if (maxAgeSeconds < 0)
                maxAgeSeconds = -1;
        }
        catch (const std::exception &)
        {
            maxAgeSeconds = -1;
        }
    }

    // Validate Client (Async)
    // #233: existence + governance gate only. Authorize is a front-channel
    // endpoint where a confidential client cannot authenticate (RFC 6749
    // 3.1); the old empty-secret validateClient call rejected every
    // CONFIDENTIAL client right here.
    plugin->validateClientForAuthorize(
      clientId,
      [this,
       plugin,
       consentStore = consentChallengeStore_,
       clientId,
       redirectUri,
       scope,
       state,
       responseType,
       codeChallenge,
       codeChallengeMethod,
       nonce,
       req,
       promptNone,
       promptLogin,
       promptConsent,
       maxAgeSeconds,
       usedPar,
       parOrgId,
       resolvedParReq,
       callback = std::move(callback)](bool validClient) mutable {
          if (!validClient)
          {
              if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                  m->incrementCounter(
                    "oauth2_requests_total",
                    fulla::common::ports::MetricLabels{{"endpoint", "authorize"}, {"status", "400"}}
                  );
              if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                  m->incrementCounter(
                    "oauth2_login_failures_total",
                    fulla::common::ports::MetricLabels{{"reason", "invalid_client_id"}}
                  );

              auto resp = ::drogon::HttpResponse::newHttpResponse();
              resp->setStatusCode(::drogon::k400BadRequest);
              resp->setBody("Invalid client_id");
              callback(resp);
              return;
          }

          auto sharedAuthCb =
            std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
              std::move(callback)
            );
          auto continueWithRedirectValidation =
            [this,
             plugin,
             consentStore,
             clientId,
             redirectUri,
             scope,
             state,
             responseType,
             codeChallenge,
             codeChallengeMethod,
             nonce,
             req,
             promptNone,
             promptLogin,
             promptConsent,
             maxAgeSeconds,
             usedPar,
             parOrgId,
             resolvedParReq,
             sharedAuthCb](
              std::vector<std::string> clientAllowedResources,
              std::string clientOfflinePolicy
            ) mutable {
                std::function<void(const ::drogon::HttpResponsePtr &)> callback =
                  [sharedAuthCb](const ::drogon::HttpResponsePtr &r) { (*sharedAuthCb)(r); };
          // Validate Redirect URI (Async)
          plugin->validateRedirectUri(
            clientId,
            redirectUri,
            [this,
             plugin,
             consentStore,
             clientId,
             redirectUri,
             scope,
             state,
             responseType,
             codeChallenge,
             codeChallengeMethod,
             nonce,
             req,
             promptNone,
             promptLogin,
             promptConsent,
             maxAgeSeconds,
             usedPar,
             parOrgId,
             resolvedParReq,
             clientAllowedResources = std::move(clientAllowedResources),
             clientOfflinePolicy = std::move(clientOfflinePolicy),
             callback = std::move(callback)](bool validUri) mutable {
                if (!validUri)
                {
                    auto resp = ::drogon::HttpResponse::newHttpResponse();
                    resp->setStatusCode(::drogon::k400BadRequest);
                    resp->setBody("Invalid redirect_uri");
                    callback(resp);
                    return;
                }

                // RFC 8707 (v1.8.0 R2): validate and canonicalize non-PAR
                // `resource` query parameters AFTER redirect_uri verification
                // so invalid_target / invalid_request errors redirect back to
                // the registered redirect_uri (F-007 / RFC 6749 §4.1.2.1).
                if (!usedPar)
                {
                    const bool allowInsecure = allowInsecureResourceUriFromConfig();
                    std::string rawQuery = req->query();
                    if (rawQuery.empty())
                    {
                        const std::string fallbackRes = req->getParameter("resource");
                        if (!fallbackRes.empty())
                            rawQuery = "resource=" + ::drogon::utils::urlEncodeComponent(fallbackRes);
                    }
                    auto parsedRes =
                      ::fulla::drogon::controllers::detail::parseAuthorizeResourceIndicators(
                        rawQuery, allowInsecure
                      );
                    if (parsedRes.invalidRequest)
                    {
                        callback(buildAuthorizeErrorRedirect(
                          redirectUri,
                          "invalid_request",
                          parsedRes.errorDescription,
                          state,
                          plugin->getIssuer()
                        ));
                        return;
                    }
                    if (parsedRes.invalidTarget)
                    {
                        callback(buildAuthorizeErrorRedirect(
                          redirectUri,
                          "invalid_target",
                          parsedRes.errorDescription,
                          state,
                          plugin->getIssuer()
                        ));
                        return;
                    }
                    for (const auto &r : parsedRes.resources)
                    {
                        if (!fulla::oauth2::protocol::isResourceAllowedForClient(
                              r, clientAllowedResources, allowInsecure))
                        {
                            callback(buildAuthorizeErrorRedirect(
                              redirectUri,
                              "invalid_target",
                              "Requested resource is not allowed for this client",
                              state,
                              plugin->getIssuer()
                            ));
                            return;
                        }
                    }
                    resolvedParReq.resources = std::move(parsedRes.resources);
                    resolvedParReq.fromPar = false;
                }

                // F-013 (RFC 7636 §4.2) + P0-5 (#259): S256-only (RFC 9700
                // §2.1.1 direction), enforced unconditionally since P1-1
                // (the v1.5.0 auth.allow_pkce_plain transition window is
                // closed);
                // an omitted method no longer defaults to plain (the RFC
                // 7636 §4.3 default) — a challenge must name S256. All
                // method checks are gated on a challenge being PRESENT: a
                // challenge-less request is handled by the PKCE-required
                // policy further down (or legitimately proceeds where that
                // policy is disabled), exactly as before P0-5 — the
                // no-session prompt=none/consent legs must still reach the
                // login_required / login-redirect branches.
                // client_id/redirect_uri are already verified above, so per
                // the F-007 rule the errors redirect back to the client.
                if (!codeChallenge.empty())
                {
                    // P1-1: the auth.allow_pkce_plain escape hatch that
                    // shipped in v1.5.0 is REMOVED (the one-release
                    // transition window closed) — plain is unconditionally
                    // rejected.
                    if (codeChallengeMethod == "plain")
                    {
                        callback(
                          buildAuthorizeErrorRedirect(
                            redirectUri,
                            "invalid_request",
                            "code_challenge_method 'plain' is not allowed; use S256",
                            state,
                            plugin->getIssuer()
                          )
                        );
                        return;
                    }
                    if (codeChallengeMethod.empty())
                    {
                        callback(
                          buildAuthorizeErrorRedirect(
                            redirectUri,
                            "invalid_request",
                            "code_challenge_method is required when code_challenge is "
                            "present (S256)",
                            state,
                            plugin->getIssuer()
                          )
                        );
                        return;
                    }
                    if (codeChallengeMethod != "S256")
                    {
                        callback(
                          buildAuthorizeErrorRedirect(
                            redirectUri,
                            "invalid_request",
                            "code_challenge_method must be 'S256'",
                            state,
                            plugin->getIssuer()
                          )
                        );
                        return;
                    }
                }

                // P2-6(4) audit fix: reject a malformed code_challenge
                // upfront (RFC 7636 4.2: 43-128 chars of [A-Za-z0-9-._~]).
                // An over-long value would otherwise overflow the
                // VARCHAR(128) column and surface as a dead code at
                // exchange time.
                if (!codeChallenge.empty() &&
                    !fulla::drogon::utils::isValidCodeChallenge(codeChallenge))
                {
                    callback(buildAuthorizeErrorRedirect(
                      redirectUri,
                      "invalid_request",
                      "code_challenge must be 43-128 characters of [A-Za-z0-9-._~]",
                      state,
                      plugin->getIssuer()
                    ));
                    return;
                }

                std::vector<std::string> requestedScopes;
                std::stringstream ss(scope);
                std::string scopeItem;
                while (std::getline(ss, scopeItem, ' '))
                {
                    if (!scopeItem.empty())
                    {
                        requestedScopes.push_back(scopeItem);
                    }
                }

                // B10 / Task 45: the scope/role/consent decision is now driven
                // by the Domain-layer AuthorizationService (evaluateScopes),
                // replacing the old inline 3-tier chain
                // (validateClientScopes -> validateUserRolesForScopes ->
                // checkUserConsentAndProceed). The engine returns a single
                // ScopeValidationSummary the controller maps to a response.
                auto sharedCb =
                  std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
                    std::move(callback)
                  );
                auto runWithSession = std::make_shared<std::function<void(
                  std::string, std::string, bool, bool, std::optional<int64_t>, std::optional<std::string>)>>(
                  [plugin,
                   consentStore,
                   req,
                   clientId,
                   redirectUri,
                   state,
                   scope,
                   responseType,
                   codeChallenge,
                   codeChallengeMethod,
                   nonce,
                   promptNone,
                   promptLogin,
                   promptConsent,
                   maxAgeSeconds,
                   requestedScopes,
                   usedPar,
                   parOrgId,
                   resolvedParReq,
                   clientOfflinePolicy,
                   sharedCb](
                    std::string userId,
                    std::string publicSub,
                    bool mfaPendingSession,
                    bool mustChangePasswordSession,
                    std::optional<int64_t> storeAuthTime,
                    std::optional<std::string> storeAmr
                  ) mutable {
                    auto callback = [sharedCb](const ::drogon::HttpResponsePtr &resp) {
                        (*sharedCb)(resp);
                    };

                if (userId.empty() || publicSub.empty() || mfaPendingSession || mustChangePasswordSession)
                {
                    // F-022 (OIDC Core §3.1.2.1): prompt=none requires that
                    // no UI be shown. Without a fully usable session (none,
                    // MFA-pending, or password-change-pending) the request
                    // cannot be satisfied non-interactively -> return an
                    // error redirect with login_required (never show UI).
                    if (promptNone)
                    {
                        callback(buildAuthorizeErrorRedirect(
                          redirectUri,
                          "login_required",
                          "prompt=none requested but no fully authenticated session",
                          state,
                          plugin->getIssuer()
                        ));
                        return;
                    }
                    // #145: flagged accounts are routed to their portal's
                    // login page (fulla-admin-console -> admin_console.url, other
                    // clients -> frontend.url; PR #157 review MAJOR 4), which
                    // renders the inline change-password form; no authorize
                    // context is carried (no return URL -> no open redirect).
                    if (mustChangePasswordSession)
                    {
                        auto resp = ::drogon::HttpResponse::newRedirectionResponse(
                          ::fulla::drogon::utils::mustChangePasswordRedirectUrl(clientId)
                        );
                        callback(resp);
                        return;
                    }
                    // Not logged in (or MFA-pending -> re-authenticate to
                    // complete the second factor) -> redirect to the login
                    // screen. The target is configurable
                    // (oauth2.login_url, default the backend's own /login)
                    // and may already carry a query string -- see
                    // authorizeLoginUrl() / authorizeUrlQuerySeparator().
                    std::string loginUrl =
                      ::fulla::drogon::utils::authorizeLoginUrl();
                    if (usedPar || !resolvedParReq.resources.empty())
                    {
                        // N3 (P1) + RFC 8707 (v1.8.0 R2): bind pushed/resource
                        // parameters to a one-shot server-side transaction so
                        // the browser cannot view or tamper with scope/state/
                        // nonce/code_challenge/org_id/resources.
                        par_tx::ParAuthTxStore::instance().mint(
                          plugin,
                          resolvedParReq,
                          [loginUrl, clientId, usedPar, sharedCb](std::string txId) {
                              if (txId.empty())
                              {
                                  fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                                    [sharedCb](const ::drogon::HttpResponsePtr &r) { (*sharedCb)(r); },
                                    "server_error",
                                    "Failed to create PAR authorization transaction"
                                  );
                                  return;
                              }
                              std::string location =
                                loginUrl +
                                ::fulla::drogon::utils::authorizeUrlQuerySeparator(loginUrl) +
                                "par_tx=" + ::drogon::utils::urlEncodeComponent(txId) +
                                "&client_id=" + ::drogon::utils::urlEncodeComponent(clientId);
                              if (!usedPar && ::fulla::drogon::utils::isFirstPartyClient(clientId))
                                  location += "&first_party=1";
                              (*sharedCb)(::drogon::HttpResponse::newRedirectionResponse(location));
                          });
                        return;
                    }
                    std::string location =
                      loginUrl +
                      ::fulla::drogon::utils::authorizeUrlQuerySeparator(loginUrl) +
                      "client_id=" + ::drogon::utils::urlEncodeComponent(clientId) +
                      "&redirect_uri=" + ::drogon::utils::urlEncodeComponent(redirectUri) +
                      "&scope=" + ::drogon::utils::urlEncodeComponent(scope) +
                      "&state=" + ::drogon::utils::urlEncodeComponent(state) +
                      "&response_type=" + ::drogon::utils::urlEncodeComponent(responseType);
                    // Review finding #1: carry the PKCE triple into the login
                    // screen so login.csp's hidden fields can hand it back to
                    // SessionController::login (which already threads it into
                    // generateAuthorizationCode).
                    if (!codeChallenge.empty())
                    {
                        location += "&code_challenge=" + ::drogon::utils::urlEncodeComponent(codeChallenge) +
                                    "&code_challenge_method=" +
                                    ::drogon::utils::urlEncodeComponent(codeChallengeMethod);
                    }
                    if (!nonce.empty())
                        location += "&nonce=" + ::drogon::utils::urlEncodeComponent(nonce);
                    if (promptConsent)
                        location += "&prompt=consent";
                    // v1.4.0 M1: carry the org context hint through the
                    // login round trip; the login POST re-runs the same
                    // OrgContextGate before issuing the code.
                    {
                        const std::string orgRef = req->getParameter("org_id");
                        if (!orgRef.empty())
                            location += "&org_id=" + ::drogon::utils::urlEncodeComponent(orgRef);
                    }
                    // v1.7.2 P2 review: mark first-party clients on the
                    // login redirect so the SPA's authorize resume derives
                    // its consent-re-prompt exemption from this registry-
                    // backed marker instead of re-deriving the first-party
                    // list at build time (a client configured under
                    // oauth2.first_party_client_ids or
                    // admin_console.client_ids would otherwise still get
                    // prompt=consent on resume). A UX hint, not a security
                    // boundary: the authorize endpoint re-validates every
                    // carried parameter when the request is rebuilt.
                    if (::fulla::drogon::utils::isFirstPartyClient(clientId))
                        location += "&first_party=1";
                    auto resp = ::drogon::HttpResponse::newRedirectionResponse(location);
                    callback(resp);
                    return;
                }

                // F-022 (OIDC Core §3.1.2.1): the session exists, but
                // prompt/max_age may still force re-authentication. Read the
                // session's auth_time (set by SessionController::login /
                // MfaController::verifyLogin) to evaluate max_age, and honor
                // prompt=login by dropping the silent path entirely.
                int64_t sessAuthTime = 0;
                std::string sessAmr;
                if (storeAuthTime.has_value())
                {
                    sessAuthTime = *storeAuthTime;
                    if (storeAmr.has_value())
                        sessAmr = *storeAmr;
                }
                else if (req->session())
                {
                    if (req->session()->find("auth_time"))
                        sessAuthTime = req->session()->get<int64_t>("auth_time");
                    if (req->session()->find("amr"))
                        sessAmr = req->session()->get<std::string>("amr");
                }
                // max_age: if the session's auth_time is older than max_age
                // (or absent), force re-authentication.
                bool maxAgeExceeded = false;
                if (maxAgeSeconds >= 0)
                {
                    if (sessAuthTime <= 0)
                    {
                        maxAgeExceeded = true;
                    }
                    else
                    {
                        auto nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                         std::chrono::system_clock::now().time_since_epoch()
                        )
                                         .count();
                        if ((static_cast<int64_t>(nowSecs) - sessAuthTime) > maxAgeSeconds)
                            maxAgeExceeded = true;
                    }
                }
                if (promptLogin || maxAgeExceeded)
                {
                    // Force re-authentication: redirect to the login screen,
                    // preserving the authorize context the same way the
                    // no-session branch does (same target from
                    // authorizeLoginUrl()). prompt=none + login is already
                    // rejected above, so promptNone is false here.
                    std::string loginUrl =
                      ::fulla::drogon::utils::authorizeLoginUrl();
                    if (usedPar || !resolvedParReq.resources.empty())
                    {
                        par_tx::ParAuthTxStore::instance().mint(
                          plugin,
                          resolvedParReq,
                          [loginUrl, clientId, usedPar, sharedCb](std::string txId) {
                              if (txId.empty())
                              {
                                  fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                                    [sharedCb](const ::drogon::HttpResponsePtr &r) { (*sharedCb)(r); },
                                    "server_error",
                                    "Failed to create PAR authorization transaction"
                                  );
                                  return;
                              }
                              std::string location =
                                loginUrl +
                                ::fulla::drogon::utils::authorizeUrlQuerySeparator(loginUrl) +
                                "par_tx=" + ::drogon::utils::urlEncodeComponent(txId) +
                                "&client_id=" + ::drogon::utils::urlEncodeComponent(clientId);
                              if (!usedPar && ::fulla::drogon::utils::isFirstPartyClient(clientId))
                                  location += "&first_party=1";
                              (*sharedCb)(::drogon::HttpResponse::newRedirectionResponse(location));
                          });
                        return;
                    }
                    std::string location =
                      loginUrl +
                      ::fulla::drogon::utils::authorizeUrlQuerySeparator(loginUrl) +
                      "client_id=" + ::drogon::utils::urlEncodeComponent(clientId) +
                      "&redirect_uri=" + ::drogon::utils::urlEncodeComponent(redirectUri) +
                      "&scope=" + ::drogon::utils::urlEncodeComponent(scope) +
                      "&state=" + ::drogon::utils::urlEncodeComponent(state) +
                      "&response_type=" + ::drogon::utils::urlEncodeComponent(responseType);
                    if (!codeChallenge.empty())
                    {
                        location += "&code_challenge=" + ::drogon::utils::urlEncodeComponent(codeChallenge) +
                                    "&code_challenge_method=" +
                                    ::drogon::utils::urlEncodeComponent(codeChallengeMethod);
                    }
                    if (!nonce.empty())
                        location += "&nonce=" + ::drogon::utils::urlEncodeComponent(nonce);
                    if (promptConsent)
                        location += "&prompt=consent";
                    // v1.4.0 M1: carry the org context hint through the
                    // login round trip; the login POST re-runs the same
                    // OrgContextGate before issuing the code.
                    {
                        const std::string orgRef = req->getParameter("org_id");
                        if (!orgRef.empty())
                            location += "&org_id=" + ::drogon::utils::urlEncodeComponent(orgRef);
                    }
                    // v1.7.2 P2 review: mark first-party clients on the
                    // login redirect so the SPA's authorize resume derives
                    // its consent-re-prompt exemption from this registry-
                    // backed marker instead of re-deriving the first-party
                    // list at build time (a client configured under
                    // oauth2.first_party_client_ids or
                    // admin_console.client_ids would otherwise still get
                    // prompt=consent on resume). A UX hint, not a security
                    // boundary: the authorize endpoint re-validates every
                    // carried parameter when the request is rebuilt.
                    if (::fulla::drogon::utils::isFirstPartyClient(clientId))
                        location += "&first_party=1";
                    auto resp = ::drogon::HttpResponse::newRedirectionResponse(location);
                    callback(resp);
                    return;
                }

                // v1.4.0 M1 (design §2.1 item 5 / O1): the org-context
                // gate wraps the scope evaluation. `org_id` is a client-
                // supplied HINT; it is accepted only for a current member
                // of the referenced org on an org-owned client (§2.5 MFA
                // policy applies), and EVERY rejection cause renders the
                // SAME inline error page with NO redirect (anti-
                // enumeration; #229's authorize face). The wrapper below
                // dispatches the gate decision and carries the validated
                // binding (nullopt = no org context) into the unchanged
                // scope/consent/issuance tail; the tail body keeps its
                // original indentation so the wrap stays diff-reviewable.
                auto proceedWithOrgContext =
                  [plugin, consentStore, req, clientId, userId, publicSub, redirectUri, state, scope,
                   codeChallenge, codeChallengeMethod, nonce, promptNone,
                   promptConsent, sessAuthTime, sessAmr, requestedScopes, usedPar, resolvedParReq,
                   clientOfflinePolicy,
                   callback = std::move(callback)](
                    const ::fulla::drogon::authz::OrgContextDecision &decision) mutable {
                  std::optional<int32_t> orgId;
                  switch (decision.kind)
                  {
                    case ::fulla::drogon::authz::OrgContextDecision::Kind::Proceed:
                        orgId = decision.orgId;
                        // NOTE (review nit 3): the session stash is minted
                        // only in the consent-redirect branch below -- the
                        // silent path issues within this request and would
                        // otherwise strand a slot until TTL/eviction.
                        break;
                    case ::fulla::drogon::authz::OrgContextDecision::Kind::MfaRequired:
                    {
                        // §2.5: inline guidance (no redirect) pointing at
                        // the existing MFA flow; retry after an MFA login.
                        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()
                                       ->getMetrics())
                            m->incrementCounter(
                              "oauth2_requests_total",
                              fulla::common::ports::MetricLabels{
                                {"endpoint", "authorize"}, {"status", "403"}}
                            );
                        auto resp = ::drogon::HttpResponse::newHttpResponse();
                        resp->setStatusCode(::drogon::k403Forbidden);
                        resp->setBody(
                          "This organization requires multi-factor "
                          "authentication. Sign in with MFA, then retry the "
                          "authorization request."
                        );
                        callback(resp);
                        return;
                    }
                    case ::fulla::drogon::authz::OrgContextDecision::Kind::None:
                        break;
                    case ::fulla::drogon::authz::OrgContextDecision::Kind::Invalid:
                    case ::fulla::drogon::authz::OrgContextDecision::Kind::StorageError:
                    default:
                    {
                        // Uniform inline rejection (O1): identical shape for
                        // unknown org / non-member / unrelated client /
                        // DB-down, never a redirect back to redirect_uri.
                        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()
                                       ->getMetrics())
                            m->incrementCounter(
                              "oauth2_requests_total",
                              fulla::common::ports::MetricLabels{
                                {"endpoint", "authorize"}, {"status", "400"}}
                            );
                        auto resp = ::drogon::HttpResponse::newHttpResponse();
                        resp->setStatusCode(::drogon::k400BadRequest);
                        resp->setBody("Invalid or unauthorized org_id parameter.");
                        callback(resp);
                        return;
                    }
                  }

                auto authService = plugin->getAuthorizationService();
                if (!authService)
                {
                    auto resp = ::drogon::HttpResponse::newHttpResponse();
                    resp->setStatusCode(::drogon::k500InternalServerError);
                    resp->setBody("Authorization engine not available");
                    callback(resp);
                    return;
                }

                authService->evaluateScopes(
                  clientId,
                  userId,
                  requestedScopes,
                  [plugin,
                   consentStore,
                   req,
                   clientId,
                   userId,
                   publicSub,
                   redirectUri,
                   state,
                   scope,
                   codeChallenge,
                   codeChallengeMethod,
                   nonce,
                   promptNone,
                   promptConsent,
                   sessAuthTime,
                   sessAmr,
                   orgId,
                   usedPar,
                   resolvedParReq,
                   clientOfflinePolicy,
                   callback = std::move(callback)](
                    fulla::oauth2::access::ScopeValidationSummary summary
                  ) mutable {
                      if (summary.hasErrors())
                      {
                          // Tier 1 (scope_not_allowed_for_client) -> invalid_scope;
                          // Tier 2 (admin_role_required) -> access_denied.
                          // F-007: client_id/redirect_uri are verified, so the
                          // error goes back to the client as a 302 redirect.
                          std::string error = "invalid_scope";
                          std::string desc = summary.invalidReasons.empty()
                                               ? "scope validation failed"
                                               : summary.invalidReasons[0];
                          if (!desc.empty() && desc.find("admin_role") != std::string::npos)
                          {
                              error = "access_denied";
                          }
                          callback(buildAuthorizeErrorRedirect(redirectUri, error, desc, state, plugin->getIssuer()));
                          return;
                      }

                      // OIDC Core 1.0 §11 (v1.8.0 R3 / Decision 3-Strict):
                      // For `strict` clients requesting `offline_access`:
                      // - If persisted `offline_access` consent already exists,
                      //   §11 "other conditions in place" is satisfied -> keep
                      //   `offline_access`, offlineGranted = true (prompt=consent
                      //   still forces re-prompt per §3.1.2.1).
                      // - If NO persisted `offline_access` consent exists and
                      //   prompt=consent is present -> route to consent screen.
                      // - If NO persisted `offline_access` consent exists and
                      //   prompt=consent is ABSENT -> IGNORE `offline_access`
                      //   (strip from effective scope, offlineGranted = false)
                      //   and complete authorization normally without issuing RT.
                      const bool strictOffline =
                        (clientOfflinePolicy == fulla::oauth2::protocol::kOfflineAccessPolicyStrict);
                      std::string effectiveScope = scope;
                      std::optional<bool> offlineGranted = std::nullopt;
                      bool effectiveNeedsConsent = summary.needsConsent() || promptConsent;
                      if (strictOffline)
                      {
                          if (fulla::oauth2::protocol::hasOfflineAccessScope(scope))
                          {
                              const bool offlineNeedsConsent =
                                std::find(
                                  summary.consentRequired.begin(),
                                  summary.consentRequired.end(),
                                  fulla::oauth2::protocol::kOfflineAccessScope
                                ) != summary.consentRequired.end();
                              if (offlineNeedsConsent && !promptConsent)
                              {
                                  effectiveScope = fulla::oauth2::protocol::stripScopeToken(
                                    scope, fulla::oauth2::protocol::kOfflineAccessScope
                                  );
                                  resolvedParReq.scope = effectiveScope;
                                  offlineGranted = false;
                                  bool otherNeedsConsent = false;
                                  for (const auto &s : summary.consentRequired)
                                  {
                                      if (s != fulla::oauth2::protocol::kOfflineAccessScope)
                                      {
                                          otherNeedsConsent = true;
                                          break;
                                      }
                                  }
                                  effectiveNeedsConsent = otherNeedsConsent;
                              }
                              else if (!offlineNeedsConsent)
                              {
                                  offlineGranted = true;
                              }
                          }
                          else
                          {
                              offlineGranted = false;
                          }
                      }

                      // F-022 (OIDC Core §3.1.2.1): prompt=consent forces the
                      // consent screen even if prior consent covers every scope;
                      // the OR makes the engine treat consent as required.
                      if (effectiveNeedsConsent)
                      {
                          // F-022: prompt=none forbids any UI. If consent is
                          // required (either by the engine or prompt=consent),
                          // the request cannot be satisfied non-interactively ->
                          // consent_required error redirect.
                          if (promptNone)
                          {
                              callback(buildAuthorizeErrorRedirect(
                                redirectUri,
                                "consent_required",
                                "prompt=none requested but user interaction (consent) is required",
                                state,
                                plugin->getIssuer()
                              ));
                              return;
                          }
                          // At least one requested scope lacks recorded consent
                          // (or prompt=consent forced it) -> route to the
                          // consent screen. The target is
                          // configurable (oauth2.consent_url, default the
                          // relative /consent) and may already carry a query
                          // string -- the backend itself serves no GET
                          // /consent.
                          // v1.7.2: the emission lives in detail::emitConsentRedirect
                          // (ConsentRedirect.h) — extracted verbatim so the
                          // fresh-login re-prompt path (SessionController::login,
                          // MfaController::verifyLogin) emits the exact same
                          // shapes this endpoint's tests pin.
                          ::fulla::drogon::controllers::detail::ConsentRedirectContext consentCtx;
                          consentCtx.clientId = clientId;
                          consentCtx.publicSub = publicSub;
                          consentCtx.scope = effectiveScope;
                          consentCtx.redirectUri = redirectUri;
                          consentCtx.state = state;
                          consentCtx.codeChallenge = codeChallenge;
                          consentCtx.codeChallengeMethod = codeChallengeMethod;
                          consentCtx.nonce = nonce;
                          consentCtx.orgId = orgId;
                          if (usedPar || !resolvedParReq.resources.empty())
                              consentCtx.parReq = resolvedParReq;
                          ::fulla::drogon::controllers::detail::emitConsentRedirect(
                            plugin, consentStore, req, std::move(consentCtx), std::move(callback)
                          );
                          return;
                      }

                      // Review finding #1: mirror SessionController::login's
                      // CHECK 3 -- with auth.require_pkce enabled,
                      // the silent re-authorization path must not issue codes
                      // without a code_challenge either (previously only the
                      // login path enforced this, so a returning user's
                      // /oauth2/authorize replay bypassed the policy).
                      const auto &customConfig = ::drogon::app().getCustomConfig();
                      // F-011 (RFC 9700 §2.1.1): PKCE mandatory by default
                      // for all authorization_code clients.
                      bool requirePkce = true;
                      if (
                        customConfig.isMember("auth") &&
                        customConfig["auth"].isMember("require_pkce")
                      )
                      {
                          requirePkce = customConfig["auth"]["require_pkce"].asBool();
                      }
                      if (requirePkce && codeChallenge.empty())
                      {
                          LOG_WARN << "[SECURITY] client " << clientId
                                   << " re-authorization without PKCE (enforcement enabled)";
                          // F-007: PKCE-required is a post-validation error ->
                          // 302 back to the client, not a direct 400.
                          callback(
                            buildAuthorizeErrorRedirect(
                              redirectUri,
                              "invalid_request",
                              "PKCE (code_challenge) is required",
                              state,
                              plugin->getIssuer()
                            )
                          );
                          return;
                      }

                      // canProceed(): every scope Valid -> issue an auth code.
                      // P0-1 (#255): the subject is the UUID public_sub —
                      // never the numeric internal id.
                      plugin->generateAuthorizationCodeWithPolicy(
                        clientId,
                        publicSub,
                        effectiveScope,
                        redirectUri,
                        codeChallenge,
                        codeChallengeMethod,
                        nonce,
                        [plugin, redirectUri, state, callback = std::move(callback)](
                          bool success, std::string code, std::string error
                        ) mutable {
                            const std::string issuer = plugin ? plugin->getIssuer() : "";
                            if (!success)
                            {
                                LOG_ERROR << "Failed to generate authorization code: " << error;
                                // F-007: server_error also redirects back to
                                // the client per RFC 6749 §4.1.2.1.
                                callback(
                                  buildAuthorizeErrorRedirect(
                                    redirectUri,
                                    "server_error",
                                    "Failed to generate authorization code",
                                    state,
                                    issuer
                                  )
                                );
                                return;
                            }

                            // F-020 (RFC 6749 §4.1.2/§4.1.3) + RFC 9207 section 2:
                            // urlEncode code, state, and iss.
                            auto resp =
                              ::fulla::drogon::controllers::detail::buildAuthorizationCodeResponse(
                                redirectUri, code, state, false, issuer
                              );
                            if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                                m->incrementCounter(
                                  "oauth2_requests_total",
                                  fulla::common::ports::MetricLabels{
                                    {"endpoint", "authorize"}, {"status", "302"}}
                                );
                            callback(resp);
                        },
                        sessAuthTime,
                        sessAmr,
                        orgId,
                        resolvedParReq.resources,
                        offlineGranted
                      );
                  }
                );
                  };  // proceedWithOrgContext

                  // v1.4.0 M1 dispatch: no org_id parameter -> straight
                  // through; otherwise the gate decides (see the wrapper's
                  // decision handling above).
                  {
                      // N3 (P1) fix: in PAR mode, org_id MUST come solely from
                      // the pushed PAR payload, never from the front-channel query string.
                      const std::string orgRef = usedPar ? parOrgId : req->getParameter("org_id");
                      if (orgRef.empty())
                      {
                          proceedWithOrgContext(
                            [] {
                                ::fulla::drogon::authz::OrgContextDecision d;
                                d.kind =
                                  ::fulla::drogon::authz::OrgContextDecision::Kind::None;
                                return d;
                            }()
                          );
                          return;
                      }
                      // session userId is the internal id as a string (the
                      // canonical /api/me pattern, V024).
                      int32_t internalUserId = 0;
                      try
                      {
                          internalUserId = std::stoi(userId);
                      }
                      catch (...)
                      {
                          internalUserId = 0;
                      }
                      if (internalUserId <= 0)
                      {
                          proceedWithOrgContext(
                            [] {
                                ::fulla::drogon::authz::OrgContextDecision d;
                                d.kind =
                                  ::fulla::drogon::authz::OrgContextDecision::Kind::Invalid;
                                return d;
                            }()
                          );
                          return;
                      }
                      ::fulla::drogon::authz::OrgContextGate::validate(
                        orgRef,
                        clientId,
                        internalUserId,
                        sessAmr,
                        [proceedWithOrgContext = std::move(proceedWithOrgContext)](
                          const ::fulla::drogon::authz::OrgContextDecision &d) mutable {
                            proceedWithOrgContext(d);
                        }
                      );
                  }
                });

                auto dispatchLocalSession = [req, runWithSession]() {
                    std::string localUserId;
                    std::string localPublicSub;
                    bool localMfaPending = false;
                    bool localMustChangePwd = false;
                    if (req->session())
                    {
                        localUserId = req->session()->get<std::string>("userId");
                        if (req->session()->find("sub"))
                            localPublicSub = req->session()->get<std::string>("sub");
                        if (req->session()->find("mfa_pending"))
                            localMfaPending = req->session()->get<bool>("mfa_pending");
                        if (req->session()->find("must_change_password"))
                            localMustChangePwd = req->session()->get<bool>("must_change_password");
                    }
                    (*runWithSession)(
                      std::move(localUserId),
                      std::move(localPublicSub),
                      localMfaPending,
                      localMustChangePwd,
                      std::nullopt,
                      std::nullopt
                    );
                };

                detail::resolveSessionAuthority(
                  sessionStore_,
                  req->session(),
                  [dispatchLocalSession]() mutable { dispatchLocalSession(); },
                  [runWithSession](const fulla::identity::SessionRecord &record) {
                      (*runWithSession)(
                        record.userId,
                        record.publicSub,
                        record.mfaPending,
                        record.mustChangePassword,
                        record.authTime,
                        record.amr
                      );
                  },
                  [req, runWithSession] {
                      if (req->session())
                          req->session()->clear();
                      (*runWithSession)(
                        "", "", false, false, std::nullopt, std::nullopt
                      );
                  }
                );
                }
          );
            };  // close continueWithRedirectValidation

          // Fetch client metadata (needed for both PAR offline_access_policy
          // and non-PAR require_par + allowed_resources enforcement).
          plugin->getClient(
            clientId,
            [usedPar,
             sharedAuthCb,
             continueWithRedirectValidation = std::move(continueWithRedirectValidation)](
              std::optional<fulla::oauth2::model::OAuth2Client> client
            ) mutable {
                if (!usedPar && client && client->requirePushedAuthorizationRequests)
                {
                    fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                      [sharedAuthCb](const ::drogon::HttpResponsePtr &r) { (*sharedAuthCb)(r); },
                      "invalid_request",
                      "Client requires Pushed Authorization Requests (RFC 9126)"
                    );
                    return;
                }
                continueWithRedirectValidation(
                  (!usedPar && client) ? client->allowedResources : std::vector<std::string>{},
                  client ? client->offlineAccessPolicy
                         : std::string(fulla::oauth2::protocol::kOfflineAccessPolicyLegacy)
                );
            }
          );
      }
    );
    };  // close continueAuthorize

    if (!requestUri.empty())
    {
        auto sendTopErr = [sharedTopCb](const std::string &err, const std::string &desc) {
            fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
              [sharedTopCb](const ::drogon::HttpResponsePtr &r) { (*sharedTopCb)(r); },
              err,
              desc
            );
        };
        // RFC 9126 section 4: client_id is required with request_uri.
        if (initialClientId.empty())
        {
            sendTopErr("invalid_request", "client_id is required when using request_uri");
            return;
        }
        // RFC 9126 section 4 + N3 (P1) fix: request_uri MUST NOT be combined
        // with `request` or any other authorization request parameters.
        static const char *const kForbiddenWithPar[] = {
          "request",
          "response_type",
          "redirect_uri",
          "scope",
          "state",
          "code_challenge",
          "code_challenge_method",
          "nonce",
          "prompt",
          "max_age",
          "org_id",
          "resource",
        };
        for (const char *forbidden : kForbiddenWithPar)
        {
            auto it = params.find(forbidden);
            if (it != params.end() && !it->second.empty())
            {
                sendTopErr(
                  "invalid_request",
                  std::string("request_uri cannot be combined with '") + forbidden + "'");
                return;
            }
        }
        if (::fulla::drogon::controllers::detail::queryHasResourceParameter(req->query()))
        {
            sendTopErr("invalid_request", "request_uri cannot be combined with 'resource'");
            return;
        }
        auto parService = plugin->getParService();
        if (!parService)
        {
            sendTopErr("server_error", "PAR service not available");
            return;
        }
        const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        parService->consumeRequestAsync(
          requestUri,
          initialClientId,
          nowSecs,
          [sendTopErr,
           continueAuthorize = std::move(continueAuthorize)](
            fulla::oauth2::protocol::ParConsumeResult consumed) mutable {
              if (consumed.status != fulla::oauth2::protocol::ParConsumeStatus::Ok ||
                  !consumed.request)
              {
                  sendTopErr(
                    "invalid_request_uri",
                    "request_uri is invalid, expired, already used, or bound to another client"
                  );
                  return;
              }
              const auto &pushed = *consumed.request;
              std::vector<std::string> parErrors;
              if (auto e = fulla::drogon::validation::RuleSet::validateRedirectUri(pushed.redirectUri))
                  parErrors.push_back(*e);
              if (auto e = fulla::drogon::validation::RuleSet::validateResponseType(pushed.responseType))
                  parErrors.push_back(*e);
              if (!pushed.scope.empty())
              {
                  if (auto e = fulla::drogon::validation::RuleSet::validateScope(pushed.scope))
                      parErrors.push_back(*e);
              }
              if (!parErrors.empty())
              {
                  sendTopErr("invalid_request", parErrors[0]);
                  return;
              }
              continueAuthorize(pushed, true);
          });
        return;
    }

    // Non-PAR path: standard RuleSet validation then continueAuthorize(..., false).
    auto errors = fulla::drogon::validation::RuleSet::oauth2Authorize(req);
    if (fulla::drogon::validation::HttpResponder::respondIfErrors(
          errors, [sharedTopCb](const ::drogon::HttpResponsePtr &r) { (*sharedTopCb)(r); }))
    {
        if (auto m = plugin->getMetrics())
            m->incrementCounter(
              "oauth2_requests_total",
              fulla::common::ports::MetricLabels{{"endpoint", "authorize"}, {"status", "400"}}
            );
        return;
    }

    fulla::oauth2::protocol::ParRequest directReq;
    directReq.clientId = initialClientId;
    directReq.responseType = params["response_type"];
    directReq.redirectUri = params["redirect_uri"];
    directReq.scope = params["scope"];
    directReq.state = params["state"];
    directReq.codeChallenge = params["code_challenge"];
    directReq.codeChallengeMethod = params["code_challenge_method"];
    directReq.nonce = params["nonce"];
    directReq.prompt = params["prompt"];
    directReq.maxAge = params["max_age"];
    directReq.orgId = params["org_id"];
    directReq.fromPar = false;
    continueAuthorize(std::move(directReq), false);
}

void AuthorizationEndpointController::pushedAuthorizationRequest(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sendParError = [](
                          std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> cb,
                          ::drogon::HttpStatusCode status,
                          const std::string &error,
                          const std::string &description,
                          const std::string &wwwAuth = ""
                        ) {
        Json::Value body;
        body["error"] = error;
        if (!description.empty())
            body["error_description"] = description;
        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(body);
        resp->setStatusCode(status);
        resp->addHeader("Cache-Control", "no-store");
        resp->addHeader("Pragma", "no-cache");
        if (!wwwAuth.empty())
            resp->addHeader("WWW-Authenticate", wwwAuth);
        (*cb)(resp);
    };

    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
        std::move(callback)
      );

    if (req->method() != ::drogon::Post)
    {
        sendParError(
          sharedCb,
          ::drogon::k405MethodNotAllowed,
          "invalid_request",
          "Pushed Authorization Request endpoint requires HTTP POST"
        );
        return;
    }

    auto plugin = resolvePlugin();
    if (!plugin || !plugin->getParService())
    {
        sendParError(
          sharedCb,
          ::drogon::k500InternalServerError,
          "server_error",
          "OAuth2 PAR service not available"
        );
        return;
    }

    // RFC 9126 section 2.1: nested request_uri is forbidden on PAR.
    if (!req->getParameter("request_uri").empty())
    {
        sendParError(
          sharedCb,
          ::drogon::k400BadRequest,
          "invalid_request",
          "request_uri parameter is not allowed at the PAR endpoint"
        );
        return;
    }

    // Extract client credentials (HTTP Basic, POST body, or RFC 7523 private_key_jwt).
    std::string clientId;
    std::string clientSecret;
    std::string authScheme;
    const std::string authHeader = req->getHeader("Authorization");
    if (!authHeader.empty() && authHeader.rfind("Basic ", 0) == 0)
    {
        authScheme = "Basic";
        try
        {
            const std::string decoded = ::drogon::utils::base64Decode(authHeader.substr(6));
            const size_t colonPos = decoded.find(':');
            if (colonPos != std::string::npos)
            {
                clientId = ::drogon::utils::urlDecode(decoded.substr(0, colonPos));
                clientSecret = ::drogon::utils::urlDecode(decoded.substr(colonPos + 1));
            }
        }
        catch (...)
        {
            clientId.clear();
            clientSecret.clear();
        }
    }

    const auto params = req->getParameters();
    const bool secretInBody = params.count("client_secret") > 0;
    if (clientId.empty())
        clientId = req->getParameter("client_id");
    if (clientSecret.empty())
        clientSecret = req->getParameter("client_secret");

    const std::string clientAssertion = req->getParameter("client_assertion");
    const std::string clientAssertionType = req->getParameter("client_assertion_type");
    if (clientId.empty() && !clientAssertion.empty())
        clientId = extractCandidateClientIdFromAssertion(clientAssertion);

    // #561: Failure rate limiting on POST /oauth2/par (parity with /oauth2/token).
    const auto &customCfg = ::drogon::app().getCustomConfig();
    const bool trustForwarded =
      customCfg.isMember("auth") &&
      customCfg["auth"].isMember("rate_limit_trust_forwarded_for") &&
      customCfg["auth"]["rate_limit_trust_forwarded_for"].asBool();
    std::string peerIp;
    if (trustForwarded)
    {
        peerIp = req->getHeader("X-Forwarded-For");
        if (!peerIp.empty())
        {
            const auto comma = peerIp.find(',');
            if (comma != std::string::npos)
                peerIp = peerIp.substr(0, comma);
            while (!peerIp.empty() && (peerIp.back() == ' ' || peerIp.back() == '\t'))
                peerIp.pop_back();
            while (!peerIp.empty() && (peerIp.front() == ' ' || peerIp.front() == '\t'))
                peerIp.erase(peerIp.begin());
        }
        if (peerIp.empty())
            peerIp = req->getHeader("X-Real-IP");
    }
    if (peerIp.empty())
        peerIp = req->getPeerAddr().toIp();
    const std::string parRateKey =
      "par|" + peerIp + "|" + (clientId.empty() ? std::string{"-"} : clientId);
    auto limiter = failureRateLimiter_;
    auto recordParFailure = [limiter, parRateKey]() {
        if (limiter)
            limiter->recordFailure(parRateKey, []() {});
        else
            fulla::common::utils::RateLimiter::instance().recordFailure(parRateKey);
    };
    auto recordParSuccess = [limiter, parRateKey]() {
        if (limiter)
            limiter->recordSuccess(parRateKey, []() {});
        else
            fulla::common::utils::RateLimiter::instance().recordSuccess(parRateKey);
    };

    auto runParAfterRateCheck =
      [plugin,
       req,
       clientId,
       clientSecret,
       authScheme,
       secretInBody,
       clientAssertion,
       clientAssertionType,
       sharedCb,
       sendParError,
       recordParFailure,
       recordParSuccess]() mutable {
          auto sendParErrorAndRecord =
            [plugin, req, clientId, sendParError, recordParFailure](
              std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> cb,
              ::drogon::HttpStatusCode status,
              const std::string &error,
              const std::string &description,
              const std::string &wwwAuth = ""
            ) {
                if (status == ::drogon::k401Unauthorized)
                    recordParFailure();
                if (plugin)
                {
                    Json::Value details;
                    details["error"] = error;
                    details["http_status"] = static_cast<int>(status);
                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                      plugin->getAuditSink(),
                      ::fulla::common::observability::audit_events::kParRejected,
                      "failure", req, clientId.empty() ? "anonymous" : clientId, "par",
                      clientId.empty() ? "unknown" : clientId, details);
                }
                sendParError(std::move(cb), status, error, description, wwwAuth);
            };

          if (clientId.empty())
          {
              sendParErrorAndRecord(
                sharedCb,
                ::drogon::k401Unauthorized,
                "invalid_client",
                "Client authentication required",
                authScheme == "Basic" ? "Basic realm=\"oauth2\"" : ""
              );
              return;
          }

          plugin->getClient(
            clientId,
            [plugin,
             req,
             clientId,
             clientSecret,
             authScheme,
             secretInBody,
             clientAssertion,
             clientAssertionType,
             sharedCb,
             sendParError = sendParErrorAndRecord,
             recordParSuccess](std::optional<fulla::oauth2::model::OAuth2Client> client) mutable {
                const std::string wwwAuth = authScheme == "Basic" ? "Basic realm=\"oauth2\"" : "";
                if (!client)
                {
                    sendParError(
                      sharedCb, ::drogon::k401Unauthorized, "invalid_client", "Unknown client_id", wwwAuth
                    );
                    return;
                }

                auto proceedPush =
                  [plugin, req, client = *client, sharedCb, sendParError, recordParSuccess]() mutable {
                    recordParSuccess();
              auto parParams = req->getParameters();
              fulla::oauth2::protocol::ParRequest parReq;
              parReq.clientId = client.clientId;
              parReq.responseType = parParams["response_type"];
              parReq.redirectUri = parParams["redirect_uri"];
              parReq.scope = parParams["scope"];
              parReq.state = parParams["state"];
              parReq.codeChallenge = parParams["code_challenge"];
              parReq.codeChallengeMethod = parParams["code_challenge_method"];
              parReq.nonce = parParams["nonce"];
              parReq.prompt = parParams["prompt"];
              parReq.maxAge = parParams["max_age"];
              parReq.orgId = parParams["org_id"];
              parReq.fromPar = true;

              // RFC 8707 + RFC 9126 §2.1 (Decision 1A): `resource` MUST be in
              // the application/x-www-form-urlencoded request body; any
              // `resource` key in the query string is rejected with 400
              // invalid_request.
              const std::string contentType =
                !req->getHeader("Content-Type").empty()
                  ? req->getHeader("Content-Type")
                  : (req->getContentType() == ::drogon::CT_APPLICATION_X_FORM
                       ? "application/x-www-form-urlencoded"
                       : "");
              auto parsedRes = ::fulla::drogon::controllers::detail::parseFormResourceIndicators(
                req->query(), req->body(), contentType, allowInsecureResourceUriFromConfig()
              );
              if (parsedRes.invalidRequest)
              {
                  sendParError(
                    sharedCb, ::drogon::k400BadRequest, "invalid_request", parsedRes.errorDescription
                  );
                  return;
              }
              if (parsedRes.invalidTarget)
              {
                  sendParError(
                    sharedCb, ::drogon::k400BadRequest, "invalid_target", parsedRes.errorDescription
                  );
                  return;
              }
              parReq.resources = std::move(parsedRes.resources);

              if (auto uriErr =
                    fulla::drogon::validation::RuleSet::validateRedirectUri(parReq.redirectUri))
              {
                  sendParError(sharedCb, ::drogon::k400BadRequest, "invalid_request", *uriErr);
                  return;
              }

              const bool requirePkce =
                client.clientType == fulla::oauth2::model::ClientType::PUBLIC;
              const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                        std::chrono::system_clock::now().time_since_epoch())
                                        .count();
              plugin->getParService()->createRequestAsync(
                parReq,
                client,
                requirePkce,
                nowSecs,
                [plugin, req, clientId = client.clientId, sharedCb, sendParError](
                  fulla::oauth2::protocol::ParCreateResult res
                ) {
                    if (!res.ok)
                    {
                        sendParError(
                          sharedCb,
                          ::drogon::k400BadRequest,
                          res.error.empty() ? "invalid_request" : res.error,
                          res.errorDescription
                        );
                        return;
                    }

                    if (plugin)
                    {
                        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                          plugin->getAuditSink(),
                          ::fulla::common::observability::audit_events::kParSubmitted,
                          "success", req, clientId, "par", clientId);
                    }
                    Json::Value body;
                    body["request_uri"] = res.requestUri;
                    body["expires_in"] = static_cast<Json::Int64>(res.expiresIn);
                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(body);
                    resp->setStatusCode(::drogon::k201Created);
                    resp->addHeader("Cache-Control", "no-store");
                    resp->addHeader("Pragma", "no-cache");
                    (*sharedCb)(resp);
                }
              );
          };

          const std::string &method = client->tokenEndpointAuthMethod;
          if (method == "none")
          {
              if (!clientSecret.empty() || authScheme == "Basic")
              {
                  sendParError(
                    sharedCb,
                    ::drogon::k401Unauthorized,
                    "invalid_client",
                    "PUBLIC client with method=none must not supply client_secret",
                    wwwAuth
                  );
                  return;
              }
              proceedPush();
              return;
          }

          if (method == "private_key_jwt")
          {
              if (authScheme == "Basic" || secretInBody || !clientSecret.empty())
              {
                  sendParError(
                    sharedCb,
                    ::drogon::k401Unauthorized,
                    "invalid_client",
                    "client requires token_endpoint_auth_method=private_key_jwt",
                    wwwAuth
                  );
                  return;
              }
              auto verifier = plugin->getClientAssertionVerifier();
              if (!verifier || clientAssertion.empty() || clientAssertionType.empty())
              {
                  sendParError(
                    sharedCb,
                    ::drogon::k401Unauthorized,
                    "invalid_client",
                    "client_assertion and client_assertion_type required for private_key_jwt"
                  );
                  return;
              }
              std::string issuer = plugin->getIssuer();
              while (issuer.size() > 1 && issuer.back() == '/')
                  issuer.pop_back();
              std::vector<std::string> allowedAudiences;
              if (!issuer.empty())
              {
                  allowedAudiences.push_back(issuer);
                  allowedAudiences.push_back(issuer + "/oauth2/par");
                  allowedAudiences.push_back(issuer + "/oauth2/token");
              }
              const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                        std::chrono::system_clock::now().time_since_epoch())
                                        .count();
              verifier->verifyAsync(
                clientAssertionType,
                clientAssertion,
                client->clientId,
                client->jwksJson,
                allowedAudiences,
                nowSecs,
                [sharedCb, sendParError, proceedPush = std::move(proceedPush)](
                  fulla::oauth2::protocol::ClientAssertionResult verifyRes) mutable {
                    if (verifyRes != fulla::oauth2::protocol::ClientAssertionResult::Ok)
                    {
                        sendParError(
                          sharedCb,
                          ::drogon::k401Unauthorized,
                          "invalid_client",
                          std::string("private_key_jwt verification failed: ") +
                            fulla::oauth2::protocol::clientAssertionResultName(verifyRes)
                        );
                        return;
                    }
                    proceedPush();
                }
              );
              return;
          }

          if (method == "client_secret_basic")
          {
              if (authScheme != "Basic" || secretInBody)
              {
                  sendParError(
                    sharedCb,
                    ::drogon::k401Unauthorized,
                    "invalid_client",
                    "client requires token_endpoint_auth_method=client_secret_basic",
                    "Basic realm=\"oauth2\""
                  );
                  return;
              }
          }
          else if (method == "client_secret_post")
          {
              if (authScheme == "Basic")
              {
                  sendParError(
                    sharedCb,
                    ::drogon::k401Unauthorized,
                    "invalid_client",
                    "client requires token_endpoint_auth_method=client_secret_post"
                  );
                  return;
              }
          }
          else if (!method.empty())
          {
              sendParError(
                sharedCb,
                ::drogon::k401Unauthorized,
                "invalid_client",
                "Unsupported token_endpoint_auth_method"
              );
              return;
          }

          plugin->validateClient(
            clientId,
            clientSecret,
            [sharedCb, wwwAuth, sendParError, proceedPush = std::move(proceedPush)](
              bool valid
            ) mutable {
                if (!valid)
                {
                    sendParError(
                      sharedCb,
                      ::drogon::k401Unauthorized,
                      "invalid_client",
                      "Client authentication failed",
                      wwwAuth
                    );
                    return;
                }
                proceedPush();
            }
          );
            }
          );
      };

    auto makeParThrottledResp = [](int64_t retrySecs) {
        Json::Value body;
        body["error"] = "invalid_request";
        body["error_description"] = "Too many failed attempts; please retry later";
        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(body);
        resp->setStatusCode(::drogon::k429TooManyRequests);
        resp->addHeader("Retry-After", std::to_string(retrySecs));
        resp->addHeader("Cache-Control", "no-store");
        resp->addHeader("Pragma", "no-cache");
        return resp;
    };

    if (limiter)
    {
        limiter->checkThrottled(
          parRateKey,
          [sharedCb, makeParThrottledResp, runParAfterRateCheck = std::move(runParAfterRateCheck)](
            std::chrono::seconds retryAfter
          ) mutable {
              if (retryAfter.count() > 0)
              {
                  (*sharedCb)(makeParThrottledResp(retryAfter.count()));
                  return;
              }
              runParAfterRateCheck();
          }
        );
    }
    else
    {
        auto retry = fulla::common::utils::RateLimiter::instance().checkThrottled(parRateKey);
        if (retry.count() > 0)
        {
            (*sharedCb)(makeParThrottledResp(retry.count()));
            return;
        }
        runParAfterRateCheck();
    }
}

}  // namespace fulla::drogon::controllers
