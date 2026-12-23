#include "PasswordLoginSessionState.h"
#include "../observability/ControllerLatency.h"
#include "ForcedPasswordChangeSessionState.h"
#include "AuthorizationCodeResponse.h"
#include "ConsentRedirect.h"
#include "ParAuthTxStore.h"
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include "SessionAuthority.h"

#include <mutex>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/ports/IConsentChallengeStore.h>
#include "../utils/TokenCacheInvalidation.h"
#include <fulla/drogon/controllers/SessionController.h>
#include <fulla/drogon/authz/OrgContextGate.h>
#include <fulla/drogon/utils/ConsentCsrfSlots.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/OrgContextSlots.h>
#include <fulla/drogon/utils/PasswordHasher.h>
#include <fulla/drogon/utils/PortalUrl.h>
#include <fulla/drogon/utils/SessionStoreHelper.h>
#include <fulla/storage/postgres/ClientOwnersRepository.h>
#include <fulla/storage/postgres/OrgConsentRepository.h>
#include <fulla/storage/postgres/models/Users.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>

#include <fulla/drogon/AuthService.h>
#include <fulla/drogon/controllers/EmailVerificationController.h>
#include <fulla/drogon/services/EmailVerificationService.h>
#include <fulla/drogon/services/RegistrationInvitationService.h>
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <drogon/HttpViewData.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/oauth2/access/ScopeDecisionEngine.h>
#include <fulla/oauth2/jwk/JwkManager.h>
#include <drogon/utils/Utilities.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <json/json.h>
#include <sstream>
#include <vector>
#include <fulla/drogon/http/OnceResponse.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/drogon/validation/HttpResponder.h>
#include <fulla/drogon/error/ErrorResponder.h>

// Task 24 slice 4 (fulla-sdk-refactor): identity-layer services this
// controller now optionally consumes (see SessionController.h's
// setIdentityAuthService()/setSessionManager() comments for the
// wiring/fallback contract).
#include <fulla/identity/AuthService.h>
#include <fulla/identity/SessionManager.h>

namespace ae = ::fulla::common::observability::audit_events;

// Phase 1.5d (Task 39): `using namespace oauth2;` was removed -- this TU
// has no actual oauth2:: symbol references (all calls are fully qualified
// ::fulla::...). The directive previously compiled only because
// OAuth2Plugin.h transitively pulled in `namespace oauth2` via the legacy
// oauth2/storage/I*Repository.h headers, which the plugin no longer includes.
using namespace fulla::drogon::services;
using namespace ::fulla::drogon::observability::openapi;

namespace fulla::drogon::controllers
{

OAuth2Plugin *SessionController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<OAuth2Plugin>();
}

namespace
{
// Emit an Application error via the unified ErrorResponder entry point so the
// response body is always an Error Envelope (Requirement 7.1 / 7.3 / 7.5). The
// callback is taken by value so callers that have already moved their callback
// into an enclosing lambda can pass a copy.
void respondError(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> cb,
  std::string code,
  std::string detailForLog = ""
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb = std::move(cb)](const ::drogon::HttpResponsePtr &r) { cb(r); },
      std::move(code),
      std::move(detailForLog)
    );
}

// F-007 (RFC 6749 §4.1.2.1): errors raised while processing an
// authorization request are delivered as a 302 back to the client's
// (verified) redirect_uri with error/error_description/state in the query.
// jsonMode mirrors the login/consent json=true contract: same target in a
// {"error", "error_description"?, "location"} envelope so the SPA (XHR
// submit) can navigate itself instead of the XHR opaquely following the
// cross-origin 302.
void sendOAuthErrorRedirect(
  const std::function<void(const ::drogon::HttpResponsePtr &)> &cb,
  const std::string &redirectUri,
  const std::string &error,
  const std::string &description,
  const std::string &state,
  bool jsonMode = false
)
{
    std::string location =
      redirectUri + ::fulla::drogon::utils::authorizeUrlQuerySeparator(redirectUri) +
      "error=" + ::drogon::utils::urlEncodeComponent(error);
    if (!description.empty())
        location += "&error_description=" + ::drogon::utils::urlEncodeComponent(description);
    if (!state.empty())
        location += "&state=" + ::drogon::utils::urlEncodeComponent(state);
    if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>(); p && !p->getIssuer().empty())
        location += "&iss=" + ::drogon::utils::urlEncodeComponent(p->getIssuer());
    if (jsonMode)
    {
        Json::Value ret;
        ret["error"] = error;
        if (!description.empty())
            ret["error_description"] = description;
        ret["location"] = location;
        cb(::drogon::HttpResponse::newHttpJsonResponse(ret));
        return;
    }
    cb(::drogon::HttpResponse::newRedirectionResponse(location));
}
}  // namespace

}  // namespace fulla::drogon::controllers

