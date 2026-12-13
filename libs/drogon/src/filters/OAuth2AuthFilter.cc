#include <fulla/drogon/filters/OAuth2AuthFilter.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/common/error/ErrorTypes.h>
#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/authz/ResourceScopeRegistry.h>
#include <fulla/drogon/authz/ScopeResolver.h>
#include <fulla/drogon/authz/InsufficientScopeResponder.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <drogon/drogon.h>

namespace
{

bool isAudienceEnforcedByConfig()
{
    auto cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("oauth2") &&
      cfg["oauth2"].isMember("enforce_audience") &&
      cfg["oauth2"]["enforce_audience"].isBool()
    )
    {
        return cfg["oauth2"]["enforce_audience"].asBool();
    }
    return true;
}

std::string configuredResourceIndicator()
{
    auto cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("oauth2") &&
      cfg["oauth2"].isMember("resource_indicator") &&
      cfg["oauth2"]["resource_indicator"].isString()
    )
    {
        return cfg["oauth2"]["resource_indicator"].asString();
    }
    return "";
}

bool allowInsecureResourceUriByConfig()
{
    auto cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("auth") &&
      cfg["auth"].isMember("allow_insecure_resource_uri") &&
      cfg["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return cfg["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

bool isTokenAudienceAccepted(
  const std::string &tokenAudience,
  const std::string &tokenClientId,
  const std::string &expectedAudience,
  const std::string &issuer,
  bool allowInsecure
)
{
    if (!expectedAudience.empty())
    {
        auto normExp = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
          expectedAudience, allowInsecure
        );
        const std::string target = normExp.ok ? normExp.normalized : expectedAudience;
        auto normTok = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
          tokenAudience, allowInsecure
        );
        const std::string actual = normTok.ok ? normTok.normalized : tokenAudience;
        return !actual.empty() && actual == target;
    }

    // Fail-closed cross-RS protection on default AS endpoints: reject any token
    // bound to an external resource URI (audience != clientId && audience != issuer).
    if (tokenAudience.empty() || tokenAudience == tokenClientId)
        return true;

    auto normTok = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
      tokenAudience, true /* accept http/https URIs so external http:// RS URIs are caught too */
    );
    if (!normTok.ok)
        return true;

    if (!issuer.empty())
    {
        auto normIss =
          fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(issuer, true);
        if (normIss.ok && normTok.normalized == normIss.normalized)
            return true;
        if (tokenAudience == issuer)
            return true;
    }
    return false;
}

}  // namespace

OAuth2Plugin *fulla::drogon::filters::OAuth2AuthFilter::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<OAuth2Plugin>();
}

