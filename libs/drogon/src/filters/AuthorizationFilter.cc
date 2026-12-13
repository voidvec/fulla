#include <fulla/drogon/filters/AuthorizationFilter.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/common/error/ErrorTypes.h>
#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/authz/ResourceScopeRegistry.h>
#include <fulla/drogon/authz/ScopeResolver.h>
#include <fulla/drogon/authz/InsufficientScopeResponder.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <drogon/drogon.h>

#include <algorithm>
#include <string>

namespace fulla::drogon::filters
{

using namespace drogon;

AuthorizationFilter::AuthorizationFilter()
{
}

OAuth2Plugin *AuthorizationFilter::resolvePlugin() const
{
    return plugin_ ? plugin_ : app().getPlugin<OAuth2Plugin>();
}

void AuthorizationFilter::loadConfig()
{
    // Defect 1.4 fix: thread-safe, exactly-once initialization. std::call_once
    // provides its own efficient fast path, so the previous non-atomic
    // `if (initialized_) return;` check-then-act fast path is removed entirely
    // (that read raced with the writes inside the init body).
    std::call_once(initFlag_, [this] { loadRulesSafely(); });
}

void AuthorizationFilter::loadRulesSafely()
{
    // Strong exception guarantee: build the complete result in LOCAL vectors,
    // then commit by swapping into the members only after everything succeeded.
    // std::regex(pattern) may throw std::regex_error and push_back may throw; if
    // we mutated rules_/publicPaths_ directly and threw mid-build, std::call_once
    // would (correctly) NOT consume the flag, leaving the members partially
    // filled and causing duplicate appends on the next retry. Building locally
    // and swapping avoids both partial fill and duplicate-append.
    std::vector<RbacRule> localRules;
    std::vector<std::regex> localPublic;

    auto config = app().getCustomConfig();
    if (config.isMember("rbac_rules") && config["rbac_rules"].isObject())
    {
        auto rules = config["rbac_rules"];
        for (auto it = rules.begin(); it != rules.end(); ++it)
        {
            std::string rawKey = it.name();
            std::string pattern = rawKey;
            RbacRule rule;
            // R1 (P0) fix: support optional "METHOD /path/regex" keys so write
            // endpoints sharing a path with read endpoints (e.g. POST /api/admin/users
            // vs GET /api/admin/users) can carry stricter RBAC rules.
            const auto spacePos = rawKey.find(' ');
            if (spacePos != std::string::npos && spacePos > 0)
            {
                const std::string prefix = rawKey.substr(0, spacePos);
                if (prefix == "GET" || prefix == "POST" || prefix == "PUT" ||
                    prefix == "DELETE" || prefix == "PATCH" || prefix == "HEAD" ||
                    prefix == "OPTIONS")
                {
                    rule.method = prefix;
                    pattern = rawKey.substr(spacePos + 1);
                }
            }
            rule.sourcePattern = pattern;
            rule.pathPattern = std::regex(pattern);

            auto rolesJson = *it;
            if (rolesJson.isArray())
            {
                // Legacy array form: roles only.
                for (const auto &role : rolesJson)
                {
                    rule.allowedRoles.push_back(role.asString());
                }
            }
            else if (rolesJson.isObject())
            {
                // P1-8 (#285) object form: {"roles": [...], "permissions":
                // [...]} -- permissions require the caller's role->permission
                // union to cover every listed name (delegated administration;
                // list specific rules BEFORE catch-alls: first path match
                // decides, and the /api/admin/.* -> ["admin"] DEFAULT-DENY
                // baseline is untouched).
                if (rolesJson.isMember("roles") && rolesJson["roles"].isArray())
                {
                    for (const auto &role : rolesJson["roles"])
                        rule.allowedRoles.push_back(role.asString());
                }
                if (rolesJson.isMember("permissions") && rolesJson["permissions"].isArray())
                {
                    for (const auto &perm : rolesJson["permissions"])
                        rule.requiredPermissions.push_back(perm.asString());
                }
            }
            localRules.push_back(rule);
            LOG_DEBUG << "RBAC Rule Loaded: " << pattern << " -> " << rule.allowedRoles.size()
                      << " roles, " << rule.requiredPermissions.size() << " permissions";
        }
    }
    // Load public paths (no auth required)
    if (config.isMember("public_paths") && config["public_paths"].isArray())
    {
        for (const auto &path : config["public_paths"])
        {
            localPublic.push_back(std::regex(path.asString()));
            LOG_DEBUG << "Public path loaded: " << path.asString();
        }
    }

    // P1-8 (#285): match MOST-SPECIFIC-FIRST. Json::Value object iteration
    // is alphabetical, so "/api/admin/.*" (the catch-all) would precede
    // "/api/admin/users.*" and swallow every specific rule. Longer pattern
    // source = more specific (path-prefix catch-alls are the shortest
    // strings in the family); ties keep insertion order (stable_sort).
    std::stable_sort(
      localRules.begin(),
      localRules.end(),
      [](const RbacRule &a, const RbacRule &b) {
          // Method-qualified rules are more specific than method-agnostic rules.
          const bool aHasMethod = !a.method.empty();
          const bool bHasMethod = !b.method.empty();
          if (aHasMethod != bHasMethod)
              return aHasMethod > bHasMethod;
          return a.sourcePattern.size() > b.sourcePattern.size();
      }
    );

    // Commit atomically (w.r.t. exceptions): only reached when the full build
    // succeeded, so the members are never left in a partially-filled state.
    rules_.swap(localRules);
    publicPaths_.swap(localPublic);
}

void AuthorizationFilter::doFilter(
  const HttpRequestPtr &req,
  FilterCallback &&fcb,
  FilterChainCallback &&fccb
)
{
    loadConfig();

    // Lifetime contract: Drogon Filter instances are process-wide singletons
    // whose lifetime spans the entire process run, same as controllers (see
    // OAuth2StandardController.h). [this] captures in async callbacks below are
    // therefore safe — `this` outlives every async continuation.
    // shared_from_this() is not applicable here because Drogon uses raw pointers
    // (not shared_ptr) to manage Filter instances.

    // 1. Extract Token
    // P1-8 audit fix: Bearer header ONLY. The previous fallback to an
    // access_token query/form parameter (RFC 6750 2.3, forbidden by RFC 9700)
    // leaked tokens into access logs, proxies and Referer headers on every
    // /api/admin/* request. OAuth2AuthFilter already accepts the header only.
    std::string token;
    auto authHeader = req->getHeader("Authorization");
    if (!authHeader.empty() && authHeader.find("Bearer ") == 0)
    {
        token = authHeader.substr(7);
    }

    if (token.empty())
    {
        // Session not found or invalid - use Error Envelope (Req 7.1/7.3)
        LOG_WARN << "Authorization failed: token missing";
        auto error = fulla::common::error::Error::fromCode(
          "AUTH_TOKEN_INVALID", fulla::common::error::RequestId::resolve(req)
        );
        error.message = "Authentication required";
        auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
        fcb(resp);  // Return response -> Use fcb
        return;
    }

    // 2. Validate Token
    auto plugin = resolvePlugin();
    if (!plugin)
    {
        LOG_ERROR << "OAuth2Plugin not found!";
        auto error = fulla::common::error::Error::fromCode(
          "INTERNAL_ERROR", fulla::common::error::RequestId::resolve(req)
        );
        error.message = "OAuth2 plugin not available";
        auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
        fcb(resp);  // Return response -> Use fcb
        return;
    }

    // Wrap callbacks to avoid move/copy issues in nested lambdas
    // FilterCallback (Arg 2) = Return Response (Stop/Deny)
    // FilterChainCallback (Arg 3) = Continue (Pass)
    auto denyCbPtr = std::make_shared<FilterCallback>(std::move(fcb));
    auto nextCbPtr = std::make_shared<FilterChainCallback>(std::move(fccb));

    plugin->validateAccessToken(
      token,
      [this, req, denyCbPtr, nextCbPtr, plugin](
        std::shared_ptr<OAuth2Plugin::AccessToken> at
      ) mutable {
          if (!at)
          {
              LOG_WARN << "Authorization failed: invalid or expired token";
              auto error = fulla::common::error::Error::fromCode(
                "AUTH_TOKEN_INVALID", fulla::common::error::RequestId::resolve(req)
              );
              error.message = "Invalid or expired token";
              auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
              // F-006 (RFC 6750 §3): credentials were presented (Bearer
              // header or access_token parameter) but failed validation --
              // the 401 MUST carry a WWW-Authenticate challenge with
              // error="invalid_token". The missing-credentials branch sends
              // no such header.
              resp->addHeader(
                "WWW-Authenticate",
                "Bearer realm=\"fulla\", error=\"invalid_token\", "
                "error_description=\"Invalid or expired token\""
              );
                  (*denyCbPtr)(resp);
                  return;
              }

              // RFC 8707 (v1.8.0 R2c): fail-closed cross-RS audience check on
              // RBAC-protected Fulla endpoints (e.g. /api/admin/*). A token
              // bound to an external RS URI must never be accepted here.
              {
                  auto cfg = ::drogon::app().getCustomConfig();
                  bool enforceAud = true;
                  std::string expectedAud;
                  bool allowInsecure = false;
                  if (cfg.isMember("oauth2"))
                  {
                      if (
                        cfg["oauth2"].isMember("enforce_audience") &&
                        cfg["oauth2"]["enforce_audience"].isBool()
                      )
                          enforceAud = cfg["oauth2"]["enforce_audience"].asBool();
                      if (
                        cfg["oauth2"].isMember("resource_indicator") &&
                        cfg["oauth2"]["resource_indicator"].isString()
                      )
                          expectedAud = cfg["oauth2"]["resource_indicator"].asString();
                  }
                  if (
                    cfg.isMember("auth") &&
                    cfg["auth"].isMember("allow_insecure_resource_uri") &&
                    cfg["auth"]["allow_insecure_resource_uri"].isBool()
                  )
                      allowInsecure = cfg["auth"]["allow_insecure_resource_uri"].asBool();

                  bool audOk = true;
                  if (enforceAud)
                  {
                      if (!expectedAud.empty())
                      {
                          auto normExp =
                            fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
                              expectedAud, allowInsecure
                            );
                          auto normTok =
                            fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
                              at->audience, allowInsecure
                            );
                          const std::string target = normExp.ok ? normExp.normalized : expectedAud;
                          const std::string actual = normTok.ok ? normTok.normalized : at->audience;
                          audOk = (!actual.empty() && actual == target);
                      }
                      else if (!at->audience.empty() && at->audience != at->clientId)
                      {
                          auto normTok =
                            fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
                              at->audience, true
                            );
                          if (normTok.ok)
                          {
                              const std::string iss = plugin->getIssuer();
                              auto normIss =
                                fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
                                  iss, true
                                );
                              audOk =
                                (!iss.empty() &&
                                 ((normIss.ok && normTok.normalized == normIss.normalized) ||
                                  at->audience == iss));
                          }
                      }
                  }
                  if (!audOk)
                  {
                      LOG_WARN << "AuthorizationFilter: Token audience mismatch (aud='"
                               << at->audience << "')";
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
                      (*denyCbPtr)(resp);
                      return;
                  }
              }

              // Persist the validated principal onto the request so downstream
              // admin handlers can identify the actor (e.g. for audit logging
              // on create/update). Mirrors OAuth2AuthFilter's attribute writes;
              // without this, admin services had no way to know who called them.
              (*req->getAttributes())["userId"] = at->userId;
              (*req->getAttributes())["scope"] = at->scope;
              (*req->getAttributes())["clientId"] = at->clientId;
              (*req->getAttributes())["audience"] = at->audience;
              // v1.4.0 M1 (review nit 6): expose the token's org binding
              // so org-aware handlers (userinfo's org_ctx) do not need a
              // second introspection round-trip for a field this filter
              // already holds. Stringified for attribute-shape consistency.
              if (at->orgId.has_value())
              {
                  (*req->getAttributes())["orgId"] = std::to_string(*at->orgId);
              }

              // 3. Get User Roles
              plugin->getUserRoles(
                at->userId,
            [this, req, denyCbPtr, nextCbPtr, scope = at->scope](
              std::vector<std::string> roles
            ) mutable {
                // #43 resource-scope authorization (RFC 6750 §3.1): consult
                // the central ResourceScopeRegistry for this route's scope
                // requirement (replaces the former hardcoded
                // requiredAdminScopeForPath). This is a second independent
                // gate -- both the scope AND a matching RBAC role must pass.
                // The scope gate is checked first (cheaper, clearer error);
                // the RBAC role gate follows below.
                if (auto *reqmt = fulla::drogon::authz::ResourceScopeRegistry::lookup(
                      req->path(), req->method()
                    ))
                {
                    if (!fulla::drogon::authz::satisfies(scope, *reqmt))
                    {
                        LOG_WARN << "Authorization failed: insufficient scope for path "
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
                        (*denyCbPtr)(fulla::drogon::authz::respondInsufficientScope(req, *reqmt)
                        );
                        return;
                    }
                }

                // 4. Check Access (RBAC role gate + P1-8 permission
                // semantics). Permissions resolve through the shared
                // plugin resolver; an unavailable resolver degrades to
                // the historical role-only gate (empty permission set —
                // permissions-only rules then deny, the conservative side).
                {
                    auto *permPlugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
                    auto resolver =
                      permPlugin ? permPlugin->getRolePermissionResolver() : nullptr;
                    auto decide =
                      std::make_shared<std::function<void(std::unordered_set<std::string>)>>(
                        [this, req, denyCbPtr, nextCbPtr, roles](
                          std::unordered_set<std::string> permissions) mutable {
                            // R1 (P0) fix: expose caller's resolved roles and
                            // permissions to downstream admin services for
                            // privilege-ceiling enforcement.
                            (*req->getAttributes())["callerRoles"] = roles;
                            (*req->getAttributes())["callerPermissions"] = permissions;

                            if (checkAccess(roles, permissions, req->path(), req->methodString()))
                            {
                                (*nextCbPtr)();  // ALLOW -> Continue
                            }
                            else
                            {
                                LOG_WARN << "Authorization failed: insufficient permissions "
                                            "for path "
                                         << req->path();
                                auto error = fulla::common::error::Error::fromCode(
                                  "AUTHZ_INSUFFICIENT_PERMISSIONS",
                                  fulla::common::error::RequestId::resolve(req)
                                );
                                error.message = "Insufficient permissions";
                                auto resp =
                                  fulla::common::error::ErrorResponder::buildResponse(req, error);
                                (*denyCbPtr)(resp);  // DENY -> Return 403
                            }
                        });
                    if (resolver)
                    {
                        resolver->resolveForRoles(
                          roles, [decide](std::unordered_set<std::string> permissions) mutable {
                              (*decide)(std::move(permissions));
                          });
                    }
                    else
                    {
                        (*decide)({});
                    }
                }
            }
          );
      }
    );
}