namespace fulla::drogon::controllers
{

namespace
{

// #78: stable short names for JwkManager::verifyJwt() rejection reasons, used
// as Internal_Detail in the AUTH_INVALID_ID_TOKEN_HINT error's server-side
// log line only (the client envelope stays generic).
const char *jwtVerificationName(fulla::oauth2::JwkManager::JwtVerificationResult result)
{
    using R = fulla::oauth2::JwkManager::JwtVerificationResult;
    switch (result)
    {
        case R::Ok:
            return "ok";
        case R::NotInitialized:
            return "jwk-not-initialized";
        case R::Malformed:
            return "malformed-jwt";
        case R::BadAlg:
            return "unsupported-alg";
        case R::KidMismatch:
            return "kid-mismatch";
        case R::BadSignature:
            return "bad-signature";
        case R::IssuerMismatch:
            return "issuer-mismatch";
        case R::Expired:
            return "expired";
        case R::NotYetValid:
            return "not-yet-valid";
        case R::MissingSubject:
            return "missing-sub";
        case R::AudienceMismatch:
            return "audience-mismatch";
    }
    return "unknown";
}

}  // namespace

using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;

// API documentation initialization
namespace
{
struct OAuth2ControllerDocs
{
    OAuth2ControllerDocs()
    {
        // Health endpoint
        {
            Json::Value successExample;
            successExample["status"] = "ok";
            successExample["version"] = FULLA_VERSION_TEXT;

            ::fulla::drogon::observability::openapi::EndpointInfo healthEndpoint;
            healthEndpoint.path = "/health";
            healthEndpoint.method = "GET";
            healthEndpoint.summary = "Health check";
            healthEndpoint.description = "Returns the health status of the service.";
            healthEndpoint.tags = {"System"};
            healthEndpoint.parameters = {};
            healthEndpoint.responses = {{200, "Service is healthy"}};
            healthEndpoint.responseExamples = {{200, successExample}};
            healthEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(healthEndpoint);
        }

        // Login endpoint
        {
            Json::Value successExample;
            successExample["code"] = "xyz123";
            successExample["location"] = "http://127.0.0.1:5173/callback?code=xyz123&state=abc";

            Json::Value errorExample;
            errorExample["error"] = "invalid_client";

            ::fulla::drogon::observability::openapi::EndpointInfo loginEndpoint;
            loginEndpoint.path = "/oauth2/login";
            loginEndpoint.method = "POST";
            loginEndpoint.summary = "Authenticate user";
            loginEndpoint.description =
              "Authenticates user credentials and generates an authorization code. "
              "Usually called by the frontend login page during the authorization code flow.";
            loginEndpoint.tags = {"OAuth2", "Authentication"};

            ::fulla::drogon::observability::openapi::ParameterInfo usernameParam;
            usernameParam.name = "username";
            usernameParam.description = "User's account username (required)";
            usernameParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            usernameParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            usernameParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo passwordParam;
            passwordParam.name = "password";
            passwordParam.description = "User's password (required)";
            passwordParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            passwordParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            passwordParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo clientIdParam;
            clientIdParam.name = "client_id";
            clientIdParam.description = "Client identifier matches the requesting app (required)";
            clientIdParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            clientIdParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            clientIdParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo redirectUriParam;
            redirectUriParam.name = "redirect_uri";
            redirectUriParam.description = "Redirect URI matching the registered client (required)";
            redirectUriParam.type =
              ::fulla::drogon::observability::openapi::ParameterType::STRING;
            redirectUriParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            redirectUriParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo scopeParam;
            scopeParam.name = "scope";
            scopeParam.description = "Requested scope, space-separated (optional)";
            scopeParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            scopeParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            scopeParam.required = false;

            ::fulla::drogon::observability::openapi::ParameterInfo stateParam;
            stateParam.name = "state";
            stateParam.description = "Opaque value preserved after one standard callback query decode, including "
              "delimiters (recommended)";
            stateParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            stateParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            stateParam.required = false;

            // PKCE (RFC 7636 / F-011): code_challenge is REQUIRED for all
            // authorization_code clients when require_pkce is enabled
            // (default). The matching code_verifier goes on the
            // /oauth2/token exchange. Declared in the generated openapi.json
            // so client generators emit PKCE-aware clients.
            ::fulla::drogon::observability::openapi::ParameterInfo codeChallengeParam;
            codeChallengeParam.name = "code_challenge";
            codeChallengeParam.description =
              "PKCE code challenge (RFC 7636). Required for all clients when "
              "auth.require_pkce is enabled (default true).";
            codeChallengeParam.type =
              ::fulla::drogon::observability::openapi::ParameterType::STRING;
            codeChallengeParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            codeChallengeParam.required = false;

            ::fulla::drogon::observability::openapi::ParameterInfo codeChallengeMethodParam;
            codeChallengeMethodParam.name = "code_challenge_method";
            codeChallengeMethodParam.description = "PKCE method: S256 (recommended) or plain.";
            codeChallengeMethodParam.type =
              ::fulla::drogon::observability::openapi::ParameterType::STRING;
            codeChallengeMethodParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            codeChallengeMethodParam.required = false;

            loginEndpoint.parameters = {usernameParam,
                                        passwordParam,
                                        clientIdParam,
                                        redirectUriParam,
                                        scopeParam,
                                        stateParam,
                                        codeChallengeParam,
                                        codeChallengeMethodParam};
            loginEndpoint.responses =
              {{200, "Authentication successful (JSON with redirect_uri); 200 with mfa_required=true "
                "when the account has MFA enabled, or password_change_required=true while the "
                "account is flagged must_change_password (#145)"},
               {302, "Redirect with authorization code (if requested via browser)"},
               {401, "Authentication failed"}};
            loginEndpoint.responseExamples = {{200, successExample}, {401, errorExample}};
            loginEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(loginEndpoint);
        }

        // Register endpoint
        {
            Json::Value successExample;
            successExample["status"] = "success";
            successExample["message"] = "User registered successfully";

            ::fulla::drogon::observability::openapi::EndpointInfo registerEndpoint;
            registerEndpoint.path = "/api/register";
            registerEndpoint.method = "POST";
            registerEndpoint.summary = "Register new user";
            registerEndpoint.description = "Registers a new user account into the system.";
            registerEndpoint.tags = {"User", "Registration"};

            ::fulla::drogon::observability::openapi::ParameterInfo usernameParam;
            usernameParam.name = "username";
            usernameParam.description = "Desired username (required)";
            usernameParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            usernameParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            usernameParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo passwordParam;
            passwordParam.name = "password";
            passwordParam.description = "Strong password (required)";
            passwordParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            passwordParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            passwordParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo emailParam;
            emailParam.name = "email";
            emailParam.description = "Email address (optional)";
            emailParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            emailParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            emailParam.required = false;

            // P2-5c: invite-only deployments require the code; open ones
            // ignore it (documented so SDK consumers can discover the field).
            ::fulla::drogon::observability::openapi::ParameterInfo inviteCodeParam;
            inviteCodeParam.name = "invite_code";
            inviteCodeParam.description =
              "Invitation code (required only when invite-only registration is "
              "enabled via custom_config.registration.invite_only)";
            inviteCodeParam.type =
              ::fulla::drogon::observability::openapi::ParameterType::STRING;
            inviteCodeParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            inviteCodeParam.required = false;

            registerEndpoint.parameters = {
              usernameParam, passwordParam, emailParam, inviteCodeParam};
            registerEndpoint.responses =
              {{200, "User registered successfully"},
               {400,
                "Invalid registration data. Invite-only deployments "
                "(custom_config.registration.invite_only): a missing code answers "
                "VALIDATION_INVITE_CODE_REQUIRED; an unusable code (unknown / expired / "
                "revoked / exhausted / bound-email mismatch -- one code, anti-enumeration) "
                "answers VALIDATION_INVITE_CODE_INVALID"}};
            registerEndpoint.responseExamples = {{200, successExample}};
            registerEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(registerEndpoint);
        }

        // P2-5c: public registration-mode discovery (the register form shows
        // the invite-code field only when invite_only is on).
        {
            ::fulla::drogon::observability::openapi::EndpointInfo infoEndpoint;
            infoEndpoint.path = "/api/register/info";
            infoEndpoint.method = "GET";
            infoEndpoint.summary = "Registration mode";
            infoEndpoint.description =
              "Public registration-mode discovery (P2-5c): tells the register form "
              "whether this deployment gates sign-up behind invitation codes "
              "(custom_config.registration.invite_only, default false). Anonymous; "
              "reads configuration only.";
            infoEndpoint.tags = {"User", "Registration"};
            infoEndpoint.responses = {{200, "Registration mode ({invite_only: bool})"}};
            infoEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(infoEndpoint);
        }

        // Consent endpoint
        {
            ::fulla::drogon::observability::openapi::EndpointInfo consentEndpoint;
            consentEndpoint.path = "/oauth2/consent";
            consentEndpoint.method = "POST";
            consentEndpoint.summary = "Submit user consent";
            consentEndpoint.description =
              "Submit user consent for requested scopes. Redirects back to client.";
            consentEndpoint.tags = {"OAuth2", "Consent"};

            ::fulla::drogon::observability::openapi::ParameterInfo clientIdParam;
            clientIdParam.name = "client_id";
            clientIdParam.description = "Client identifier (required)";
            clientIdParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            clientIdParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            clientIdParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo userIdParam;
            userIdParam.name = "user_id";
            userIdParam.description = "User identifier (required)";
            userIdParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            userIdParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            userIdParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo scopeParam;
            scopeParam.name = "scope";
            scopeParam.description = "Requested scope to consent (required)";
            scopeParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            scopeParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            scopeParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo redirectUriParam;
            redirectUriParam.name = "redirect_uri";
            redirectUriParam.description = "Redirect URI (required)";
            redirectUriParam.type =
              ::fulla::drogon::observability::openapi::ParameterType::STRING;
            redirectUriParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            redirectUriParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo stateParam;
            stateParam.name = "state";
            stateParam.description = "Opaque state, query-component encoded and preserved after one standard callback "
              "query decode.";
            stateParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            stateParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            stateParam.required = false;

            ::fulla::drogon::observability::openapi::ParameterInfo actionParam;
            actionParam.name = "action";
            actionParam.description = "Action to perform: 'approve' or 'deny' (required)";
            actionParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            actionParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            actionParam.required = true;
            actionParam.enumValues = "approve,deny";

            ::fulla::drogon::observability::openapi::ParameterInfo consentCsrfParam;
            consentCsrfParam.name = "consent_csrf";
            consentCsrfParam.description =
              "Server-minted one-shot CSRF nonce from the authorize->consent redirect (required)";
            consentCsrfParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            consentCsrfParam.location =
              ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            consentCsrfParam.required = true;

            consentEndpoint.parameters =
              {clientIdParam, userIdParam, scopeParam, redirectUriParam, stateParam, actionParam,
               consentCsrfParam};
            consentEndpoint.responses = {
              {302, "Redirect to client with authorization code or error"},
              {400, "Missing/expired/mismatched consent_csrf nonce, or deny redirect_uri not "
                 "registered"},
              {401, "No authenticated session (AUTH_SESSION_REQUIRED), or MFA-pending session "
                 "(AUTH_MFA_REQUIRED, #144)"},
              {403, "user_id does not match the session (AUTHZ_ACCESS_DENIED), or "
                 "must_change_password flagged (AUTH_PASSWORD_CHANGE_REQUIRED, #145)"}
            };
            consentEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(consentEndpoint);
        }

        // Forced password-change endpoint (#145: session-authenticated, only
        // usable while the session carries the must_change_password marker)
        {
            ::fulla::drogon::observability::openapi::EndpointInfo pwdChangeEndpoint;
            pwdChangeEndpoint.path = "/oauth2/password/change";
            pwdChangeEndpoint.method = "POST";
            pwdChangeEndpoint.summary = "Change password (forced first-login flow)";
            pwdChangeEndpoint.description =
              "Changes the password of the session user while the account is "
              "flagged must_change_password (bootstrap admin, admin-created "
              "users). Requires old_password; clears the flag, revokes all "
              "tokens, and keeps the current session.";
            pwdChangeEndpoint.tags = {"OAuth2", "Session"};

            ::fulla::drogon::observability::openapi::ParameterInfo oldPwdParam;
            oldPwdParam.name = "old_password";
            oldPwdParam.description = "Current password (required)";
            oldPwdParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            oldPwdParam.location = ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            oldPwdParam.required = true;

            ::fulla::drogon::observability::openapi::ParameterInfo newPwdParam;
            newPwdParam.name = "new_password";
            newPwdParam.description = "New password (required, min length from auth.min_password_length)";
            newPwdParam.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            newPwdParam.location = ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            newPwdParam.required = true;

            pwdChangeEndpoint.parameters = {oldPwdParam, newPwdParam};
            pwdChangeEndpoint.responses = {
              {200, "Password changed; must_change_password flag cleared"},
              {400, "Missing fields or new password below the configured minimum"},
              {401, "No session / session without the must_change_password marker "
                "(AUTH_SESSION_REQUIRED), or wrong old_password (AUTH_INVALID_CREDENTIALS)"}
            };
            pwdChangeEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(pwdChangeEndpoint);
        }

        // Logout endpoint (Bearer-protected programmatic logout)
        {
            ::fulla::drogon::observability::openapi::EndpointInfo logoutEndpoint;
            logoutEndpoint.path = "/oauth2/logout";
            logoutEndpoint.method = "POST";
            logoutEndpoint.summary = "Logout";
            logoutEndpoint.description =
              "Terminates the server-side session behind the presented Bearer "
              "access token (also fires OIDC back-channel logout notifications "
              "when configured).";
            logoutEndpoint.tags = {"OAuth2", "Session"};
            logoutEndpoint.responses = {{200, "Logged out"}};
            logoutEndpoint.requiresAuth = true;
            OpenApiGenerator::addEndpoint(logoutEndpoint);
        }

        // OIDC RP-Initiated Logout (GET link-based + POST form-based)
        {
            auto endSessionParam = [](const char *name, const char *desc) {
                ::fulla::drogon::observability::openapi::ParameterInfo p;
                p.name = name;
                p.description = desc;
                p.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
                p.location = ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
                p.required = false;
                return p;
            };

            ::fulla::drogon::observability::openapi::EndpointInfo endSessionGet;
            endSessionGet.path = "/oauth2/end_session";
            endSessionGet.method = "GET";
            endSessionGet.summary = "RP-Initiated Logout";
            endSessionGet.description =
              "OIDC RP-Initiated Logout 1.0 §2 (link-based variant). Terminates "
              "the user's server-side session and optionally redirects to a "
              "registered post_logout_redirect_uri.";
            endSessionGet.tags = {"OAuth2", "OIDC"};
            endSessionGet.parameters = {
              endSessionParam("id_token_hint", "Previously issued id_token hinting at the client/session to terminate."),
              endSessionParam(
                "client_id",
                "RP self-identification when id_token_hint is absent (RP-Initiated Logout 1.0 "
                "§2.1); the post_logout_redirect_uri must be registered for this client (#88-3)."
              ),
              endSessionParam("post_logout_redirect_uri", "URI to redirect to after logout; must be registered for the id_token_hint (or "
                "client_id) client."
              ),
              endSessionParam("state", "Opaque value echoed without change after one standard post-logout callback query "
                "decode; encode the input as one query component."
              ),
            };
            endSessionGet.responses = {
              {200, "Logged out (no post_logout_redirect_uri supplied)"},
              {302, "Redirect to the validated post_logout_redirect_uri (with state)"},
              {400, "post_logout_redirect_uri not registered / neither id_token_hint nor client_id "
               "supplied"},
            };
            endSessionGet.requiresAuth = false;
            OpenApiGenerator::addEndpoint(endSessionGet);

            ::fulla::drogon::observability::openapi::EndpointInfo endSessionPost;
            endSessionPost.path = "/oauth2/end_session";
            endSessionPost.method = "POST";
            endSessionPost.summary = "RP-Initiated Logout (POST)";
            endSessionPost.description =
              "OIDC RP-Initiated Logout (POST form-based variant; see GET for semantics).";
            endSessionPost.tags = {"OAuth2", "OIDC"};
            endSessionPost.parameters = endSessionGet.parameters;
            endSessionPost.responses = endSessionGet.responses;
            endSessionPost.requiresAuth = false;
            OpenApiGenerator::addEndpoint(endSessionPost);
        }

        // Health sub-probes (liveness / readiness). Registered here, next to
        // the existing /health entry, because HealthController itself has no
        // doc-registration idiom; the static-ctor self-registers in both the
        // server and the test binary.
        {
            ::fulla::drogon::observability::openapi::EndpointInfo liveEndpoint;
            liveEndpoint.path = "/health/live";
            liveEndpoint.method = "GET";
            liveEndpoint.summary = "Liveness probe";
            liveEndpoint.description = "Process-is-alive check (always 200 when the server runs).";
            liveEndpoint.tags = {"System"};
            liveEndpoint.responses = {{200, "Service is alive"}};
            liveEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(liveEndpoint);

            ::fulla::drogon::observability::openapi::EndpointInfo readyEndpoint;
            readyEndpoint.path = "/health/ready";
            readyEndpoint.method = "GET";
            readyEndpoint.summary = "Readiness probe";
            readyEndpoint.description =
              "Dependency readiness check (database / redis); 503 when a "
              "required dependency is down.";
            readyEndpoint.tags = {"System"};
            readyEndpoint.responses = {{200, "Service is ready"}, {503, "A dependency is down"}};
            readyEndpoint.requiresAuth = false;
            OpenApiGenerator::addEndpoint(readyEndpoint);
        }
    }
};

OAuth2ControllerDocs docs_;
}  // namespace

void SessionController::showLoginPage(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    // Get OAuth2 parameters from URL
    auto params = req->getParameters();
    std::string clientId = params["client_id"];
    std::string redirectUri = params["redirect_uri"];
    std::string scope = params["scope"];
    std::string state = params["state"];
    std::string responseType = params["response_type"];
    std::string codeChallenge = params["code_challenge"];
    std::string codeChallengeMethod = params["code_challenge_method"];
    // P0 #1 (评审问题点 1): OIDC nonce must survive the login round-trip the
    // same way the PKCE pair does, or it is silently dropped on this path.
    std::string nonce = params["nonce"];
    std::string parTx = params["par_tx"];
    // OIDC Core §11 (v1.8.0 R3): preserve prompt (e.g. prompt=consent) across
    // the hosted login form round-trip so non-PAR strict clients can trigger
    // interactive offline_access consent after password login.
    std::string prompt = params["prompt"];

    LOG_INFO << "Showing login page with OAuth2 parameters: client_id=" << clientId
             << ", code_challenge=" << (codeChallenge.empty() ? "not provided" : "provided");

    // Build frontend register URL from config
    std::string frontendRegisterUrl;
    const auto &customConfig = ::drogon::app().getCustomConfig();
    if (customConfig.isMember("frontend"))
    {
        const auto &frontend = customConfig["frontend"];
        std::string baseUrl = frontend.get("url", "http://localhost:5173").asString();
        std::string registerPath = frontend.get("register_path", "/register").asString();
        frontendRegisterUrl = baseUrl + registerPath;
    }
    else
    {
        frontendRegisterUrl = "http://localhost:5173/register";
    }

    // Create template data
    ::drogon::DrTemplateData data;
    data["client_id"] = ::drogon::HttpViewData::htmlTranslate(clientId);
    data["redirect_uri"] = ::drogon::HttpViewData::htmlTranslate(redirectUri);
    data["scope"] = ::drogon::HttpViewData::htmlTranslate(scope);
    data["state"] = ::drogon::HttpViewData::htmlTranslate(state);
    data["response_type"] = ::drogon::HttpViewData::htmlTranslate(responseType);
    data["code_challenge"] = ::drogon::HttpViewData::htmlTranslate(codeChallenge);
    data["code_challenge_method"] = ::drogon::HttpViewData::htmlTranslate(codeChallengeMethod);
    data["nonce"] = ::drogon::HttpViewData::htmlTranslate(nonce);
    data["par_tx"] = ::drogon::HttpViewData::htmlTranslate(parTx);
    data["prompt"] = ::drogon::HttpViewData::htmlTranslate(prompt);
    data["frontend_register_url"] = ::drogon::HttpViewData::htmlTranslate(frontendRegisterUrl);

    // Render login.csp template
    try
    {
        auto resp = ::drogon::HttpResponse::newHttpViewResponse("login", data);
        callback(resp);
    }
    catch (const std::exception &e)
    {
        respondError(
          req,
          std::move(callback),
          "INTERNAL_ERROR",
          std::string("Failed to render login page: ") + e.what()
        );
    }
}

void SessionController::login(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    callback = ::fulla::drogon::observability::detail::observeControllerRequest(
      plugin_, "login", std::move(callback)
    );
    // Use ValidatorHelper for consistent validation
    auto errors = ::fulla::drogon::validation::RuleSet::login(req);

    // Return validation errors if any
    if (
      ::fulla::drogon::validation::HttpResponder::respondIfErrors(errors, std::move(callback))
    )
    {
        if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
            m->incrementCounter(
              "oauth2_login_failures_total",
              fulla::common::ports::MetricLabels{{"reason", "validation_failed"}}
            );
        return;
    }

    // Prefer POST body (JSON or form data) over URL parameters for security
    std::string username, password;
    std::string clientId, redirectUri, scope, state;
    std::string codeChallenge, codeChallengeMethod;
    std::string nonce;
    // v1.4.0 M1: the org context hint carried through the login round trip
    // (authorize adds org_id to the login URL); validated by the
    // OrgContextGate below before the code is issued.
    std::string orgIdParam;
    // N3 (P1) fix: opaque server-side PAR transaction handle.
    std::string parTx;
    // OIDC Core §11 (v1.8.0 R3): prompt forwarded from login form / JSON body.
    std::string promptParam;

    // Try JSON body first
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json)
        {
            username = json->get("username", "").asString();
            password = json->get("password", "").asString();
            clientId = json->get("client_id", "").asString();
            redirectUri = json->get("redirect_uri", "").asString();
            scope = json->get("scope", "").asString();
            state = json->get("state", "").asString();
            codeChallenge = json->get("code_challenge", "").asString();
            codeChallengeMethod = json->get("code_challenge_method", "").asString();
            nonce = json->get("nonce", "").asString();
            // Review nit 7: a non-string org_id must not throw
            // Json::LogicError (social-auth isString precedent).
            if (json->isMember("org_id") && (*json)["org_id"].isString())
                orgIdParam = (*json)["org_id"].asString();
            if (json->isMember("par_tx") && (*json)["par_tx"].isString())
                parTx = (*json)["par_tx"].asString();
            if (json->isMember("prompt") && (*json)["prompt"].isString())
                promptParam = (*json)["prompt"].asString();
        }
    }
    // Fallback to form data (Drogon automatically parses form-urlencoded)
    else
    {
        auto params = req->getParameters();
        username = params["username"];
        password = params["password"];
        clientId = params["client_id"];
        redirectUri = params["redirect_uri"];
        scope = params["scope"];
        state = params["state"];
        codeChallenge = params["code_challenge"];
        codeChallengeMethod = params["code_challenge_method"];
        nonce = params["nonce"];
        orgIdParam = params["org_id"];
        parTx = params["par_tx"];
        promptParam = params["prompt"];
    }

    auto sharedLoginCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    auto runLoginWithParams = [this, req, username, password, parTx, promptParam, sharedLoginCb](
                                std::string clientId,
                                std::string redirectUri,
                                std::string scope,
                                std::string state,
                                std::string codeChallenge,
                                std::string codeChallengeMethod,
                                std::string nonce,
                                std::string orgIdParam,
                                std::optional<fulla::oauth2::protocol::ParRequest> parReq) mutable {
    auto callback = [sharedLoginCb](const ::drogon::HttpResponsePtr &r) { (*sharedLoginCb)(r); };

    // Task 24 slice 4 (fulla-sdk-refactor): validateUser's continuation
    // is identical regardless of which AuthService implementation ran it.
    // Phase 1.5a (Task 39, direction Y) retracted
    // fulla::identity::AuthResult.internalId to int32_t (aligned with the
    // legacy drogon::services::AuthResult and the int4 DB column), so the
    // previously-widened int64_t bridge here is gone: both branches below
    // (new identity::AuthService if injected, else the legacy
    // drogon::services::AuthService fallback) funnel into the exact same
    // int32 logic -- no duplicated CHECK 1/2/3 chain to keep in sync.
    auto onValidated = [this,
                        req,
                        username,
                        clientId,
                        scope,
                        redirectUri,
                        state,
                        nonce,
                        codeChallenge,
                        codeChallengeMethod,
                        orgIdParam,
                        promptParam,
                        parReq,
                        callback = std::move(callback)](
                         bool success,
                         int32_t internalId,
                         std::string publicSub,
                         bool emailVerified,
                         bool mfaEnabled,
                         bool mustChangePassword
                       ) mutable {
        if (success)
        {
            const auto &customCfg = ::drogon::app().getCustomConfig();
            bool requireEmailVerification = false;
            if (
              customCfg.isMember("auth") && customCfg["auth"].isMember("require_email_verification")
            )
            {
                requireEmailVerification = customCfg["auth"]["require_email_verification"].asBool();
            }

            fulla::identity::AuthResult policyInput;
            policyInput.internalId = internalId;
            policyInput.publicSub = publicSub;
            policyInput.emailVerified = emailVerified;
            policyInput.mfaEnabled = mfaEnabled;
            auto decision =
              fulla::identity::evaluateLoginPolicy(policyInput, requireEmailVerification);

            if (
              !mustChangePassword &&
              decision == fulla::identity::LoginDecision::DenyEmailNotVerified
            )
            {
                // A rejected login must not destroy an existing authenticated
                // session: the login endpoint has no CSRF token, so revoking
                // here would let anyone with an unverified account's credentials
                // force-logout a victim via a cross-site POST.
                respondError(
                  req, std::move(callback), "AUTHZ_ACCESS_DENIED", "login: email not verified"
                );
                return;
            }

            // Only a transitional login (forced password change / MFA) commits
            // a restricted session state here, before the code-issuance guards.
            // A normal login must NOT revoke/clear an existing authenticated
            // session at this point: if a later guard (client/redirect/scope/
            // PKCE) rejects the request, the prior session has to survive. The
            // normal path revokes+clears+writes its identity only after the
            // guards pass (see the tracked_in_store block below).
            if (req->session() &&
                (mustChangePassword || decision == fulla::identity::LoginDecision::RequireMfa))
            {
                ::fulla::drogon::utils::revokeRequestSession(sessionStore_, req);
                detail::clearPasswordLoginAuthenticationState(*req->session());
                detail::setPasswordLoginSubject(*req->session(), internalId, publicSub);
                auto nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch()
                )
                                 .count();
                detail::setPasswordLoginClaimsAndRotate(
                  *req->session(), static_cast<int64_t>(nowSecs)
                );
            }

            // Audit: login success
            ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
              ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
              ae::kLoginSuccess,
              "success",
              req,
              publicSub,
              "user",
              publicSub
            );

            // === #145: forced first-login password change ===
            // Changing the password needs only the first factor; after a
            // successful change the user re-logs-in and MFA (if enabled)
            // proceeds from a clean state.
            // While flagged, no authorization codes are issued for this
            // account (authorize redirects to the change-password page,
            // consent answers 403 AUTH_PASSWORD_CHANGE_REQUIRED, and
            // MfaController::verifyLogin refuses to mint a code) -- the
            // change itself happens via POST /oauth2/password/change on this
            // session.
            if (mustChangePassword)
            {
                req->session()->insert("must_change_password", true);
                if (req->getParameter("json") == "true")
                {
                    Json::Value pwdResp;
                    pwdResp["password_change_required"] = true;
                    pwdResp["message"] =
                      "Password change required. Change the password via "
                      "POST /oauth2/password/change before signing in";
                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(pwdResp);
                    resp->setStatusCode(::drogon::k200OK);
                    callback(resp);
                    return;
                }
                // Form branch: route to the ORIGINATING portal's login page
                // (fulla-admin-console -> admin_console.url; PR #157 review MAJOR 4).
                auto resp = ::drogon::HttpResponse::newRedirectionResponse(
                  fulla::drogon::utils::mustChangePasswordRedirectUrl(clientId)
                );
                callback(resp);
                return;
            }

            // === CHECK 1/2: email verification + MFA enforcement ===
            if (decision == fulla::identity::LoginDecision::RequireMfa)
            {
                auto sharedCb =
                  std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
                    std::move(callback)
                  );
                auto db = ::drogon::app().getDbClient();
                // C4 (RFC 7636) + #144: the session-side MFA-pause state is
                // written BEFORE the pending-binding DB update. All of it is
                // session state, not DB state: if the DB write below fails,
                // the session must still be marked mfa_pending — otherwise the
                // already-written userId/sub/amr="pwd" would pass the
                // authorize/consent gates as a fully authenticated session and
                // mint single-factor codes for an MFA-required account (PR #157
                // review MINOR 5). The marker is erased by MfaController::
                // verifyLogin on second-factor completion or by the next
                // password login.
                if (req->session())
                {
                    // erase-first (Session::insert never overwrites): a second
                    // MFA login in one session must not inherit the previous
                    // flow's PKCE challenge (PR #157 review MAJOR 2).
                    req->session()->erase("mfa_code_challenge");
                    req->session()->insert("mfa_code_challenge", codeChallenge);
                    req->session()->erase("mfa_code_challenge_method");
                    req->session()->insert("mfa_code_challenge_method", codeChallengeMethod);
                    req->session()->erase("mfa_resources");
                    if (parReq && !parReq->resources.empty())
                    {
                        req->session()->insert(
                          "mfa_resources",
                          fulla::oauth2::protocol::serializeResourceListJson(parReq->resources)
                        );
                    }
                    req->session()->insert("mfa_pending", true);
                }
                // users.id is a Postgres `integer` (32-bit) column; internalId
                // is int32_t all the way through (Task 39 direction Y), so it
                // binds as int4 with no narrowing step needed.
                // Task B5: replaced raw SQL with Mapper<Users>
                Criteria mfaCrit(Users::Cols::_id, CompareOperator::EQ, internalId);
                Mapper<Users>(db).findOne(
                  mfaCrit,
                  [req, internalId, publicSub, sharedCb, db, clientId, redirectUri, codeChallenge, codeChallengeMethod](const Users &user) {
                      Users mfaUpdated = user;
                      mfaUpdated.setMfaPendingClientId(clientId);
                      mfaUpdated.setMfaPendingRedirectUri(redirectUri);
                      Mapper<Users>(db).update(
                        mfaUpdated,
                        [req, internalId, publicSub, sharedCb](const size_t) {
                            Json::Value mfaResp;
                            mfaResp["mfa_required"] = true;
                            // P2-2: hand out the PUBLIC subject, not the
                            // internal auto-increment id (anti-enumeration,
                            // mirrors the public_sub design). verifyLogin
                            // resolves it back via findByPublicSub.
                            mfaResp["mfa_token"] = publicSub;
                            mfaResp["message"] =
                              "MFA verification required. Submit TOTP code to "
                              "/oauth2/mfa/verify";
                            auto resp = ::drogon::HttpResponse::newHttpJsonResponse(mfaResp);
                            resp->setStatusCode(::drogon::k200OK);
                            (*sharedCb)(resp);
                        },
                        [req, sharedCb](const DrogonDbException &e) {
                            respondError(
                              req,
                              *sharedCb,
                              "DB_QUERY_ERROR",
                              std::string("login: failed to persist MFA pending binding: ") +
                                e.base().what()
                            );
                        }
                      );
                  },
                  [req, sharedCb](const DrogonDbException &e) {
                      respondError(
                        req,
                        *sharedCb,
                        "DB_QUERY_ERROR",
                        std::string("login: failed to persist MFA pending binding: ") +
                          e.base().what()
                      );
                  }
                );
                return;
            }

            auto plugin = resolvePlugin();
            if (!plugin)
            {
                respondError(
                  req, std::move(callback), "INTERNAL_ERROR", "login: OAuth2 Plugin not loaded"
                );
                return;
            }

            // === CHECK 3: hard authorization boundary (P0-4) ===
            // login is a first-party portal endpoint, but it mints the same
            // authorization codes /oauth2/authorize does — it must enforce
            // the same RFC 6749 hard requirements: known client,
            // registered redirect_uri (an unvalidated success 302 here was
            // an open redirect) and scope containment in the client
            // allowlist.
            plugin->checkCodeIssuanceGuards(
              clientId,
              redirectUri,
              scope,
              [this,
               req,
               plugin,
               clientId,
               publicSub,
               scope,
               redirectUri,
               state,
               codeChallenge,
               codeChallengeMethod,
               nonce,
               customCfg,
               internalId,
               orgIdParam,
               promptParam,
               parReq,
               callback = std::move(callback)](
                ::OAuth2Plugin::CodeIssuanceGuardResult guard) mutable {
                  if (!guard.ok)
                  {
                      respondError(
                        req, std::move(callback), guard.errorCode, "login: " + guard.detail
                      );
                      return;
                  }

                  // === CHECK 4: PKCE enforcement ===
                  // F-011 (RFC 9700 2.1.1): PKCE is MANDATORY for all
                  // authorization_code clients; auth.require_pkce
                  // can still opt a deployment out explicitly.
                  bool requirePkce = true;
                  if (
                    customCfg.isMember("auth") &&
                    customCfg["auth"].isMember("require_pkce")
                  )
                  {
                      requirePkce = customCfg["auth"]["require_pkce"].asBool();
                  }
                  if (requirePkce && codeChallenge.empty())
                  {
                      LOG_WARN << "[SECURITY] client " << clientId
                               << " login without PKCE (enforcement enabled)";
                      // The guard above already verified redirect_uri is
                      // registered, so the error goes straight back to the
                      // client per F-007 (RFC 6749 4.1.2.1).
                      sendOAuthErrorRedirect(
                        callback,
                        redirectUri,
                        "invalid_request",
                        "PKCE (code_challenge) is required",
                        state,
                        req->getParameter("json") == "true"
                      );
                      return;
                  }
                  // P2-6(4): reject a malformed code_challenge upfront (RFC
                  // 7636 4.2 charset/length); an over-long value would
                  // otherwise overflow the VARCHAR(128) column and surface
                  // as a dead code at exchange time.
                  if (!codeChallenge.empty())
                  {
                      if (codeChallengeMethod != "S256")
                      {
                          sendOAuthErrorRedirect(
                            callback,
                            redirectUri,
                            "invalid_request",
                            "code_challenge_method must be 'S256'",
                            state,
                            req->getParameter("json") == "true"
                          );
                          return;
                      }
                      if (!::fulla::drogon::utils::isValidCodeChallenge(codeChallenge))
                      {
                          sendOAuthErrorRedirect(
                            callback,
                            redirectUri,
                            "invalid_request",
                            "code_challenge must be 43-128 characters of [A-Za-z0-9-._~]",
                            state,
                            req->getParameter("json") == "true"
                          );
                          return;
                      }
                  }

                  // F-022 (OIDC Core 3.1.3.7): a password-only login carries
                  // amr="pwd" and auth_time=now into the id_token issuance
                  // path. The session claims themselves are committed only
                  // when code issuance succeeds (commitLoginSession below).
                  const int64_t sessAuthTime = static_cast<int64_t>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count());
                  const std::string sessAmr = "pwd";

                  // Commit only after every rejection point has passed,
                  // including scope tiering and the OrgContextGate. Rotate
                  // first, then persist the final session id; success waits
                  // for the store instead of leaving a tracked dead session.
                  auto commitLoginSession =
                    [this, req, internalId, publicSub, sessAuthTime](
                      std::function<void(::fulla::identity::SessionStoreStatus)> &&done) {
                      if (!req->session())
                      {
                          done(::fulla::identity::SessionStoreStatus::Unavailable);
                          return;
                      }
                      ::fulla::drogon::utils::revokeRequestSession(sessionStore_, req);
                      detail::clearPasswordLoginAuthenticationState(*req->session());
                      detail::setPasswordLoginSubject(*req->session(), internalId, publicSub);
                      detail::setPasswordLoginClaimsAndRotate(*req->session(), sessAuthTime);
                      ::fulla::drogon::utils::commitAuthenticatedSession(
                        sessionStore_,
                        sessionTtlSeconds_,
                        req,
                        internalId,
                        publicSub,
                        std::string("pwd"),
                        sessAuthTime,
                        std::move(done)
                      );
                  };

                  // v1.4.0 M1 (design §2.1 item 5): when the authorize
                  // request carried an org_id hint through the login round
                  // trip, the SAME OrgContextGate decides here (fresh
                  // membership + org-owned client + §2.5 MFA policy);
                  // rejections use this endpoint's error style. The shared
                  // callback lets the gate's error path respond while the
                  // issuance lambda owns the happy path.
                  auto sharedCb =
                    std::make_shared<
                      std::function<void(const ::drogon::HttpResponsePtr &)>>(
                      std::move(callback)
                    );
                  auto issueLoginCode =
                    [this, plugin, req, clientId, publicSub, scope, redirectUri,
                     state, codeChallenge, codeChallengeMethod, nonce,
                     sessAuthTime, sessAmr, sharedCb, internalId,
                     commitLoginSession, sessionStore = sessionStore_, promptParam, parReq](
                      const std::optional<int32_t> &orgId) {
                      // P1-8 (#285) chain① on the login path: the code
                      // carries ONLY the scopes the three-tier engine
                      // validates (client allowlist + admin-class
                      // determination + consent pre-state).
                      // /oauth2/authorize has always tiered; the login
                      // 2-step flow minted unfiltered codes — a delegated
                      // console logging in here would receive admin-class
                      // scopes its user holds no permission for.
                      auto authService = plugin->getAuthorizationService();
                      if (!authService)
                      {
                          respondError(
                            req, *sharedCb, "INTERNAL_ERROR",
                            "login: authorization engine not available");
                          return;
                      }
                      auto sendLoginResult = [plugin, req, redirectUri, state, sharedCb, sessionStore](
                                               ::fulla::identity::SessionStoreStatus status,
                                               const std::string &code) {
                          if (status != ::fulla::identity::SessionStoreStatus::Ok)
                          {
                              ::fulla::drogon::utils::revokeRequestSession(sessionStore, req);
                              if (req->session())
                                  detail::clearPasswordLoginAuthenticationState(*req->session());
                              respondError(
                                req, *sharedCb, "INTERNAL_ERROR",
                                "login: failed to persist authenticated session");
                              return;
                          }
                          (*sharedCb)(detail::buildAuthorizationCodeResponse(
                            redirectUri,
                            code,
                            state,
                            req->getParameter("json") == "true",
                            plugin ? plugin->getIssuer() : std::string{}
                          ));
                      };
                      if (scope.empty())
                      {
                          // No scopes requested: nothing to tier (the
                          // historical shape mints an empty-scope code).
                          const std::vector<std::string> approvedResources =
                            parReq ? parReq->resources : std::vector<std::string>{};
                          plugin->generateAuthorizationCodeWithResources(
                            clientId, publicSub, "", redirectUri, codeChallenge,
                            codeChallengeMethod, nonce,
                            [sharedCb, req, commitLoginSession, sendLoginResult](
                              bool success, std::string code, std::string error) {
                                if (!success)
                                {
                                    respondError(
                                      req, *sharedCb, "INTERNAL_ERROR",
                                      "login: failed to generate authorization code: " + error);
                                    return;
                                }
                                commitLoginSession(
                                  [sendLoginResult, code](::fulla::identity::SessionStoreStatus status) {
                                      sendLoginResult(status, code);
                                  }
                                );
                                return;
                            },
                            sessAuthTime, sessAmr, orgId, approvedResources);
                          return;
                      }
                      std::vector<std::string> requestedScopes;
                      {
                          std::string cur;
                          for (char c : scope)
                          {
                              if (c == ' ')
                              {
                                  if (!cur.empty())
                                  {
                                      requestedScopes.push_back(cur);
                                      cur.clear();
                                  }
                              }
                              else
                                  cur.push_back(c);
                          }
                          if (!cur.empty())
                              requestedScopes.push_back(cur);
                      }
                      // Numeric subject (session userId shape): the same
                      // form /oauth2/authorize passes — the subject resolver
                      // maps it to the internal id directly.
                      authService->evaluateScopes(
                        clientId,
                        std::to_string(internalId),
                        requestedScopes,
                        [this, plugin, clientId, publicSub, scope, redirectUri, codeChallenge,
                         codeChallengeMethod, nonce, req, state, sessAuthTime,
                         sessAmr, sharedCb, orgId, commitLoginSession, sendLoginResult,
                         promptParam, parReq](
                          fulla::oauth2::access::ScopeValidationSummary summary) mutable {
                          plugin->getClient(
                            clientId,
                            [this, plugin, clientId, publicSub, scope, redirectUri, codeChallenge,
                             codeChallengeMethod, nonce, req, state, sessAuthTime,
                             sessAmr, sharedCb, orgId, commitLoginSession, sendLoginResult,
                             promptParam, parReq, summary = std::move(summary)](
                              std::optional<fulla::oauth2::model::OAuth2Client> clientOpt
                            ) mutable {
                              const bool strictOffline =
                                (clientOpt &&
                                 clientOpt->offlineAccessPolicy ==
                                   fulla::oauth2::protocol::kOfflineAccessPolicyStrict);
                              const bool jsonMode = (req->getParameter("json") == "true");
                              const std::string promptStr =
                                parReq ? parReq->prompt : promptParam;
                              const bool promptConsent =
                                fulla::oauth2::protocol::hasPromptValue(promptStr, "consent");
                              std::string effectiveScope = scope;
                              std::optional<bool> offlineGranted = std::nullopt;
                              bool forceConsentForOffline = false;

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
                                      if (offlineNeedsConsent && (!promptConsent || jsonMode))
                                      {
                                          // OIDC Core §11 (Decision 3-Strict): close 2-step
                                          // login consent bypass. Without persisted consent
                                          // and interactive prompt=consent, strip offline_access
                                          // and mark offlineGranted=false.
                                          effectiveScope = fulla::oauth2::protocol::stripScopeToken(
                                            scope, fulla::oauth2::protocol::kOfflineAccessScope
                                          );
                                          if (parReq)
                                              parReq->scope = effectiveScope;
                                          offlineGranted = false;
                                      }
                                      else if (offlineNeedsConsent && promptConsent && !jsonMode)
                                      {
                                          forceConsentForOffline = true;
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

                              if (
                                !summary.hasErrors() &&
                                !jsonMode &&
                                (forceConsentForOffline ||
                                 !::fulla::drogon::utils::isFirstPartyClient(clientId))
                              )
                              {
                                  commitLoginSession(
                                    [this, plugin, req, clientId, publicSub, effectiveScope,
                                     redirectUri, state, codeChallenge, codeChallengeMethod, nonce,
                                     orgId, parReq, sharedCb](
                                      ::fulla::identity::SessionStoreStatus status
                                    ) mutable {
                                        if (status != ::fulla::identity::SessionStoreStatus::Ok)
                                        {
                                            ::fulla::drogon::utils::revokeRequestSession(
                                              sessionStore_, req
                                            );
                                            if (req->session())
                                                detail::clearPasswordLoginAuthenticationState(
                                                  *req->session()
                                                );
                                            respondError(
                                              req,
                                              *sharedCb,
                                              "INTERNAL_ERROR",
                                              "login: failed to persist authenticated session"
                                            );
                                            return;
                                        }
                                        ::fulla::drogon::controllers::detail::ConsentRedirectContext
                                          consentCtx;
                                        consentCtx.clientId = clientId;
                                        consentCtx.publicSub = publicSub;
                                        consentCtx.scope = effectiveScope;
                                        consentCtx.redirectUri = redirectUri;
                                        consentCtx.state = state;
                                        consentCtx.codeChallenge = codeChallenge;
                                        consentCtx.codeChallengeMethod = codeChallengeMethod;
                                        consentCtx.nonce = nonce;
                                        consentCtx.orgId = orgId;
                                        consentCtx.parReq = parReq;
                                        ::fulla::drogon::controllers::detail::emitConsentRedirect(
                                          plugin,
                                          consentChallengeStore_,
                                          req,
                                          std::move(consentCtx),
                                          [sharedCb](const ::drogon::HttpResponsePtr &r) {
                                              (*sharedCb)(r);
                                          }
                                        );
                                    });
                                  return;
                              }
                              std::string validScope;
                              for (const auto &valid : summary.valid)
                              {
                                  if (!validScope.empty())
                                      validScope += " ";
                                  validScope += valid;
                              }
                              for (const auto &pending : summary.consentRequired)
                              {
                                  if (
                                    strictOffline &&
                                    offlineGranted.has_value() &&
                                    !*offlineGranted &&
                                    pending == fulla::oauth2::protocol::kOfflineAccessScope
                                  )
                                      continue;
                                  if (!validScope.empty())
                                      validScope += " ";
                                  validScope += pending;
                              }
                              if (validScope.empty() && !strictOffline)
                              {
                                  respondError(
                                    req, *sharedCb, "VALIDATION_INVALID_SCOPE",
                                    "login: none of the requested scopes are authorized "
                                    "for this user");
                                  return;
                              }
                              const std::vector<std::string> approvedResources =
                                parReq ? parReq->resources : std::vector<std::string>{};
                              plugin->generateAuthorizationCodeWithPolicy(
                                clientId,
                                publicSub,
                                validScope,
                                redirectUri,
                                codeChallenge,
                                codeChallengeMethod,
                                nonce,
                                [sharedCb, req, commitLoginSession, sendLoginResult](
                                  bool success, std::string code, std::string error) {
                                    if (!success)
                                    {
                                        respondError(
                                          req,
                                          *sharedCb,
                                          "INTERNAL_ERROR",
                                          "login: failed to generate authorization code: " +
                                            error
                                        );
                                        return;
                                    }
                                    commitLoginSession(
                                      [sendLoginResult, code](::fulla::identity::SessionStoreStatus status) {
                                          sendLoginResult(status, code);
                                      }
                                    );
                                    return;
                                },
                                sessAuthTime,
                                sessAmr,
                                orgId,
                                approvedResources,
                                offlineGranted
                              );
                            });
                        });
                  };
                  if (orgIdParam.empty())
                  {
                      issueLoginCode(std::nullopt);
                      return;
                  }
                  ::fulla::drogon::authz::OrgContextGate::validate(
                    orgIdParam,
                    clientId,
                    internalId,
                    sessAmr,
                    [req, sharedCb,
                     issueLoginCode = std::move(issueLoginCode)](
                      const ::fulla::drogon::authz::OrgContextDecision &d) mutable {
                        using Kind =
                          ::fulla::drogon::authz::OrgContextDecision::Kind;
                        if (d.kind == Kind::Proceed)
                        {
                            issueLoginCode(d.orgId);
                            return;
                        }
                        if (d.kind == Kind::MfaRequired)
                        {
                            respondError(
                              req,
                              *sharedCb,
                              "AUTH_MFA_REQUIRED",
                              "login: organization requires multi-factor authentication"
                            );
                            return;
                        }
                        // Uniform rejection (unknown org / non-member /
                        // unrelated client / storage failure alike).
                        respondError(
                          req,
                          *sharedCb,
                          "VALIDATION_INVALID_INPUT",
                          "login: invalid or unauthorized org_id parameter"
                        );
                    }
                  );
              });
        }
        else
        {
            // Fail (Bad Password or User Not Found)
            if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                m->incrementCounter(
                  "oauth2_login_failures_total",
                  fulla::common::ports::MetricLabels{{"reason", "bad_credentials"}}
                );

            // Audit: login failure
            ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
              ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
              ae::kLoginFailure,
              "failure",
              req,
              username,
              "user",
              username
            );

            respondError(
              req, std::move(callback), "AUTH_INVALID_CREDENTIALS", "login: invalid credentials"
            );
        }
    };

    // Task 24 slice 4: prefer the injected fulla::identity::AuthService
    // (constructed once at startup by
    // bootstrap::wireIdentityServices()/OAuth2Server/bootstrap/
    // IdentityAssembly.cc, backed by PostgresIdentityRepository +
    // OpenSslCryptoProvider + SystemClock -- see that file for the
    // construction site) when wired; otherwise fall back to the
    // pre-Task-24 fulla::drogon::services::AuthService (static,
    // Mapper<Users>-backed) so this controller keeps working unchanged in
    // any binary that has not called setIdentityAuthService() yet (e.g.
    // tests/e2e-backend's direct-construction tests, until they are
    // updated). Both AuthResult shapes carry an int32 internalId (Task 39
    // direction Y), matching onValidated's signature above.
    if (!identityAuthService_)
    {
        auto plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
        if (plugin && plugin->getStorageType() == "memory")
        {
            onValidated(false, 0, "", false, false, false);
            return;
        }
    }

    // R2 P2 fix: delay single-use par_tx consumption until after credentials
    // validate so a wrong password never burns the user's authorization tx.
    auto completeAfterCredentialCheck =
      [this, req, parTx, sharedLoginCb, onValidated = std::move(onValidated)](
        bool valid,
        int32_t internalId,
        std::string publicSub,
        bool emailVerified,
        bool mfaEnabled,
        bool mustChangePassword
      ) mutable {
          if (!valid || parTx.empty())
          {
              onValidated(
                valid, internalId, std::move(publicSub), emailVerified, mfaEnabled, mustChangePassword
              );
              return;
          }
          par_tx::ParAuthTxStore::instance().consume(
            resolvePlugin(),
            parTx,
            [req,
             sharedLoginCb,
             internalId,
             publicSub = std::move(publicSub),
             emailVerified,
             mfaEnabled,
             mustChangePassword,
             onValidated = std::move(onValidated)](
              std::optional<fulla::oauth2::protocol::ParRequest> consumed) mutable {
                if (!consumed)
                {
                    respondError(
                      req,
                      *sharedLoginCb,
                      "VALIDATION_INVALID_INPUT",
                      "login: invalid or expired PAR authorization transaction"
                    );
                    return;
                }
                onValidated(
                  true,
                  internalId,
                  std::move(publicSub),
                  emailVerified,
                  mfaEnabled,
                  mustChangePassword
                );
            }
          );
      };

    if (identityAuthService_)
    {
        identityAuthService_->validateUser(
          username,
          password,
          [completeAfterCredentialCheck = std::move(completeAfterCredentialCheck)](
            std::optional<fulla::identity::AuthResult> result
          ) mutable {
              if (!result)
              {
                  completeAfterCredentialCheck(false, 0, "", false, false, false);
                  return;
              }
              completeAfterCredentialCheck(
                true,
                result->internalId,
                result->publicSub,
                result->emailVerified,
                result->mfaEnabled,
                result->mustChangePassword
              );
          }
        );
    }
    else
    {
        AuthService::validateUser(
          username,
          password,
          [completeAfterCredentialCheck = std::move(completeAfterCredentialCheck)](
            std::optional<services::AuthResult> result
          ) mutable {
              if (!result)
              {
                  completeAfterCredentialCheck(false, 0, "", false, false, false);
                  return;
              }
              completeAfterCredentialCheck(
                true,
                result->internalId,
                result->publicSub,
                result->emailVerified,
                result->mfaEnabled,
                result->mustChangePassword
              );
          }
        );
    }
    };  // close runLoginWithParams

    if (!parTx.empty())
    {
        // N3 (P1) fix + R2b + P2: peek server-side authorization transaction first
        // to overwrite OAuth2 parameters with authoritative stored values; actual
        // atomic consume runs only after password validation succeeds.
        par_tx::ParAuthTxStore::instance().peek(
          resolvePlugin(),
          parTx,
          [this, req, sharedLoginCb, runLoginWithParams = std::move(runLoginWithParams)](
            std::optional<fulla::oauth2::protocol::ParRequest> pushed) mutable {
              if (!pushed)
              {
                  respondError(
                    req,
                    *sharedLoginCb,
                    "VALIDATION_INVALID_INPUT",
                    "login: invalid or expired PAR authorization transaction"
                  );
                  return;
              }
              auto dispatchPushed =
                [pushed = *pushed, runLoginWithParams = std::move(runLoginWithParams)]() mutable {
                    runLoginWithParams(
                      pushed.clientId,
                      pushed.redirectUri,
                      pushed.scope,
                      pushed.state,
                      pushed.codeChallenge,
                      pushed.codeChallengeMethod,
                      pushed.nonce,
                      pushed.orgId,
                      pushed
                    );
                };
              // R2b: non-PAR resource flows reuse par_tx with fromPar=false;
              // enforce RFC 9126 require_pushed_authorization_requests against fromPar.
              if (!pushed->fromPar)
              {
                  if (auto *plugin = resolvePlugin())
                  {
                      plugin->getClient(
                        pushed->clientId,
                        [req, sharedLoginCb, dispatchPushed = std::move(dispatchPushed)](
                          std::optional<fulla::oauth2::model::OAuth2Client> client
                        ) mutable {
                            if (client && client->requirePushedAuthorizationRequests)
                            {
                                respondError(
                                  req,
                                  *sharedLoginCb,
                                  "VALIDATION_INVALID_INPUT",
                                  "Client requires Pushed Authorization Requests (RFC 9126)"
                                );
                                return;
                            }
                            dispatchPushed();
                        }
                      );
                      return;
                  }
              }
              dispatchPushed();
          });
        return;
    }

    if (!clientId.empty())
    {
        // N3 (P1) fix: enforce require_pushed_authorization_requests on direct
        // POST /oauth2/login submissions that did not originate from a PAR tx.
        if (auto *plugin = resolvePlugin())
        {
            plugin->getClient(
              clientId,
              [req,
               sharedLoginCb,
               clientId,
               redirectUri,
               scope,
               state,
               codeChallenge,
               codeChallengeMethod,
               nonce,
               orgIdParam,
               runLoginWithParams = std::move(runLoginWithParams)](
                std::optional<fulla::oauth2::model::OAuth2Client> client) mutable {
                  if (client && client->requirePushedAuthorizationRequests)
                  {
                      respondError(
                        req,
                        *sharedLoginCb,
                        "VALIDATION_INVALID_INPUT",
                        "Client requires Pushed Authorization Requests (RFC 9126)"
                      );
                      return;
                  }
                  runLoginWithParams(
                    std::move(clientId),
                    std::move(redirectUri),
                    std::move(scope),
                    std::move(state),
                    std::move(codeChallenge),
                    std::move(codeChallengeMethod),
                    std::move(nonce),
                    std::move(orgIdParam),
                    std::nullopt
                  );
              });
            return;
        }
    }

    runLoginWithParams(
      std::move(clientId),
      std::move(redirectUri),
      std::move(scope),
      std::move(state),
      std::move(codeChallenge),
      std::move(codeChallengeMethod),
      std::move(nonce),
      std::move(orgIdParam),
      std::nullopt
    );
}