void fulla::drogon::filters::OAuth2AuthFilter::doFilter(
  const HttpRequestPtr &req,
  FilterCallback &&fcb,
  FilterChainCallback &&fccb
)
{
    try
    {
        auto plugin = resolvePlugin();
        if (!plugin)
        {
            LOG_ERROR << "OAuth2AuthFilter: OAuth2Plugin not found";
            auto error = fulla::common::error::Error::fromCode(
              "INTERNAL_ERROR", fulla::common::error::RequestId::resolve(req)
            );
            error.message = "OAuth2 plugin not available";
            auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
            fcb(resp);
            return;
        }

        if (req->method() == Options)
        {
            fccb();
            return;
        }

        std::string token;
        auto authHeader = req->getHeader("Authorization");
        if (!authHeader.empty() && authHeader.rfind("Bearer ", 0) == 0)
        {
            token = authHeader.substr(7);
        }
        else if (
          req->method() == Post && req->path() == "/oauth2/userinfo" &&
          req->contentType() == CT_APPLICATION_X_FORM
        )
        {
            // OIDC Core 5.3.1 + RFC 6750 2.2: allow form-encoded body
            // access_token on POST /oauth2/userinfo (never URL query params).
            token = req->getParameter("access_token");
        }
        if (token.empty())
        {
            LOG_WARN << "OAuth2AuthFilter: Missing or invalid Authorization header";
            auto error = fulla::common::error::Error::fromCode(
              "AUTH_TOKEN_INVALID", fulla::common::error::RequestId::resolve(req)
            );
            error.message = "Missing or invalid Authorization header";
            auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
            fcb(resp);
            return;
        }

        // Async Token Validation
        const std::string expectedAud =
          !expectedAudience_.empty() ? expectedAudience_ : configuredResourceIndicator();
        const bool enforceAud = !expectedAudience_.empty() || isAudienceEnforcedByConfig();
        const bool allowInsecure = allowInsecureResourceUriByConfig();
        const std::string issuer = plugin->getIssuer();

        plugin->validateAccessToken(
          token,
          [req,
           expectedAud,
           enforceAud,
           allowInsecure,
           issuer,
           fcb = std::move(fcb),
           fccb = std::move(fccb)](std::shared_ptr<OAuth2Plugin::AccessToken> tokenInfo) {
              if (!tokenInfo)
              {
                  LOG_WARN << "OAuth2AuthFilter: Token validation failed";
                  auto error = fulla::common::error::Error::fromCode(
                    "AUTH_TOKEN_INVALID", fulla::common::error::RequestId::resolve(req)
                  );
                  error.message = "Invalid or expired token";
                  auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
                  // F-006 (RFC 6750 §3): the request carried Bearer
                  // credentials that failed validation, so the 401 MUST carry
                  // a WWW-Authenticate challenge with error="invalid_token".
                  // (The no-credentials branch above intentionally sends none.)
                  resp->addHeader(
                    "WWW-Authenticate",
                    "Bearer realm=\"fulla\", error=\"invalid_token\", "
                    "error_description=\"Invalid or expired token\""
                  );
                  fcb(resp);
                  return;
              }

              // RFC 8707 (v1.8.0 R2c): fail-closed audience verification.
              if (
                enforceAud &&
                !isTokenAudienceAccepted(
                  tokenInfo->audience, tokenInfo->clientId, expectedAud, issuer, allowInsecure
                )
              )
              {
                  LOG_WARN << "OAuth2AuthFilter: Token audience mismatch (aud='"
                           << tokenInfo->audience << "', expected='" << expectedAud << "')";
                  auto error = fulla::common::error::Error::fromCode(
                    "AUTH_TOKEN_INVALID", fulla::common::error::RequestId::resolve(req)
                  );
                  error.message = "Token audience mismatch";
                  auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
                  resp->addHeader(
                    "WWW-Authenticate",
                    "Bearer realm=\"fulla\", error=\"invalid_token\", "
                    "error_description=\"Token audience mismatch\""
                  );
                  fcb(resp);
                  return;
              }

              // Success: token validated. Persist the principal for the
              // downstream handler.
              (*req->getAttributes())["userId"] = tokenInfo->userId;
              (*req->getAttributes())["scope"] = tokenInfo->scope;
              (*req->getAttributes())["clientId"] = tokenInfo->clientId;
              (*req->getAttributes())["audience"] = tokenInfo->audience;
              // v1.4.0 M1 (review nit 6): expose the token's org binding so
              // org-aware handlers (userinfo's org_ctx) skip a second
              // introspection round-trip. Stringified for attribute-shape
              // consistency. (Mirrored in AuthorizationFilter.)
              if (tokenInfo->orgId.has_value())
              {
                  (*req->getAttributes())["orgId"] = std::to_string(*tokenInfo->orgId);
              }

              // #43 resource-scope authorization (RFC 6750 §3.1): consult the
              // central ResourceScopeRegistry for this route's scope
              // requirement (replaces the former hardcoded
              // requiredScopeForPath). Order is deliberate: prove the bearer
              // is valid FIRST (401 invalid_token above), THEN prove it is
              // scoped for the resource (403 insufficient_scope here).
              if (auto *reqmt = fulla::drogon::authz::ResourceScopeRegistry::lookup(
                    req->path(), req->method()
                  ))
              {
                  if (!fulla::drogon::authz::satisfies(tokenInfo->scope, *reqmt))
                  {
                      LOG_WARN << "OAuth2AuthFilter: insufficient_scope for path "
                               << req->path() << " (requires '"
                               << [&] {
                                      std::string s;
                                      for (size_t i = 0; i < reqmt->scopes.size(); ++i)
                                      {
                                          if (i > 0)
                                              s += " ";
                                          s += reqmt->scopes[i];
                                      }
                                      return s;
                                  }()
                               << "')";
                      fcb(fulla::drogon::authz::respondInsufficientScope(req, *reqmt));
                      return;
                  }
              }

              fccb();
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "OAuth2AuthFilter: Unhandled exception: " << e.what();
        auto error = fulla::common::error::Error::fromCode(
          "INTERNAL_ERROR", fulla::common::error::RequestId::resolve(req)
        );
        error.message = "Internal filter error";
        auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
        fcb(resp);
    }
    catch (...)
    {
        LOG_ERROR << "OAuth2AuthFilter: Unknown exception";
        auto error = fulla::common::error::Error::fromCode(
          "INTERNAL_ERROR", fulla::common::error::RequestId::resolve(req)
        );
        error.message = "Internal filter error";
        auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
        fcb(resp);
    }
}
