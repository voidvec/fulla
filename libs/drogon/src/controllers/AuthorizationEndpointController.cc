#include <fulla/drogon/controllers/AuthorizationEndpointController.h>
#include <fulla/common/ports/IConsentChallengeStore.h>
#include <fulla/oauth2/access/ScopeDecision.h>
#include <fulla/drogon/authz/OrgContextGate.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/OrgContextSlots.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/drogon/validation/HttpResponder.h>
#include <fulla/drogon/error/OAuth2ErrorHandler.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/ConsentCsrfSlots.h>
#include <fulla/drogon/utils/PortalUrl.h>
#include <fulla/identity/ISessionStore.h>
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
}

void AuthorizationEndpointController::authorize(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    // Use ValidatorHelper for consistent validation
    auto errors = fulla::drogon::validation::RuleSet::oauth2Authorize(req);

    // Return validation errors if any
    if (fulla::drogon::validation::HttpResponder::respondIfErrors(errors, std::move(callback)))
    {
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_requests_total",
              fulla::common::ports::MetricLabels{{"endpoint", "authorize"}, {"status", "400"}}
            );
        return;
    }

    auto params = req->getParameters();
    std::string responseType = params["response_type"];
    std::string clientId = params["client_id"];
    std::string redirectUri = params["redirect_uri"];
    std::string scope = params["scope"];
    std::string state = params["state"];
    // Review finding #1 (评审问题点 P0): this endpoint used to read only the
    // five parameters above and silently dropped code_challenge/
    // code_challenge_method/nonce, so the silent re-authorization path
    // (logged-in + prior consent) issued codes with an empty challenge --
    // TokenService's PKCE check is conditional on a stored challenge
    // (RFC 7636 §4.4), so the whole PKCE line of defense was bypassed and
    // the id_token lost its nonce claim (OIDC Core §3.1.3.7). Extract and
    // thread all three through every branch below, matching the
    // SessionController login/consent issuance paths.
    std::string codeChallenge = params["code_challenge"];
    std::string codeChallengeMethod = params["code_challenge_method"];
    std::string nonce = params["nonce"];
    // F-022 (OIDC Core §3.1.2.1): prompt and max_age drive whether the
    // authorization server may reuse an existing session or must force
    // re-authentication / consent. prompt is a space-separated list of
    // none|login|consent|select_account; max_age is the max acceptable
    // age of the user's auth_time in seconds.
    std::string promptParam = params["prompt"];
    std::string maxAgeParam = params["max_age"];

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

    auto plugin = resolvePlugin();
    if (!plugin)
    {
        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(::drogon::k500InternalServerError);
        resp->setBody("OAuth2 Plugin not loaded");
        callback(resp);
        return;
    }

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
             callback = std::move(callback)](bool validUri) mutable {
                if (!validUri)
                {
                    auto resp = ::drogon::HttpResponse::newHttpResponse();
                    resp->setStatusCode(::drogon::k400BadRequest);
                    resp->setBody("Invalid redirect_uri");
                    callback(resp);
                    return;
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
                    // v1.4.0 M1: carry the org context hint through the
                    // login round trip; the login POST re-runs the same
                    // OrgContextGate before issuing the code.
                    {
                        const std::string orgRef = req->getParameter("org_id");
                        if (!orgRef.empty())
                            location += "&org_id=" + ::drogon::utils::urlEncodeComponent(orgRef);
                    }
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
                    // v1.4.0 M1: carry the org context hint through the
                    // login round trip; the login POST re-runs the same
                    // OrgContextGate before issuing the code.
                    {
                        const std::string orgRef = req->getParameter("org_id");
                        if (!orgRef.empty())
                            location += "&org_id=" + ::drogon::utils::urlEncodeComponent(orgRef);
                    }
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
                   promptConsent, sessAuthTime, sessAmr, requestedScopes,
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

                      // F-022 (OIDC Core §3.1.2.1): prompt=consent forces the
                      // consent screen even if prior consent covers every scope;
                      // the OR makes the engine treat consent as required.
                      bool needsConsent = summary.needsConsent() || promptConsent;
                      if (needsConsent)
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
                          std::string consentUrl =
                            ::fulla::drogon::utils::authorizeConsentUrl();
                          std::string location =
                            consentUrl +
                            ::fulla::drogon::utils::authorizeUrlQuerySeparator(consentUrl) +
                            "client_id=" + ::drogon::utils::urlEncodeComponent(clientId) +
                            "&user_id=" + ::drogon::utils::urlEncodeComponent(publicSub) +
                            "&scope=" + ::drogon::utils::urlEncodeComponent(scope) +
                            "&redirect_uri=" + ::drogon::utils::urlEncodeComponent(redirectUri) +
                            "&state=" + ::drogon::utils::urlEncodeComponent(state);
                          // Review finding #1: the consent screen (frontend
                          // ConsentPage.vue) echoes these query params back to
                          // POST /oauth2/consent, whose handler already reads
                          // and threads them into generateAuthorizationCode.
                          if (!codeChallenge.empty())
                          {
                              location +=
                                "&code_challenge=" + ::drogon::utils::urlEncodeComponent(codeChallenge) +
                                "&code_challenge_method=" +
                                ::drogon::utils::urlEncodeComponent(codeChallengeMethod);
                          }
                          if (!nonce.empty())
                              location += "&nonce=" + ::drogon::utils::urlEncodeComponent(nonce);
                          // F1 (consent auth): mint a SERVER-side random CSRF
                          // nonce for the consent round-trip. The consent form
                          // must echo it and POST /oauth2/consent verifies it
                          // against this session (one-shot per nonce,
                          // TTL-bounded). It deliberately does NOT reuse the
                          // client-chosen `state` (client-controllable,
                          // empty-matchable).
                          // #144: the nonce is stored in a bounded multi-slot
                          // list (ConsentCsrfSlots) so concurrent authorize
                          // flows on one session no longer overwrite each
                          // other's slot (single-slot regression for
                          // multi-tab users).
                          if (req->session())
                          {
                              std::string consentCsrf =
                                ::fulla::drogon::utils::generateSecureToken();
                              location +=
                                "&consent_csrf=" + ::drogon::utils::urlEncodeComponent(consentCsrf);
                              if (consentStore)
                              {
                                  auto sharedCb = std::make_shared<
                                    std::function<void(const ::drogon::HttpResponsePtr &)>>(
                                    std::move(callback)
                                  );
                                  const std::string sid = req->session()->sessionId();
                                  auto emitRedirect = [sharedCb, location]() {
                                      (*sharedCb)(
                                        ::drogon::HttpResponse::newRedirectionResponse(location)
                                      );
                                  };
                                  auto respondStoreUnavailable = [sharedCb]() {
                                      auto resp = ::drogon::HttpResponse::newHttpResponse();
                                      resp->setStatusCode(::drogon::k500InternalServerError);
                                      resp->setBody("Consent challenge storage unavailable");
                                      (*sharedCb)(resp);
                                  };
                                  consentStore->mintCsrf(
                                    sid,
                                    consentCsrf,
                                    ::fulla::drogon::utils::ConsentCsrfSlots::kTtlSeconds,
                                    ::fulla::drogon::utils::ConsentCsrfSlots::kMaxSlots,
                                    [consentStore,
                                     sid,
                                     state,
                                     orgId,
                                     emitRedirect,
                                     respondStoreUnavailable](
                                      fulla::common::ports::ConsentChallengeStatus status
                                    ) {
                                        if (status !=
                                            fulla::common::ports::ConsentChallengeStatus::Ok)
                                        {
                                            respondStoreUnavailable();
                                            return;
                                        }
                                        if (orgId.has_value() && !state.empty())
                                        {
                                            consentStore->mintOrgContext(
                                              sid,
                                              state,
                                              *orgId,
                                              ::fulla::drogon::utils::OrgContextSlots::kTtlSeconds,
                                              ::fulla::drogon::utils::OrgContextSlots::kMaxSlots,
                                              [emitRedirect, respondStoreUnavailable](
                                                fulla::common::ports::ConsentChallengeStatus
                                                  orgStatus
                                              ) {
                                                  if (orgStatus !=
                                                      fulla::common::ports::ConsentChallengeStatus::
                                                        Ok)
                                                  {
                                                      respondStoreUnavailable();
                                                      return;
                                                  }
                                                  emitRedirect();
                                              }
                                            );
                                            return;
                                        }
                                        emitRedirect();
                                    }
                                  );
                                  return;
                              }
                              ::fulla::drogon::utils::ConsentCsrfSlots::mint(
                                req->session(),
                                consentCsrf,
                                static_cast<int64_t>(
                                  ::trantor::Date::now().secondsSinceEpoch()
                                )
                              );
                          }
                          // v1.4.0 M1 (design §2.1 item 4): the org binding
                          // selected for THIS request crosses the portal
                          // round trip server-side, keyed by `state` -- the
                          // consent URL never carries it. The consent POST
                          // consumes it one-shot and re-runs the gate.
                          // (Minted here, not at gate time, so the silent
                          // path does not strand a slot -- review nit 3.)
                          if (req->session() && orgId.has_value() && !state.empty())
                          {
                              ::fulla::drogon::utils::OrgContextSlots::mint(
                                req->session(),
                                state,
                                *orgId,
                                static_cast<int64_t>(
                                  ::trantor::Date::now().secondsSinceEpoch()
                                )
                              );
                          }
                          // v1.4.0 M1b (#223 second half): owner attribution
                          // no longer rides the redirect URL (a phisher could
                          // forge owner_name=Your Bank on a fake consent
                          // link). The consent screen pulls it from GET
                          // /oauth2/consent/context, which derives the label
                          // server-side from session state
                          // (ClientOwnersRepository::resolveOwnerLabel);
                          // the redirect is emitted immediately.
                          callback(::drogon::HttpResponse::newRedirectionResponse(location));
                          return;
                      }

                      // Review finding #1: mirror SessionController::login's
                      // CHECK 3 -- with auth.require_pkce enabled,
                      // the silent re-authorization path must not issue codes
                      // without a code_challenge either (previously only the
                      // login path enforced this, so a returning user's
                      // /oauth2/authorize replay bypassed the policy).
                      auto customConfig = ::drogon::app().getCustomConfig();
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
                      plugin->generateAuthorizationCode(
                        clientId,
                        publicSub,
                        scope,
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
                            std::string location =
                              redirectUri +
                              ::fulla::drogon::utils::authorizeUrlQuerySeparator(redirectUri) +
                              "code=" + ::drogon::utils::urlEncodeComponent(code);
                            if (!state.empty())
                                location += "&state=" + ::drogon::utils::urlEncodeComponent(state);
                            if (!issuer.empty())
                                location += "&iss=" + ::drogon::utils::urlEncodeComponent(issuer);
                            auto resp = ::drogon::HttpResponse::newRedirectionResponse(location);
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
                        orgId
                      );
                  }
                );
                  };  // proceedWithOrgContext

                  // v1.4.0 M1 dispatch: no org_id parameter -> straight
                  // through; otherwise the gate decides (see the wrapper's
                  // decision handling above).
                  {
                      const std::string orgRef = req->getParameter("org_id");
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

                if (sessionStore_ && req->session() && !req->session()->sessionId().empty())
                {
                    const std::string sid = req->session()->sessionId();
                    sessionStore_->get(
                      sid,
                      [req, runWithSession, dispatchLocalSession](
                        fulla::identity::SessionStoreStatus status,
                        std::optional<fulla::identity::SessionRecord> record
                      ) {
                          if (status == fulla::identity::SessionStoreStatus::Ok && record)
                          {
                              (*runWithSession)(
                                record->userId,
                                record->publicSub,
                                record->mfaPending,
                                record->mustChangePassword,
                                record->authTime,
                                record->amr
                              );
                              return;
                          }
                          if (status == fulla::identity::SessionStoreStatus::NotFound &&
                              req->session() && req->session()->find("tracked_in_store") &&
                              req->session()->get<bool>("tracked_in_store"))
                          {
                              req->session()->clear();
                              (*runWithSession)(
                                "", "", false, false, std::nullopt, std::nullopt
                              );
                              return;
                          }
                          dispatchLocalSession();
                      }
                    );
                }
                else
                {
                    dispatchLocalSession();
                }
              }
          );
      }
    );
}

}  // namespace fulla::drogon::controllers