void SessionController::consent(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    // #323: org-bound consent writes queue behind the orgconsent advisory
    // lock (and code minting behind them); route the endpoint through the
    // shared once-sink deadline like the control-plane endpoints so a
    // wedged transaction cannot hang the browser.
    auto cb = ::fulla::drogon::http::makeOnceResponse(
      req,
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
        std::move(callback)
      )
    )
      .callback;
    // P0-2: Handle user consent approval
    auto params = req->getParameters();
    std::string clientId = params["client_id"];
    std::string userId = params["user_id"];
    std::string scope = params["scope"];
    std::string redirectUri = params["redirect_uri"];
    std::string state = params["state"];
    std::string action = params["action"];  // "approve" or "deny"
    std::string codeChallenge = params["code_challenge"];
    std::string codeChallengeMethod = params["code_challenge_method"];
    std::string nonce = params["nonce"];
    std::string consentCsrf = params["consent_csrf"];
    std::string parTx = params["par_tx"];
    // The SPA consent page submits via XHR with
    // json=true (see ConsentPage.vue). A native form POST + 302 to the RP is
    // blocked by Chrome's form-action enforcement, which -- contrary to the
    // CSP spec (w3c/webappsec-csp#8) -- also checks redirects that follow a
    // form submission, so even a same-origin POST whose 302 lands on a
    // cross-origin RP callback is killed under `form-action 'self'`. json=true
    // returns the redirect target in a {"code"|"error", "location"} envelope
    // (same contract as /oauth2/login) and the SPA navigates itself; a JS
    // navigation is not a form submission and is exempt from form-action.
    const bool jsonMode = req->getParameter("json") == "true";

    // F1 (consent auth gates, fail-closed before ANY plugin call):
    // Gate 1 — the request must belong to an authenticated session. A
    // session without `sub` was never logged in; consent cannot be granted
    // anonymously (OIDC Core §3.1.2.1: the authorization endpoint MUST NOT
    // fulfill a request without authenticating the end-user).
    std::string sessSub;
    std::string sessUserId;
    if (req->session())
    {
        if (req->session()->find("sub"))
            sessSub = req->session()->get<std::string>("sub");
        if (req->session()->find("userId"))
            sessUserId = req->session()->get<std::string>("userId");
    }
    if (sessSub.empty() || sessUserId.empty())
    {
        respondError(
          req, *cb, "AUTH_SESSION_REQUIRED",
          "consent: an authenticated session is required"
        );
        return;
    }

    // Gate 2 — the consented user must be the session user. P0-1 (#255):
    // the authorize flow now hands `user_id` = session["sub"] (the OIDC
    // subject, UUID public_sub — previously the numeric internal id); a
    // mismatch means someone is submitting consent for another user.
    if (userId != sessSub)
    {
        respondError(
          req, *cb, "AUTHZ_ACCESS_DENIED",
          "consent: user_id does not match the authenticated session"
        );
        return;
    }

    // Gate 2a (#144) — a session paused at the MFA challenge passed Gate 1
    // (login writes userId/sub before the MFA decision), but amr is still
    // "pwd": consent granted on it would mint a code for an MFA-required
    // account without the second factor ever completing. Refuse until
    // MfaController::verifyLogin clears the marker.
    if (req->session()->find("mfa_pending") && req->session()->get<bool>("mfa_pending"))
    {
        respondError(
          req, *cb, "AUTH_MFA_REQUIRED",
          "consent: complete MFA verification before granting consent"
        );
        return;
    }

    // Gate 2b (#145) — accounts flagged must_change_password must change the
    // password (POST /oauth2/password/change) before any authorization code
    // is issued; consent submissions are refused meanwhile.
    if (
      req->session()->find("must_change_password") &&
      req->session()->get<bool>("must_change_password")
    )
    {
        respondError(
          req, *cb, "AUTH_PASSWORD_CHANGE_REQUIRED",
          "consent: change the account password before granting consent"
        );
        return;
    }

    // Gate 3 — CSRF nonce (server-minted at the authorize->consent redirect;
    // deliberately NOT the client-chosen `state`, which is attacker-known).
    // One-shot per nonce: consumed here so replays fail; TTL 10 minutes.
    // #144: the nonce lives in a bounded multi-slot list
    auto consentStore = consentChallengeStore_;
    auto runConsentWithParams =
      [this,
       req,
       cb,
       consentStore,
       userId,
       action,
       jsonMode](
        std::string clientId,
        std::string scope,
        std::string redirectUri,
        std::string state,
        std::string codeChallenge,
        std::string codeChallengeMethod,
        std::string nonce,
        std::vector<std::string> approvedResources) mutable {

    // F-022 (OIDC Core §3.1.3.7): read auth_time/amr from the session so the
    // consent-issued code carries them to the id_token. Consent always
    // follows a login that populated these on the session; if absent (e.g.
    // a direct POST without a session), pass 0/"" and the id_token omits
    // auth_time/amr (acceptable per OIDC -- they are conditionally required).
    int64_t sessAuthTime = 0;
    std::string sessAmr;
    if (req->session())
    {
        if (req->session()->find("auth_time"))
            sessAuthTime = req->session()->get<int64_t>("auth_time");
        if (req->session()->find("amr"))
            sessAmr = req->session()->get<std::string>("amr");
    }

    if (action == "deny")
    {
        // Gate 4 — the deny redirect must go to a redirect_uri registered
        // for the client (RFC 6749 §3.1.2.2); an unvalidated 302 here is an
        // open redirect. (The approve branch derives its redirect target
        // from the authorize request itself and is gated by Gate 2; adding
        // the same validation there is tracked as follow-up.) validateRedirectUri
        // alone is used on purpose: it looks the client up itself, and
        // validateClient(clientId, "") would false-reject CONFIDENTIAL
        // clients (empty secret is rejected by the repository).
        auto plugin = resolvePlugin();
        if (!plugin)
        {
            respondError(
              req, *cb, "INTERNAL_ERROR",
              "consent: OAuth2 Plugin not loaded"
            );
            return;
        }
        auto sharedCb = cb;
        plugin->validateRedirectUri(
          clientId,
          redirectUri,
          [req, clientId, redirectUri, state, sharedCb, jsonMode](bool validUri) mutable {
              if (!validUri)
              {
                  respondError(
                    req, *sharedCb, "VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED",
                    "consent: deny redirect_uri is not registered for the client"
                  );
                  return;
              }
              std::string location =
                redirectUri +
                ::fulla::drogon::utils::authorizeUrlQuerySeparator(redirectUri) +
                "error=access_denied&error_description=User+denied+consent";
              if (!state.empty())
                  location += "&state=" + ::drogon::utils::urlEncodeComponent(state);
              if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
                  p && !p->getIssuer().empty())
                  location += "&iss=" + ::drogon::utils::urlEncodeComponent(p->getIssuer());
              if (jsonMode)
              {
                  Json::Value ret;
                  ret["error"] = "access_denied";
                  ret["location"] = location;
                  (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(ret));
                  return;
              }
              (*sharedCb)(::drogon::HttpResponse::newRedirectionResponse(location));
          }
        );
        return;
    }

    auto plugin = resolvePlugin();
    if (!plugin)
    {
        respondError(
          req, *cb, "INTERNAL_ERROR", "consent: OAuth2 Plugin not loaded"
        );
        return;
    }

    // M4 (review): PKCE enforcement — the login path has CHECK 4, but a
    // direct consent POST without a code_challenge minted a challenge-free
    // code, skipping RFC 9700's mandate. With self-registered PUBLIC apps
    // (v1.4.0 open platform) that became an exploitable hole; mirror login.
    {
        const auto &customCfg = ::drogon::app().getCustomConfig();
        bool requirePkce = true;
        if (
          customCfg.isMember("auth") &&
          customCfg["auth"].isMember("require_pkce")
        )
        {
            requirePkce = customCfg["auth"]["require_pkce"].asBool();
        }
        if (requirePkce && codeChallenge.empty())
        {
            respondError(
              req, *cb, "VALIDATION_INVALID_INPUT",
              "consent: PKCE (code_challenge) is required"
            );
            return;
        }
    }

    // #542 (B12): server-side fail-closed enforcement for admin-privileged scopes.
    // Approving any scope flagged requires_admin_role requires explicit
    // admin_scope_confirmed=true so direct POST /oauth2/consent cannot bypass
    // the consent UI's high-privilege warning.
    if (action == "approve" && ::OAuth2Plugin::scopeRequiresAdminRole(scope))
    {
        if (req->getParameter("admin_scope_confirmed") != "true")
        {
            respondError(
              req,
              *cb,
              "VALIDATION_INVALID_INPUT",
              "consent: explicit confirmation (admin_scope_confirmed=true) is required for "
              "admin-privileged scopes"
            );
            return;
        }
    }

    // P0-4: consent approve mints an authorization code and previously
    // skipped the redirect_uri registration check the deny branch already
    // had (comment acknowledged it as follow-up), plus the client scope
    // allowlist. Enforce the same hard boundary login now does.
    plugin->checkCodeIssuanceGuards(
      clientId,
      redirectUri,
      scope,
      [req,
       plugin,
       consentStore,
       clientId,
       userId,
       scope,
       redirectUri,
       state,
       codeChallenge,
       codeChallengeMethod,
       nonce,
       approvedResources,
       sessAuthTime,
       sessAmr,
       jsonMode,
       cb](
        ::OAuth2Plugin::CodeIssuanceGuardResult guard) mutable {
          if (!guard.ok)
          {
              respondError(
                req, *cb, guard.errorCode, "consent: " + guard.detail
              );
              return;
          }
          // P1-1 / RFC 9700 2.1.1: S256-only when code_challenge is present.
          if (!codeChallenge.empty())
          {
              if (codeChallengeMethod != "S256")
              {
                  respondError(
                    req,
                    *cb,
                    "VALIDATION_FORMAT_ERROR",
                    "consent: code_challenge_method must be 'S256'"
                  );
                  return;
              }
              // P2-6(4): malformed code_challenge upfront (matches login).
              if (!::fulla::drogon::utils::isValidCodeChallenge(codeChallenge))
              {
                  respondError(
                    req,
                    *cb,
                    "VALIDATION_FORMAT_ERROR",
                    "consent: code_challenge must be 43-128 characters of [A-Za-z0-9-._~]"
                  );
                  return;
              }
          }

          plugin->getInternalUserId(
            userId,
            [plugin,
             consentStore,
             clientId,
             userId,
             scope,
             redirectUri,
             state,
             codeChallenge,
             codeChallengeMethod,
             nonce,
             approvedResources,
             req,
             sessAuthTime,
             sessAmr,
             jsonMode,
             cb](std::optional<int32_t> internalUserId) mutable {
          if (!internalUserId)
          {
              respondError(
                req, *cb, "INTERNAL_ERROR", "consent: failed to get user mapping"
              );
              return;
          }

          auto proceedWithOrgStashed =
            [plugin,
             clientId,
             userId,
             scope,
             redirectUri,
             state,
             codeChallenge,
             codeChallengeMethod,
             nonce,
             approvedResources,
             req,
             sessAuthTime,
             sessAmr,
             jsonMode,
             cb,
             internalUserId](std::optional<int32_t> orgStashed) mutable {
          auto sharedCb = cb;
          // The code-minting tail shared by every save path (personal,
          // org, empty-scope). F-020: code + state are urlEncoded on the
          // redirect (the empty-scope leg previously skipped the
          // encoding -- unified here, strictly toward the documented
          // correct form).
          auto mintCode =
            [plugin, clientId, userId, scope, redirectUri, state, codeChallenge,
             codeChallengeMethod, nonce, approvedResources, req, sharedCb, sessAuthTime, sessAmr,
             jsonMode](
              std::optional<int32_t> orgId) {
              const std::optional<bool> offlineGranted =
                fulla::oauth2::protocol::hasOfflineAccessScope(scope);
              plugin->generateAuthorizationCodeWithPolicy(
                clientId,
                userId,
                scope,
                redirectUri,
                codeChallenge,
                codeChallengeMethod,
                nonce,
                [clientId, redirectUri, state, req, sharedCb, jsonMode](
                  bool success, std::string code, std::string error
                ) mutable {
                    if (!success)
                    {
                        LOG_ERROR << "consent: failed to generate authorization code: "
                                  << error;
                        // F-007: server_error redirects back to the client
                        // per RFC 6749 §4.1.2.1.
                        sendOAuthErrorRedirect(
                          *sharedCb,
                          redirectUri,
                          "server_error",
                          "Failed to generate authorization code",
                          state,
                          jsonMode
                        );
                        return;
                    }

                    // F-020 (RFC 6749 §4.1.2/§4.1.3): urlEncode code + state.
                    auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
                    const std::string iss = p ? p->getIssuer() : std::string{};
                    if (jsonMode)
                    {
                        // Same envelope as the /oauth2/login json=true path;
                        // the SPA performs the top-level navigation itself.
                        auto jsonResp = detail::buildAuthorizationCodeResponse(
                          redirectUri, code, state, true, iss
                        );
                        if (auto m =
                              ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                            m->incrementCounter(
                              "oauth2_requests_total",
                              fulla::common::ports::MetricLabels{
                                {"endpoint", "authorize"}, {"status", "200"}}
                            );
                        (*sharedCb)(jsonResp);
                        return;
                    }
                    auto resp = detail::buildAuthorizationCodeResponse(
                      redirectUri, code, state, false, iss
                    );
                    if (auto m = ::drogon::app().getPlugin<::OAuth2Plugin>()->getMetrics())
                        m->incrementCounter(
                          "oauth2_requests_total",
                          fulla::common::ports::MetricLabels{
                            {"endpoint", "authorize"}, {"status", "302"}}
                        );
                    (*sharedCb)(resp);
                },
                sessAuthTime,
                sessAmr,
                orgId,
                approvedResources,
                offlineGranted
              );
            };
          // writeOrgConsent (R-M2-2, v1.4.0 M2): an org-bound approve
          // records organization_consents rows instead of personal ones
          // when the session user is the org's owner/admin (they speak
          // for the org; the M2 union already covers them personally).
          // A regular member's org-bound approve keeps writing personal
          // rows (a member cannot grant on the org's behalf).
          auto issueConsentCode = [plugin, req, clientId, scope,
                                   internalUserId, sharedCb,
                                   mintCode](std::optional<int32_t> orgId,
                                             bool writeOrgConsent) {
          std::vector<std::string> scopes;
          std::stringstream ss(scope);
          std::string scopeItem;
          while (std::getline(ss, scopeItem, ' '))
          {
              if (!scopeItem.empty())
              {
                  scopes.push_back(scopeItem);
              }
          }

          if (!scopes.empty())
          {
              std::string firstScope = scopes[0];
              int32_t uid = *internalUserId;
              if (orgId.has_value() && writeOrgConsent)
              {
                  // R-M2-2 org path: one row per scope in
                  // organization_consents (V036), granted_by = the session
                  // user, each upsert serialized per (org, client) under
                  // the #219 advisory lock. The org-bound flow only gets
                  // here with a live DB (OrgContextGate validated against
                  // it at authorize AND at this POST), so a missing client
                  // now is a genuine mid-flight failure -> fail visibly.
                  ::drogon::orm::DbClientPtr orgConsentDb;
                  auto *orgPlugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
                  if (orgPlugin && orgPlugin->getStorageType() != "memory")
                  {
                      try
                      {
                          orgConsentDb = ::drogon::app().getDbClient();
                      }
                      catch (...)
                      {
                          orgConsentDb = nullptr;
                      }
                  }
                  if (!orgConsentDb)
                  {
                      respondError(
                        req,
                        *sharedCb,
                        "INTERNAL_ERROR",
                        "consent: organization consent storage unavailable"
                      );
                      return;
                  }
                  auto repo = std::make_shared<
                    ::fulla::storage::postgres::OrgConsentRepository>(orgConsentDb);
                  repo->saveConsent(
                    *orgId,
                    uid,
                    clientId,
                    firstScope,
                    [repo, orgId, uid, clientId, scopes, firstScope, req, sharedCb, mintCode](
                      bool success) {
                        if (!success)
                        {
                            respondError(
                              req,
                              *sharedCb,
                              "INTERNAL_ERROR",
                              "consent: failed to save organization consent "
                                                  "for scope: " +
                                firstScope
                            );
                            return;
                        }

                        for (size_t i = 1; i < scopes.size(); ++i)
                        {
                            repo->saveConsent(*orgId, uid, clientId, scopes[i], [](bool) {});
                        }

                        mintCode(orgId);
                    }
                  );
                  return;
              }
              plugin->saveUserConsent(
                uid,
                clientId,
                firstScope,
                [plugin,
                 uid,
                 clientId,
                 scopes,
                 firstScope,
                 req,
                 sharedCb,
                 orgId,
                 mintCode](bool success) {
                    if (!success)
                    {
                        respondError(
                          req,
                          *sharedCb,
                          "INTERNAL_ERROR",
                          "consent: failed to save user consent for scope: " + firstScope
                        );
                        return;
                    }

                    for (size_t i = 1; i < scopes.size(); ++i)
                    {
                        plugin->saveUserConsent(uid, clientId, scopes[i], [](bool) {});
                    }

                    mintCode(orgId);
                }
              );
          }
          else
          {
              // Review 1.4 (adversarial): keep the stashed org binding on
              // the empty-scope leg too -- the base code passed orgId
              // through here; minting with nullopt silently dropped the
              // binding (fail-closed claim loss, no test pinned it).
              mintCode(orgId);
          }
          };  // issueConsentCode

          // Dispatch: no stash -> straight issuance; stash -> re-run the
          // gate (uniform rejections in this endpoint's error style).
          if (!orgStashed.has_value())
          {
              issueConsentCode(std::nullopt, false);
              return;
          }
          ::fulla::drogon::authz::OrgContextGate::validate(
            std::to_string(*orgStashed),
            clientId,
            *internalUserId,
            sessAmr,
            [req, state, internalUserId,
             issueConsentCode = std::move(issueConsentCode),
             sharedCb](
              const ::fulla::drogon::authz::OrgContextDecision &d) mutable {
                using Kind = ::fulla::drogon::authz::OrgContextDecision::Kind;
                if (d.kind == Kind::Proceed)
                {
                    // R-M2-2 write gate: a live owner/admin of the bound
                    // org grants on the ORG's behalf (org consent rows);
                    // any other member grants personally. The gate above
                    // just re-confirmed membership; this second lookup
                    // reads the ROLE for the write decision. A NoRow here
                    // means the membership vanished between the gate and
                    // this read -- render the SAME uniform rejection the
                    // gate itself uses (never a wrong-mode write); a real
                    // DB failure fails the request visibly.
                    ::drogon::orm::DbClientPtr roleDb;
                    auto *rolePlugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
                    if (rolePlugin && rolePlugin->getStorageType() != "memory")
                    {
                        try
                        {
                            roleDb = ::drogon::app().getDbClient();
                        }
                        catch (...)
                        {
                            roleDb = nullptr;
                        }
                    }
                    if (!roleDb)
                    {
                        respondError(
                          req,
                          *sharedCb,
                          "INTERNAL_ERROR",
                          "consent: organization membership storage unavailable"
                        );
                        return;
                    }
                    auto roleRepo =
                      std::make_shared<::fulla::storage::postgres::ClientOwnersRepository>(
                        roleDb
                      );
                    roleRepo->findMembership(
                      d.orgId,
                      *internalUserId,
                      [roleRepo, req, sharedCb,
                       issueConsentCode = std::move(issueConsentCode), d](
                        const ::fulla::storage::postgres::MembershipLookup &m) {
                          using ::fulla::storage::postgres::LookupStatus;
                          if (m.status == LookupStatus::Error)
                          {
                              respondError(
                                req,
                                *sharedCb,
                                "INTERNAL_ERROR",
                                std::string("consent: membership role lookup failed: ") +
                                  m.error
                              );
                              return;
                          }
                          if (m.status == LookupStatus::NoRow)
                          {
                              // Same uniform rejection the gate uses for a
                              // membership that is no longer current.
                              respondError(
                                req,
                                *sharedCb,
                                "VALIDATION_INVALID_INPUT",
                                "consent: invalid or unauthorized org context"
                              );
                              return;
                          }
                          const std::string role = m.row.getValueOfRole();
                          issueConsentCode(d.orgId, role == "owner" || role == "admin");
                      }
                    );
                    return;
                }
                if (d.kind == Kind::MfaRequired)
                {
                    respondError(
                      req,
                      *sharedCb,
                      "AUTH_MFA_REQUIRED",
                      "consent: organization requires multi-factor authentication"
                    );
                    return;
                }
                // Uniform rejection: membership could have changed since
                // authorize minted the stash; treat identically to an
                // unknown org (anti-enumeration).
                respondError(
                  req,
                  *sharedCb,
                  "VALIDATION_INVALID_INPUT",
                  "consent: invalid or unauthorized org context"
                );
            }
          );
          };  // proceedWithOrgStashed

          auto proceedConsent =
            [consentStore,
             req,
             cb,
             state,
             proceedWithOrgStashed = std::move(proceedWithOrgStashed)]() mutable {
                if (consentStore && req->session() && !state.empty())
                {
                    consentStore->consumeOrgContext(
                      req->session()->sessionId(),
                      state,
                      [req, cb, proceedWithOrgStashed = std::move(proceedWithOrgStashed)](
                        fulla::common::ports::ConsentChallengeStatus status,
                        std::optional<int32_t> orgId
                      ) mutable {
                          detail::resolveConsentOrgContext(
                            status,
                            orgId,
                            std::move(proceedWithOrgStashed),
                            [req, cb] {
                                respondError(
                                  req,
                                  *cb,
                                  "INTERNAL_ERROR",
                                  "consent: organization context storage unavailable"
                                );
                            });
                      }
                    );
                    return;
                }

                proceedWithOrgStashed(::fulla::drogon::utils::OrgContextSlots::consume(
                  req->session(),
                  state,
                  static_cast<int64_t>(::trantor::Date::now().secondsSinceEpoch())
                ));
            };

      if (scope.empty())
      {
          proceedConsent();
          return;
      }
      auto authService = plugin->getAuthorizationService();
      if (!authService)
      {
          respondError(
            req, *cb, "INTERNAL_ERROR", "consent: authorization engine not available"
          );
          return;
      }
      std::vector<std::string> requestedScopes;
      {
          std::stringstream ss(scope);
          std::string item;
          while (std::getline(ss, item, ' '))
          {
              if (!item.empty())
                  requestedScopes.push_back(item);
          }
      }
      authService->evaluateScopes(
        clientId,
        std::to_string(*internalUserId),
        requestedScopes,
        [req, cb, proceedConsent = std::move(proceedConsent)](
          fulla::oauth2::access::ScopeValidationSummary summary) mutable {
            if (summary.hasErrors())
            {
                std::string desc = summary.invalidReasons.empty()
                                     ? "scope validation failed"
                                     : summary.invalidReasons[0];
                if (!desc.empty() && desc.find("admin_role") != std::string::npos)
                {
                    respondError(
                      req,
                      *cb,
                      "AUTHZ_ACCESS_DENIED",
                      "consent: caller lacks required role/permission for requested scope"
                    );
                    return;
                }
                respondError(
                  req, *cb, "VALIDATION_INVALID_INPUT", "consent: " + desc
                );
                return;
            }
            proceedConsent();
        }
      );
      }
          );
        });
      };  // runConsentWithParams

    auto afterCsrfGate3 =
      [this,
       req,
       cb,
       parTx,
       clientId,
       scope,
       redirectUri,
       state,
       codeChallenge,
       codeChallengeMethod,
       nonce,
       runConsentWithParams = std::move(runConsentWithParams)]() mutable {
          if (!parTx.empty())
          {
              par_tx::ParAuthTxStore::instance().consume(
                resolvePlugin(),
                parTx,
                [this, req, cb, runConsentWithParams = std::move(runConsentWithParams)](
                  std::optional<fulla::oauth2::protocol::ParRequest> pushed) mutable {
                    if (!pushed)
                    {
                        respondError(
                          req,
                          *cb,
                          "VALIDATION_INVALID_INPUT",
                          "consent: invalid or expired PAR authorization transaction"
                        );
                        return;
                    }
                    auto dispatchPushed =
                      [pushed = *pushed,
                       runConsentWithParams = std::move(runConsentWithParams)]() mutable {
                          runConsentWithParams(
                            pushed.clientId,
                            pushed.scope,
                            pushed.redirectUri,
                            pushed.state,
                            pushed.codeChallenge,
                            pushed.codeChallengeMethod,
                            pushed.nonce,
                            std::move(pushed.resources)
                          );
                      };
                    if (!pushed->fromPar)
                    {
                        if (auto *plugin = resolvePlugin())
                        {
                            plugin->getClient(
                              pushed->clientId,
                              [req, cb, dispatchPushed = std::move(dispatchPushed)](
                                std::optional<fulla::oauth2::model::OAuth2Client> client
                              ) mutable {
                                  if (client && client->requirePushedAuthorizationRequests)
                                  {
                                      respondError(
                                        req,
                                        *cb,
                                        "VALIDATION_INVALID_INPUT",
                                        "Client requires Pushed Authorization Requests (RFC 9126)"
                                      );
                                      return;
                                  }
                                  dispatchPushed();
                              }
                            );
                            return;
                        }
                    }
                    dispatchPushed();
                });
              return;
          }
          if (!clientId.empty())
          {
              if (auto *plugin = resolvePlugin())
              {
                  plugin->getClient(
                    clientId,
                    [req,
                     cb,
                     clientId,
                     scope,
                     redirectUri,
                     state,
                     codeChallenge,
                     codeChallengeMethod,
                     nonce,
                     runConsentWithParams = std::move(runConsentWithParams)](
                      std::optional<fulla::oauth2::model::OAuth2Client> client) mutable {
                        if (client && client->requirePushedAuthorizationRequests)
                        {
                            respondError(
                              req,
                              *cb,
                              "VALIDATION_INVALID_INPUT",
                              "Client requires Pushed Authorization Requests (RFC 9126)"
                            );
                            return;
                        }
                        runConsentWithParams(
                          std::move(clientId),
                          std::move(scope),
                          std::move(redirectUri),
                          std::move(state),
                          std::move(codeChallenge),
                          std::move(codeChallengeMethod),
                          std::move(nonce),
                          {}
                        );
                    });
                  return;
              }
          }
          runConsentWithParams(
            std::move(clientId),
            std::move(scope),
            std::move(redirectUri),
            std::move(state),
            std::move(codeChallenge),
            std::move(codeChallengeMethod),
            std::move(nonce),
            {}
          );
      };  // afterCsrfGate3

    auto consumeCsrf = std::make_shared<std::function<void()>>(
      [req,
       cb,
       consentStore,
       consentCsrf,
       parTx,
       action,
       clientId,
       scope,
       afterCsrfGate3 = std::move(afterCsrfGate3)]() mutable {
        const bool enforceScopeBinding = parTx.empty() && action != "deny";
        const std::string scopeBindingKey =
          enforceScopeBinding
            ? detail::makeConsentScopeBindingKey(consentCsrf, clientId, scope)
            : std::string{};

        if (consentStore)
        {
            if (!req->session())
            {
                respondError(
                  req, *cb, "AUTH_SESSION_REQUIRED",
                  "consent: an authenticated session is required"
                );
                return;
            }
            const std::string sid = req->session()->sessionId();
            auto consumeRawCsrf = [req, cb, consentStore, sid, consentCsrf, afterCsrfGate3]() mutable {
                consentStore->consumeCsrf(
                  sid,
                  consentCsrf,
                  [req, cb, afterCsrfGate3](
                    fulla::common::ports::ConsentChallengeStatus status
                  ) mutable {
                      if (status == fulla::common::ports::ConsentChallengeStatus::Unavailable)
                      {
                          respondError(
                            req, *cb, "INTERNAL_ERROR", "consent: challenge storage unavailable"
                          );
                          return;
                      }
                      if (status != fulla::common::ports::ConsentChallengeStatus::Ok)
                      {
                          respondError(
                            req, *cb, "VALIDATION_INVALID_INPUT",
                            "consent: missing, expired, or mismatched consent_csrf"
                          );
                          return;
                      }
                      afterCsrfGate3();
                  }
                );
            };
            if (enforceScopeBinding)
            {
                consentStore->consumeCsrf(
                  sid + ":scope",
                  scopeBindingKey,
                  [req, cb, consumeRawCsrf = std::move(consumeRawCsrf)](
                    fulla::common::ports::ConsentChallengeStatus scopeStatus
                  ) mutable {
                      if (scopeStatus == fulla::common::ports::ConsentChallengeStatus::Unavailable)
                      {
                          respondError(
                            req, *cb, "INTERNAL_ERROR", "consent: challenge storage unavailable"
                          );
                          return;
                      }
                      if (scopeStatus != fulla::common::ports::ConsentChallengeStatus::Ok)
                      {
                          respondError(
                            req,
                            *cb,
                            "VALIDATION_INVALID_INPUT",
                            "consent: scope or client_id does not match the authorization challenge"
                          );
                          return;
                      }
                      consumeRawCsrf();
                  }
                );
                return;
            }
            consumeRawCsrf();
            return;
        }

        const int64_t now = static_cast<int64_t>(
          ::trantor::Date::now().secondsSinceEpoch()
        );
        if (
          enforceScopeBinding &&
          !detail::consumeSessionConsentScopeSlot(req->session(), scopeBindingKey, now)
        )
        {
            respondError(
              req,
              *cb,
              "VALIDATION_INVALID_INPUT",
              "consent: scope or client_id does not match the authorization challenge"
            );
            return;
        }
        if (!::fulla::drogon::utils::ConsentCsrfSlots::consume(req->session(), consentCsrf, now))
        {
            respondError(
              req, *cb, "VALIDATION_INVALID_INPUT",
              "consent: missing, expired, or mismatched consent_csrf"
            );
            return;
        }
        afterCsrfGate3();
      });

    detail::resolveSessionAuthority(
      sessionStore_,
      req->session(),
      [consumeCsrf] { (*consumeCsrf)(); },
      [req, cb, userId, sessUserId, consumeCsrf](const fulla::identity::SessionRecord &record) {
          if (record.userId != sessUserId || record.publicSub != userId)
          {
              respondError(
                req,
                *cb,
                "AUTHZ_ACCESS_DENIED",
                "consent: authoritative session does not match the authenticated user"
              );
              return;
          }
          if (record.mfaPending)
          {
              respondError(
                req,
                *cb,
                "AUTH_MFA_REQUIRED",
                "consent: complete MFA verification before granting consent"
              );
              return;
          }
          if (record.mustChangePassword)
          {
              respondError(
                req,
                *cb,
                "AUTH_PASSWORD_CHANGE_REQUIRED",
                "consent: change the account password before granting consent"
              );
              return;
          }
          // Reconcile the local claims with the authoritative record so the
          // consent-issued code carries the record's auth_time/amr: a stale
          // local snapshot could under-report amr (e.g. miss "mfa") to RPs
          // that make access decisions on it.
          if (req->session())
          {
              req->session()->erase("auth_time");
              req->session()->insert("auth_time", record.authTime);
              req->session()->erase("amr");
              if (!record.amr.empty())
              {
                  req->session()->insert("amr", record.amr);
              }
          }
          (*consumeCsrf)();
      },
      [req, cb] {
          if (req->session())
              req->session()->clear();
          respondError(
            req,
            *cb,
            "AUTH_SESSION_REQUIRED",
            "consent: the authenticated session is no longer valid"
          );
      }
    );
}