bool AuthorizationFilter::checkAccess(
  const std::vector<std::string> &userRoles,
  const std::string &path
)
{
    // Pre-P1-8 roles-only semantics (no permission resolution).
    static const std::unordered_set<std::string> kNoPermissions;
    return checkAccess(userRoles, kNoPermissions, path);
}

bool AuthorizationFilter::checkAccess(
  const std::vector<std::string> &userRoles,
  const std::unordered_set<std::string> &userPermissions,
  const std::string &path
)
{
    return checkAccess(userRoles, userPermissions, path, "");
}

bool AuthorizationFilter::checkAccess(
  const std::vector<std::string> &userRoles,
  const std::unordered_set<std::string> &userPermissions,
  const std::string &path,
  const std::string &method
)
{
    // Check public paths first (no auth required)
    for (const auto &publicPath : publicPaths_)
    {
        if (std::regex_match(path, publicPath))
            return true;
    }

    // Check RBAC rules (first path match decides: specific rules must be
    // listed BEFORE catch-alls -- documented in configuration-guide).
    for (const auto &rule : rules_)
    {
        if (!rule.method.empty() && rule.method != method)
            continue;
        if (std::regex_match(path, rule.pathPattern))
        {
            // P1-8 (#285): an entry with a permissions requirement passes
            // iff the caller's permission union covers every listed name
            // (and, when the entry also lists roles, a role matches). A
            // permissions-only entry is the delegated-administration shape
            // (the helpdesk red line).
            if (!rule.requiredPermissions.empty())
            {
                bool permissionsCovered = true;
                for (const auto &perm : rule.requiredPermissions)
                {
                    if (userPermissions.find(perm) == userPermissions.end())
                    {
                        permissionsCovered = false;
                        break;
                    }
                }
                if (permissionsCovered && rule.allowedRoles.empty())
                    return true;
            }
            // Roles check (unchanged semantics).
            for (const auto &allowed : rule.allowedRoles)
            {
                for (const auto &userRole : userRoles)
                {
                    if (userRole == allowed)
                        return true;
                }
            }
            // Rule matched but nothing entitled -> DENY
            return false;
        }
    }

    // DEFAULT DENY: no rule matched and not in public_paths
    return false;
}

}  // namespace fulla::drogon::filters