// #145: forced first-login password change. Unlike PUT /api/me/password
// (Bearer-token protected), this endpoint authenticates via the browser
// session -- a must_change_password user cannot obtain tokens (all code
// issuance is gated), so the session that just passed the first factor is
// the only credential available. Hardened by:
//   * only usable while the session carries the must_change_password marker
//     (set at login from the users row; cleared here on success),
//   * old_password is always verified against the stored hash (same
//     knowledge factor as the login itself),
//   * the password policy (auth.min_password_length) applies,
//   * on success all access/refresh tokens are revoked (same documented
//     batch exemption as PUT /api/me/password) and the audit trail records
//     the change.
void SessionController::changePasswordForced(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // Session must exist, identify a user, and carry the marker.
    if (
      !req->session() || !req->session()->find("userId") ||
      req->session()->get<std::string>("userId").empty() ||
      !req->session()->find("must_change_password") ||
      !req->session()->get<bool>("must_change_password")
    )
    {
        respondError(
          req,
          *sharedCb,
          "AUTH_SESSION_REQUIRED",
          "password/change: only available to a session flagged must_change_password"
        );
        return;
    }
    const std::string sessUserId = req->session()->get<std::string>("userId");
    const std::string sessSub = req->session()->find("sub")
                                  ? req->session()->get<std::string>("sub")
                                  : sessUserId;

    std::string oldPassword;
    std::string newPassword;
    // PR #157 review MINOR 6: JSON body only. The endpoint authenticates via
    // the browser session with no additional nonce, so accepting the
    // form-encoded fallback kept a cross-site <form> POST vector open (dev
    // config ships session_same_site=Null); a simple cross-site form cannot
    // send Content-Type: application/json, so JSON-only closes it. The
    // old_password knowledge requirement stays as the in-band defense.
    if (req->getJsonObject())
    {
        oldPassword = req->getJsonObject()->get("old_password", "").asString();
        newPassword = req->getJsonObject()->get("new_password", "").asString();
    }
    else
    {
        respondError(
          req,
          *sharedCb,
          "VALIDATION_INVALID_INPUT",
          "password/change: a JSON body is required"
        );
        return;
    }

    if (oldPassword.empty() || newPassword.empty())
    {
        respondError(
          req,
          *sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "password/change: old_password and new_password are required"
        );
        return;
    }

    if (newPassword.length() < fulla::drogon::validation::RuleSet::passwordMinLength())
    {
        respondError(
          req,
          *sharedCb,
          "VALIDATION_PASSWORD_TOO_SHORT",
          "password/change: new password must be at least " +
            std::to_string(fulla::drogon::validation::RuleSet::passwordMinLength()) + " characters"
        );
        return;
    }
    // Upper bound: KDF cost scales linearly with input length, so an
    // unbounded new_password is a CPU-amplification surface (PR #157 review
    // MAJOR 3).
    constexpr std::size_t kMaxNewPasswordLength = 128;
    if (newPassword.length() > kMaxNewPasswordLength)
    {
        respondError(
          req,
          *sharedCb,
          "VALIDATION_INVALID_INPUT",
          "password/change: new password must be at most 128 characters"
        );
        return;
    }

    auto db = ::drogon::app().getDbClient();
    // users.id is int4; the session stores the internal id as string.
    int internalId = 0;
    try
    {
        internalId = std::stoi(sessUserId);
    }
    catch (...)
    {
        respondError(
          req, *sharedCb, "AUTH_SESSION_REQUIRED", "password/change: invalid session user id"
        );
        return;
    }

    try
    {
        Criteria pwCrit(Users::Cols::_id, CompareOperator::EQ, internalId);
        Criteria deletedCrit(Users::Cols::_deleted_at, CompareOperator::IsNull);
        Mapper<Users>(db).findBy(
          pwCrit && deletedCrit,
          [sharedCb, req, db, oldPassword, newPassword, internalId, sessSub](
            const std::vector<Users> &users
          ) {
              if (users.empty())
              {
                  respondError(
                    req, *sharedCb, "VALIDATION_RESOURCE_NOT_FOUND", "password/change: user not found"
                  );
                  return;
              }
              const Users &user = users[0];
              // PR #157 review MAJOR 3: the lockout counters below must have
              // a read side too -- the login path (PostgresIdentityRepository)
              // refuses locked accounts before verifying credentials, and
              // without the same check here the wrong-old_password increments
              // would fill locked_until while the endpoint kept accepting
              // attempts (write-only lock = no lock).
              {
                  const int64_t nowSecs = static_cast<int64_t>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                      std::chrono::system_clock::now().time_since_epoch()
                    ).count()
                  );
                  if (user.getValueOfLockedUntil() > nowSecs)
                  {
                      respondError(
                        req,
                        *sharedCb,
                        "AUTH_INVALID_CREDENTIALS",
                        "password/change: account is locked"
                      );
                      return;
                  }
              }
              if (!::fulla::common::utils::PasswordHasher::verify(
                    oldPassword, user.getValueOfPasswordHash(), user.getValueOfSalt()
                  ))
              {
                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                    ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                    ae::kPasswordChangeFailed,
                    "failure",
                    req,
                    sessSub,
                    "user",
                    sessSub
                  );
                  // PR #157 review (MAJOR 2): a wrong old_password must count
                  // toward the account lockout exactly like a failed login —
                  // otherwise the session-authenticated endpoint is an
                  // unthrottled brute-force surface on the knowledge factor.
                  // Same thresholds as PostgresIdentityRepository::
                  // incrementFailedLogins.
                  {
                      const int newFailedCount = user.getValueOfFailedLoginCount() + 1;
                      const int64_t nowSecs = static_cast<int64_t>(
                        std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch()
                        ).count()
                      );
                      int64_t newLockedUntil = 0;
                      if (newFailedCount >= 20)
                          newLockedUntil = nowSecs + 3600;
                      else if (newFailedCount >= 15)
                          newLockedUntil = nowSecs + 1800;
                      else if (newFailedCount >= 10)
                          newLockedUntil = nowSecs + 300;
                      else if (newFailedCount >= 5)
                          newLockedUntil = nowSecs + 60;
                      try
                      {
                          Users lockoutRow = user;
                          lockoutRow.setFailedLoginCount(newFailedCount);
                          lockoutRow.setLockedUntil(newLockedUntil);
                          lockoutRow.setLastFailedLogin(nowSecs);
                          Mapper<Users>(db).update(
                            lockoutRow,
                            [](const size_t) {},
                            [](const ::drogon::orm::DrogonDbException &) {}
                          );
                      }
                      catch (const std::exception &)
                      {
                          // Lockout bookkeeping must not mask the 401.
                      }
                  }
                  respondError(
                    req,
                    *sharedCb,
                    "AUTH_INVALID_CREDENTIALS",
                    "password/change: current password is incorrect"
                  );
                  return;
              }

              std::string newHash;
              try
              {
                  newHash = ::fulla::common::utils::PasswordHasher::hash(newPassword);
              }
              catch (const std::exception &e)
              {
                  respondError(
                    req, *sharedCb, "INTERNAL_ERROR", std::string("Password hashing failed: ") + e.what()
                  );
                  return;
              }

              Users updatedUser = user;
              updatedUser.setPasswordHash(newHash);
              updatedUser.setSalt("");
              updatedUser.setMustChangePassword(false);
              // The email-verified login gate sits after this endpoint in the
              // bootstrap-admin flow: an account whose mailbox is real but
              // unverified (FULLA_BOOTSTRAP_ADMIN_EMAIL deployments) completes
              // the forced change here and would then be locked out with no
              // way to obtain a token. Deliver the verification email now —
              // the gate releases as soon as the operator clicks the link.
              const bool needsVerificationEmail =
                !user.getValueOfEmail().empty() && !user.getValueOfEmailVerified();
              const std::string verificationEmail = user.getValueOfEmail();
              try
              {
                  Mapper<Users>(db).update(
                    updatedUser,
                    [sharedCb, req, db, sessSub, internalId,
                      needsVerificationEmail, verificationEmail](const size_t) {
                        // Exemption (db-operations.md §3): security-critical
                        // batch revoke on password change (same as PUT
                        // /api/me/password). Dual key form (UserReadCache
                        // contract): password-flow tokens cache reads under
                        // the public sub, social-flow tokens under the
                        // numeric id — revoke both key shapes.
                        const std::string internalIdKey = std::to_string(internalId);
                        db->execSqlAsync(
                          "UPDATE oauth2_access_tokens SET revoked = true "
                          "WHERE (revoked = false OR revoked IS NULL) "
                          "AND (user_id = $1 OR user_id = $2) RETURNING token",
                          [sharedCb, req, db, sessSub, internalIdKey,
                            needsVerificationEmail, verificationEmail](const ::drogon::orm::Result &r) {
                              ::fulla::drogon::utils::invalidateRevokedAccessTokensInRedis(r);
                              db->execSqlAsync(
                                "UPDATE oauth2_refresh_tokens SET revoked = true WHERE user_id = "
                                "$1 OR user_id = $2",
                                [sharedCb, req, sessSub, needsVerificationEmail,
                                  verificationEmail](const ::drogon::orm::Result &) {
                                    // PR #157 review (MAJOR 1): demote the
                                    // session to anonymous — the response
                                    // promises "sign in again", and keeping
                                    // the first-factor login state would let
                                    // a flagged MFA-enabled account authorize
                                    // single-factor from this session (the
                                    // must-change branch returns before the
                                    // RequireMfa decision, so no mfa_pending
                                    // marker was ever set for it).
                                    if (req->session())
                                    {
                                        // Rotate the session identifier too:
                                        // the anonymous remnant must not be
                                        // replayable against any future login
                                        // on this browser (fixation defense;
                                        // the old id stays valid 10s for
                                        // in-flight requests only).
                                        req->session()->erase("tracked_in_store");
                                        detail::clearForcedPasswordChangeSessionAndRotate(
                                          *req->session()
                                        );
                                    }
                                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                      ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                      ae::kPasswordChanged,
                                      "success",
                                      req,
                                      sessSub,
                                      "user",
                                      sessSub
                                    );
                                    if (needsVerificationEmail)
                                    {
                                        // Fire-and-forget (failures logged,
                                        // never surfaced): the email-verified
                                        // login gate needs the link, not this
                                        // request's outcome.
                                        services::EmailVerificationService::notifyNewRegistration(
                                          verificationEmail
                                        );
                                    }
                                    Json::Value json;
                                    json["message"] = needsVerificationEmail
                                      ? "Password changed successfully. A verification "
                                        "email has been sent to your address — verify "
                                        "it, then sign in."
                                      : "Password changed successfully. Sign in again to "
                                          "continue.";
                                    (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                                },
                                [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                                    respondError(
                                      req, *sharedCb, "DB_QUERY_ERROR",
                                      std::string("Failed to revoke refresh tokens: ") + e.base().what()
                                    );
                                },
                                sessSub,
                                internalIdKey
                              );
                          },
                          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                              respondError(
                                req, *sharedCb, "DB_QUERY_ERROR",
                                std::string("Failed to revoke access tokens: ") + e.base().what()
                              );
                          },
                          sessSub,
                          internalIdKey
                        );
                    },
                    [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                        respondError(
                          req, *sharedCb, "DB_QUERY_ERROR",
                          std::string("Failed to update password: ") + e.base().what()
                        );
                    }
                  );
              }
              catch (const std::exception &e)
              {
                  respondError(
                    req, *sharedCb, "DB_QUERY_ERROR",
                    std::string("Failed to update password: ") + e.what()
                  );
              }
          },
          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req, *sharedCb, "DB_QUERY_ERROR",
                std::string("Failed to load user: ") + e.base().what()
              );
          }
        );
    }
    catch (const std::exception &e)
    {
        respondError(
          req, *sharedCb, "DB_QUERY_ERROR", std::string("Failed to load user: ") + e.what()
        );
    }
}

void SessionController::logout(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    // Check Authorization header (OAuth2Middleware normally handles this,
    // but direct calls in tests may bypass the filter)
    auto authHeader = req->getHeader("Authorization");
    if (authHeader.empty() || authHeader.length() < 8 || authHeader.substr(0, 7) != "Bearer ")
    {
        respondError(
          req,
          std::move(callback),
          "AUTH_TOKEN_INVALID",
          "logout: missing or invalid Authorization header"
        );
        return;
    }

    // The OAuth2Middleware filter has already validated the token and set attributes
    auto attrs = req->getAttributes();
    std::string userId = attrs->get<std::string>("userId");
    std::string clientId = attrs->get<std::string>("clientId");

    std::string token = authHeader.substr(7);  // Remove "Bearer "

    auto plugin = resolvePlugin();
    if (!plugin)
    {
        respondError(
          req, std::move(callback), "INTERNAL_ERROR", "logout: OAuth2 Plugin not loaded"
        );
        return;
    }

    // F-028 (OIDC RP-Initiated Logout): terminate the server-side session in
    // addition to revoking the access token. logout() is called with a bearer
    // token (API-style), so the session may be absent (e.g. M2M callers); the
    // guard keeps that path a no-op rather than a crash.
    if (req->session())
    {
        ::fulla::drogon::utils::revokeRequestSession(sessionStore_, req);
        req->session()->clear();
    }

    // Revoke the access token, then notify relying parties via the injected
    // SessionManager (whose notifier POSTs a signed logout_token to each RP
    // with an active session + a registered backchannel_logout_uri, see
    // bootstrap::wireIdentityServices() -> BackchannelLogoutNotifier).
    // sessionManager_ is null only in memory-storage / no-DB configurations,
    // where there are no oauth2_clients rows to notify -- so the else branch
    // simply responds.
    auto *sessionManager = sessionManager_;
    plugin->revokeAccessToken(
      token, clientId, [userId, sessionManager, callback = std::move(callback)]() mutable {
          LOG_INFO << "Logout: Token revoked for user " << userId;

          auto respond = [callback = std::move(callback)]() mutable {
              // Respond immediately: notify() is fire-and-forget from the
              // caller's perspective (the notifier's POSTs to RPs do not
              // block this response).
              Json::Value json;
              json["message"] = "Logged out successfully";
              auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
              resp->setStatusCode(::drogon::k200OK);
              callback(resp);
          };

          if (sessionManager)
              sessionManager->logout(userId, std::move(respond));
          else
              respond();
      }
    );
}

void SessionController::endSession(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    // F-027 (OIDC RP-Initiated Logout 1.0 §2): terminate the user's session
    // at the OP and (optionally) redirect to a registered post_logout_redirect_uri.
    // Accepts both GET (link-based) and POST (form-based) per §2.1.
    auto params = req->getParameters();
    std::string idTokenHint = params["id_token_hint"];
    std::string postLogoutRedirectUri = params["post_logout_redirect_uri"];
    std::string clientId = params["client_id"];
    std::string state = params["state"];

    // Validate post_logout_redirect_uri: if id_token_hint is present (and,
    // since #78, signature-verified -- see the gate below), use its aud claim
    // to find the client_id, then require the redirect URI to be one of that
    // client's registered redirect_uris. If id_token_hint is absent, the RP
    // may instead identify itself with the client_id parameter (OIDC
    // RP-Initiated Logout 1.0 §2.1 defines client_id for exactly the
    // no-hint case; §2.3 still requires the post_logout_redirect_uri to be
    // pre-registered for that client, which validateRedirectUri enforces
    // below). #88-3 decision A (2026-09-03).
    auto plugin = resolvePlugin();

    // #78: an id_token_hint MUST pass end-to-end verification (RS256 signature
    // against our own key set, strict alg, kid, issuer, exp) before ANY of its
    // claims influence the logout decision. Previously the payload was decoded
    // without verification and its `sub` drove the backchannel fan-out, so
    // anyone who knew a user's public subject could force that user's logout
    // at every RP. Any failure is a hard 400 (AUTH_INVALID_ID_TOKEN_HINT) --
    // there is deliberately NO silent fallback to "treat as if no hint was
    // supplied". Every rejection returns BEFORE finish() is reachable, so no
    // session is cleared and no relying party is notified.
    Json::Value hintPayload;
    std::string hintSub;
    if (!idTokenHint.empty())
    {
        auto jwkManager = plugin ? plugin->getJwkManager() : nullptr;
        if (!plugin || !jwkManager)
        {
            respondError(
              req,
              callback,
              "INTERNAL_ERROR",
              "end_session: OAuth2Plugin/JwkManager not available for id_token_hint verification"
            );
            return;
        }
        const long long nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch()
        )
                                    .count();
        // #87 L2: verifyAndDecode returns the already-verified payload, so
        // the former second base64+JSON pass (decodeJwtPayloadClaims) is gone.
        fulla::oauth2::JwkManager::JwtVerificationResult verification =
          fulla::oauth2::JwkManager::JwtVerificationResult::Malformed;
        auto verifiedPayload =
          jwkManager->verifyAndDecode(idTokenHint, plugin->getIssuer(), nowSecs, {}, &verification);
        if (!verifiedPayload.has_value())
        {
            respondError(
              req,
              callback,
              "AUTH_INVALID_ID_TOKEN_HINT",
              std::string("end_session: id_token_hint rejected: ") +
                jwtVerificationName(verification)
            );
            return;
        }
        hintPayload = std::move(*verifiedPayload);
        if (hintPayload.isMember("sub") && hintPayload["sub"].isString())
            hintSub = hintPayload["sub"].asString();
        // Subject consistency: with BOTH a browser session and a verified
        // hint, the hint must describe the signed-in user. A mismatch
        // (session of user A + hint of user B) is rejected; the caller has
        // to re-authenticate. An empty session subject (pre-login session)
        // does not participate in the check.
        if (req->session())
        {
            std::string sessionSub = req->session()->get<std::string>("sub");
            if (!sessionSub.empty() && !hintSub.empty() && sessionSub != hintSub)
            {
                respondError(
                  req,
                  callback,
                  "AUTH_INVALID_ID_TOKEN_HINT",
                  "end_session: id_token_hint subject does not match the current session"
                );
                return;
            }
        }
    }

    // #55: attribute the logout to a user for backchannel notification.
    // Preference order: the session's public subject (set by login(); the
    // internal-id "userId" session attr does NOT match
    // oauth2_access_tokens.user_id), then the VERIFIED id_token_hint's sub
    // claim (#78: unreachable for unverified hints -- they 400 above).
    // Bearer-style callers without either stay unattributed (no notify).
    //
    // #88: the aud claim may be a string OR an array of strings (RFC 7519
    // §4.1.3; OIDC allows multi-audience id_tokens). Collect every string
    // element as a client-identification candidate; the post-logout redirect
    // validation tries each against the client registry (fail-closed only
    // when none validates).
    std::vector<std::string> audCandidates;
    if (hintPayload.isMember("aud"))
    {
        if (hintPayload["aud"].isString())
        {
            if (!hintPayload["aud"].asString().empty())
                audCandidates.push_back(hintPayload["aud"].asString());
        }
        else if (hintPayload["aud"].isArray())
        {
            for (const auto &element : hintPayload["aud"])
            {
                if (element.isString() && !element.asString().empty())
                    audCandidates.push_back(element.asString());
            }
        }
        // A present-but-unusable aud structure (e.g. [42]) is not an
        // id_token this OP would issue: reject rather than degrade to the
        // no-hint path below.
        if (!idTokenHint.empty() && audCandidates.empty())
        {
            respondError(
              req,
              callback,
              "AUTH_INVALID_ID_TOKEN_HINT",
              "end_session: id_token_hint aud claim carries no usable client identifier"
            );
            return;
        }
    }
    // #88-3 (decision A): with no id_token_hint, the request's client_id is
    // the RP self-identification the spec defines for exactly this case
    // (RP-Initiated Logout 1.0 §2.1). It feeds the SAME registered-URI gate
    // the aud candidates use, so the redirect target must still be
    // pre-registered for that client -- the relaxation adds no open
    // redirect, and the session-termination semantics below (which a plain
    // parameterless end_session already performs) are unchanged.
    if (idTokenHint.empty() && !clientId.empty())
    {
        audCandidates.push_back(clientId);
    }
    std::string subject;
    if (req->session())
        subject = req->session()->get<std::string>("sub");
    if (subject.empty() && !hintSub.empty())
        subject = hintSub;

    // Shared terminal path: notify the user's OTHER relying parties (OIDC
    // Back-Channel Logout 1.0 §2.1 counts RP-initiated logout as a logout
    // event), then respond. An empty subject or missing sessionManager skips
    // notification. Captured by copy so the synchronous error paths below
    // keep their own callback.
    auto *sessionManager = sessionManager_;
    auto finish = [sessionManager, callback](
                    std::string notifySubject,
                    ::drogon::HttpResponsePtr resp) mutable {
        if (sessionManager && !notifySubject.empty())
            sessionManager->logout(
              notifySubject,
              [callback, resp = std::move(resp)]() mutable { callback(resp); }
            );
        else
            callback(resp);
    };

    if (!postLogoutRedirectUri.empty())
    {
        // audCandidates come from the up-front verified id_token_hint decode
        // above (#88: possibly several, for a multi-audience array aud).

        // Without an id_token_hint (no client to attribute the URI to) we
        // reject immediately -- this server requires pre-registration per
        // §2.3 ("the OP MAY require pre-registration"). #88: enveloped as
        // AUTH_INVALID_ID_TOKEN_HINT (was a plain-text body), still routed
        // through finish so no backchannel notification fires. #88-3: this
        // now only fires when BOTH id_token_hint and client_id are absent.
        if (audCandidates.empty())
        {
            respondError(
              req,
              [finish](const ::drogon::HttpResponsePtr &r) mutable { finish("", r); },
              "AUTH_INVALID_ID_TOKEN_HINT",
              "end_session: post_logout_redirect_uri requires a valid id_token_hint "
              "or client_id for client identification"
            );
            return;
        }
        if (!plugin)
        {
            auto resp = ::drogon::HttpResponse::newHttpResponse();
            resp->setStatusCode(::drogon::k500InternalServerError);
            resp->setBody("OAuth2 Plugin not loaded");
            finish("", resp);
            return;
        }
        // Try each aud candidate against the client registry in order; the
        // first that owns the redirect URI wins, exhaustion is a 400 (#88:
        // enveloped as VALIDATION_REDIRECT_URI_NOT_REGISTERED, was
        // plain text). shared_ptr state: the chain outlives this stack frame
        // and re-enters itself from validateRedirectUri's async callback.
        auto candidates = std::make_shared<std::vector<std::string>>(std::move(audCandidates));
        auto tryCandidate = std::make_shared<std::function<void(size_t)>>();
        *tryCandidate =
          [this, req, postLogoutRedirectUri, state, finish, subject, plugin, candidates, tryCandidate](
            size_t index) mutable {
              if (index >= candidates->size())
              {
                  respondError(
                    req,
                    [finish](const ::drogon::HttpResponsePtr &r) mutable { finish("", r); },
                    "VALIDATION_REDIRECT_URI_NOT_REGISTERED",
                    "end_session: post_logout_redirect_uri is not registered for any "
                    "id_token_hint client"
                  );
                  return;
              }
              // P0-7b (#261): dedicated post-logout whitelist is
              // authoritative when registered; empty falls back to the login
              // redirect_uris (pre-v1.5.0 behavior, inside the validator).
              plugin->validatePostLogoutRedirectUri(
                (*candidates)[index],
                postLogoutRedirectUri,
                [this, req, postLogoutRedirectUri, state, finish, subject, index, candidates,
                 tryCandidate](bool valid) mutable {
                    if (valid)
                    {
                        // Terminate the server-side session (F-027/F-028) and
                        // notify the user's other RPs (#55).
                        if (req->session())
                        {
                            ::fulla::drogon::utils::revokeRequestSession(sessionStore_, req);
                            req->session()->clear();
                        }
                        std::string location = postLogoutRedirectUri;
                        if (!state.empty())
                            location += (location.find('?') == std::string::npos ? "?" : "&") +
                                        std::string("state=") +
                                        ::drogon::utils::urlEncodeComponent(state);
                        auto resp = ::drogon::HttpResponse::newRedirectionResponse(location);
                        resp->setStatusCode(::drogon::k302Found);
                        finish(subject, resp);
                        return;
                    }
                    // §2.3: this candidate does not own the URI -- fail closed
                    // across ALL candidates before answering (do NOT redirect,
                    // do NOT notify).
                    (*tryCandidate)(index + 1);
                }
              );
            };
        (*tryCandidate)(0);
        return;
    }

    // No post_logout_redirect_uri: terminate the session and return a 200 body.
    if (req->session())
    {
        ::fulla::drogon::utils::revokeRequestSession(sessionStore_, req);
        req->session()->clear();
    }

    Json::Value json;
    json["message"] = "Logged out successfully";
    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
    resp->setStatusCode(::drogon::k200OK);
    finish(subject, resp);
}

void SessionController::registerUser(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto errors = ::fulla::drogon::validation::RuleSet::registerUser(req);
    if (
      ::fulla::drogon::validation::HttpResponder::respondIfErrors(errors, std::move(callback))
    )
        return;
    // Parse the same fields RuleSet::registerUser validated. Duplicated inline
    // (not shared with RuleSet) by decision: getParameters() returns empty for
    // application/json bodies, which previously persisted bogus accounts.
    std::string username, password, email, inviteCode;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json)
        {
            username = json->get("username", "").asString();
            password = json->get("password", "").asString();
            email = json->get("email", "").asString();
            // P2-5c review hardening: a wrong-typed member must be a 400,
            // never a jsoncpp LogicError escaping into the event loop
            // (issue #53 shape). The pre-existing username/password/email
            // reads share the flaw and predate this gate.
            if (json->isMember("invite_code"))
            {
                if (!(*json)["invite_code"].isString())
                {
                    respondError(
                      req, callback, "VALIDATION_INVALID_INPUT",
                      "registerUser: invite_code must be a string"
                    );
                    return;
                }
                inviteCode = (*json)["invite_code"].asString();
            }
        }
    }
    else
    {
        auto params = req->getParameters();
        username = params["username"];
        password = params["password"];
        email = params["email"];
        inviteCode = params["invite_code"];
    }

    // P2-5c: invite-only registration gate. The ATOMIC reservation happens
    // BEFORE the user row: the conditional UPDATE arbitrates concurrent
    // registrations (only max_uses of them can win), and a failed
    // registration compensates the use back. Crash-between burns one use --
    // accepted for an invitation system. Every unusable-code reason (unknown
    // / revoked / expired / exhausted / bound-email mismatch) collapses into
    // one refusal: VALIDATION_INVITE_CODE_INVALID (anti-enumeration).
    if (services::RegistrationInvitationService::inviteOnlyEnabled())
    {
        if (inviteCode.empty())
        {
            respondError(
              req, callback, "VALIDATION_INVITE_CODE_REQUIRED",
              "registerUser: invite_only is enabled and invite_code is missing"
            );
            return;
        }
        ::drogon::orm::DbClientPtr db;
        if (auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
            p && p->getStorageType() == "memory")
        {
            respondError(
              req, callback, "VALIDATION_RESOURCE_NOT_FOUND",
              "registerUser: invite_only registration requires a database"
            );
            return;
        }
        try
        {
            db = ::drogon::app().getDbClient();
        }
        catch (...)
        {
            db = nullptr;
        }
        if (!db)
        {
            respondError(req, callback, "DB_CONNECTION_ERROR", "Database unavailable");
            return;
        }
        auto sharedCallback = std::make_shared<
          std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
        auto sharedCode = std::make_shared<const std::string>(inviteCode);
        // Members cannot be captured by name inside nested lambdas (C3480):
        // copy the service pointer to a local. Controllers are
        // process-lifetime singletons (the [this]-allowed layer), so the
        // pointer outlives every callback.
        fulla::identity::AuthService *identityService = identityAuthService_;
        services::RegistrationInvitationService::consume(
          db,
          inviteCode,
          email,
          [req, sharedCallback, sharedCode, email, username, password, identityService](
            bool consumed, int32_t invitationId
          ) {
              if (!consumed)
              {
                  respondError(
                    req, *sharedCallback, "VALIDATION_INVITE_CODE_INVALID",
                    "registerUser: invitation not consumable"
                  );
                  return;
              }
              // Registration with a compensation hook: a failed registration
              // returns the reserved use.
              auto onRegistered = [req,
                                   sharedCallback,
                                   email,
                                   sharedCode,
                                   invitationId,
                                   username,
                                   password,
                                   identityService](const std::string &errorCode) {
                  if (!errorCode.empty())
                  {
                      try
                      {
                          auto db = ::drogon::app().getDbClient();
                          if (db)
                              services::RegistrationInvitationService::compensate(
                                db, *sharedCode
                              );
                      }
                      catch (...)
                      {
                          LOG_ERROR << "registerUser: invite compensation skipped";
                      }
                      respondError(
                        req, *sharedCallback, errorCode, "registerUser failed: " + errorCode
                      );
                      return;
                  }
                  // Success: attribute the use and audit the redemption.
                  try
                  {
                      if (auto db = ::drogon::app().getDbClient(); db)
                          services::RegistrationInvitationService::auditRedemption(
                            db, req, email, invitationId
                          );
                  }
                  catch (...)
                  {
                      LOG_ERROR << "registerUser: invite redemption audit skipped";
                  }
                  // Issue #198: deliver the verification email right away, matching
                  // the open-registration path below.
                  if (!email.empty())
                      services::EmailVerificationService::notifyNewRegistration(email);
                  Json::Value json;
                  json["message"] = "User registered successfully";
                  if (!email.empty())
                      json["note"] = "Please check your email to verify your account";
                  (*sharedCallback)(::drogon::HttpResponse::newHttpJsonResponse(json));
              };
              if (identityService)
                  identityService->registerUser(username, password, email, onRegistered);
              else
                  AuthService::registerUser(username, password, email, onRegistered);
          }
        );
        return;
    }

    auto onRegistered = [callback, email, req](const std::string &errorCode) {
        if (errorCode.empty())
        {
            // Issue #198: deliver the verification email right away. Without
            // this the unverified user holds no credential, so the
            // Bearer-gated /api/verify-email/resend is unreachable for them
            // and (with auth.require_email_verification on) they can never
            // log in. Fire-and-forget: registration must not depend on
            // email delivery.
            if (!email.empty())
                services::EmailVerificationService::notifyNewRegistration(email);
            Json::Value json;
            json["message"] = "User registered successfully";
            if (!email.empty())
                json["note"] = "Please check your email to verify your account";
            auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
            callback(resp);
        }
        else
        {
            // Forward the structured Error_Code from AuthService verbatim to
            // ErrorResponder — no text inspection or hardcoded fallback
            // (Requirement 1.6).
            respondError(req, callback, errorCode, "registerUser failed: " + errorCode);
        }
    };

    // Task 24 slice 4: same injected-service-with-fallback pattern as
    // login() above -- both AuthService::registerUser overloads share the
    // exact (const std::string &errorCode) callback contract already, so
    // onRegistered needs no adaptation.
    if (identityAuthService_)
        identityAuthService_->registerUser(username, password, email, onRegistered);
    else
        AuthService::registerUser(username, password, email, onRegistered);
}

// ---------------------------------------------------------------------------
// P2-5c: GET /api/register/info -- { invite_only: bool }. Public and
// anonymous (the register form is); reads custom config only, so it is
// safe in memory mode and costs no database round trip.
// ---------------------------------------------------------------------------
void SessionController::registrationInfo(
  const ::drogon::HttpRequestPtr &,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    Json::Value json;
    json["invite_only"] = services::RegistrationInvitationService::inviteOnlyEnabled();
    callback(::drogon::HttpResponse::newHttpJsonResponse(json));
}

}  // namespace fulla::drogon::controllers
