#pragma once

#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <json/json.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace fulla::oauth2::protocol
{

inline constexpr const char *kGrantTypeTokenExchange =
  "urn:ietf:params:oauth:grant-type:token-exchange";
inline constexpr const char *kTokenTypeAccessToken =
  "urn:ietf:params:oauth:token-type:access_token";
inline constexpr int64_t kDefaultExchangeMaxTtlSeconds = 300;
inline constexpr int64_t kMaxAllowedExchangeTtlSeconds = 3600;

/// Known OAuth 2.0 grant_type values supported by Fulla (v1.8.0 P3-4).
inline bool isKnownGrantType(std::string_view grantType)
{
    return grantType == "authorization_code" || grantType == "refresh_token" ||
           grantType == "client_credentials" ||
           grantType == "urn:ietf:params:oauth:grant-type:device_code" ||
           grantType == kGrantTypeTokenExchange;
}

/// Decision 1A: DCR MUST NOT self-register the high-privilege token-exchange
/// grant; only Admin API / server configuration may enable it.
inline bool isDcrAllowedGrantType(std::string_view grantType)
{
    return grantType == "authorization_code" || grantType == "refresh_token" ||
           grantType == "client_credentials" ||
           grantType == "urn:ietf:params:oauth:grant-type:device_code";
}

/// P0 red-line invariant: token-exchange requires EXPLICIT opt-in in
/// allowed_grant_types. An empty list (legacy grandfather rule) MUST return false.
inline bool clientExplicitlyAllowsTokenExchange(
  const std::vector<std::string> &allowedGrantTypes
)
{
    return std::find(
             allowedGrantTypes.begin(), allowedGrantTypes.end(), kGrantTypeTokenExchange
           ) != allowedGrantTypes.end();
}

struct TargetExchangeResourceResult
{
    bool ok = false;
    std::string target;
    std::string errorCode;
    std::string errorDescription;
};

/// Decision 2A (RFC 8693 §2.1 + RFC 8707): accept `resource` and/or `audience`
/// as single absolute URIs; when both are supplied they MUST normalize to the
/// exact same canonical URI.
inline TargetExchangeResourceResult resolveTargetExchangeResource(
  const std::optional<std::string> &resourceParam,
  const std::optional<std::string> &audienceParam,
  bool allowInsecureHttp = false
)
{
    const bool hasRes = resourceParam.has_value() && !resourceParam->empty();
    const bool hasAud = audienceParam.has_value() && !audienceParam->empty();
    if (!hasRes && !hasAud)
    {
        return {
          false,
          "",
          "invalid_target",
          "token exchange requires a target resource or audience parameter"
        };
    }

    std::string normRes;
    if (hasRes)
    {
        auto v = validateAndNormalizeResourceIndicator(*resourceParam, allowInsecureHttp);
        if (!v.ok)
            return {false, "", "invalid_target", "invalid resource parameter: " + v.error};
        normRes = std::move(v.normalized);
    }

    std::string normAud;
    if (hasAud)
    {
        auto v = validateAndNormalizeResourceIndicator(*audienceParam, allowInsecureHttp);
        if (!v.ok)
            return {false, "", "invalid_target", "invalid audience parameter: " + v.error};
        normAud = std::move(v.normalized);
    }

    if (hasRes && hasAud && normRes != normAud)
    {
        return {
          false,
          "",
          "invalid_target",
          "resource and audience parameters must resolve to the same target URI"
        };
    }

    return {true, hasRes ? normRes : normAud, "", ""};
}

inline std::vector<std::string> splitWhitespaceTokens(std::string_view text)
{
    std::vector<std::string> tokens;
    std::size_t i = 0;
    const std::size_t n = text.size();
    while (i < n)
    {
        while (i < n && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n'))
            ++i;
        const std::size_t start = i;
        while (i < n && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n')
            ++i;
        if (i > start)
            tokens.emplace_back(text.substr(start, i - start));
    }
    return tokens;
}

struct DelegatedScopeResult
{
    bool ok = false;
    std::string scope;
    std::string errorDescription;
};

/// Compute delegated access token scopes:
///   requested ∩ subjectScope ∩ clientAllowedScopes (if non-empty) ∩ policyAllowedScopes.
/// Strictly forbids `offline_access` and rejects empty intersections.
inline DelegatedScopeResult computeDelegatedScopes(
  const std::optional<std::string> &requestedScopeOpt,
  std::string_view subjectScope,
  const std::vector<std::string> &clientAllowedScopes,
  std::string_view policyAllowedScopes
)
{
    const auto subjTokens = splitWhitespaceTokens(subjectScope);
    const auto polTokens = splitWhitespaceTokens(policyAllowedScopes);
    std::set<std::string> subjSet(subjTokens.begin(), subjTokens.end());
    std::set<std::string> polSet(polTokens.begin(), polTokens.end());
    std::set<std::string> clientSet(clientAllowedScopes.begin(), clientAllowedScopes.end());

    // offline_access can never be delegated via token exchange (AT-only).
    subjSet.erase(kOfflineAccessScope);
    polSet.erase(kOfflineAccessScope);

    auto allowedByAll = [&](const std::string &tok) -> bool {
        if (tok == kOfflineAccessScope)
            return false;
        if (subjSet.find(tok) == subjSet.end())
            return false;
        if (polSet.find(tok) == polSet.end())
            return false;
        if (!clientSet.empty() && clientSet.find(tok) == clientSet.end())
            return false;
        return true;
    };

    std::vector<std::string> granted;
    std::set<std::string> seen;

    if (requestedScopeOpt.has_value())
    {
        const auto reqTokens = splitWhitespaceTokens(*requestedScopeOpt);
        if (reqTokens.empty())
            return {false, "", "requested scope must not be empty"};

        for (const auto &tok : reqTokens)
        {
            if (tok == kOfflineAccessScope)
                return {false, "", "offline_access scope is not permitted for token exchange"};
            if (!allowedByAll(tok))
                return {false, "", "requested scope exceeds delegated permissions: " + tok};
            if (seen.insert(tok).second)
                granted.push_back(tok);
        }
    }
    else
    {
        for (const auto &tok : subjTokens)
        {
            if (allowedByAll(tok) && seen.insert(tok).second)
                granted.push_back(tok);
        }
    }

    if (granted.empty())
        return {false, "", "no scopes permitted for this delegation"};

    std::string out;
    for (std::size_t i = 0; i < granted.size(); ++i)
    {
        if (i > 0)
            out.push_back(' ');
        out += granted[i];
    }
    return {true, std::move(out), ""};
}

/// Monotonic non-increasing TTL calculation for exchanged access tokens.
/// Returns 0 if the subject token is already expired.
inline int64_t computeExchangedTtl(
  int64_t subjectExpiresAt,
  int64_t nowSeconds,
  int64_t policyMaxTtlSeconds,
  int64_t serverExchangeMaxTtlSeconds,
  int64_t accessTokenTtlSeconds
)
{
    const int64_t remaining = subjectExpiresAt - nowSeconds;
    if (remaining <= 0)
        return 0;

    int64_t ttl = remaining;
    if (policyMaxTtlSeconds > 0)
        ttl = (std::min)(ttl, policyMaxTtlSeconds);
    if (serverExchangeMaxTtlSeconds > 0)
        ttl = (std::min)(ttl, serverExchangeMaxTtlSeconds);
    if (accessTokenTtlSeconds > 0)
        ttl = (std::min)(ttl, accessTokenTtlSeconds);
    return ttl;
}

/// Verify that the subject token's audience is permitted by the delegation policy.
/// `allowedSubjectAudiences` MUST be non-empty (fail-closed); entries may be
/// canonical resource URIs or an exact client_id match.
inline bool isSubjectAudienceAllowed(
  const std::string &subjectAudience,
  const std::string &subjectClientId,
  const std::vector<std::string> &allowedSubjectAudiences,
  bool allowInsecureHttp = false
)
{
    if (allowedSubjectAudiences.empty())
        return false;

    const std::string effectiveAud = subjectAudience.empty() ? subjectClientId : subjectAudience;
    if (effectiveAud.empty())
        return false;

    auto normActual = validateAndNormalizeResourceIndicator(effectiveAud, allowInsecureHttp);
    for (const auto &entry : allowedSubjectAudiences)
    {
        if (entry == effectiveAud)
            return true;
        if (normActual.ok)
        {
            auto normEntry = validateAndNormalizeResourceIndicator(entry, allowInsecureHttp);
            if (normEntry.ok && normEntry.normalized == normActual.normalized)
                return true;
        }
    }
    return false;
}

/// Build RFC 8693 §4.1 single-hop actor claim JSON (`{"sub":"<actor_client_id>"}`).
inline std::string buildSingleHopActorClaimJson(const std::string &actorClientId)
{
    Json::Value obj(Json::objectValue);
    obj["sub"] = actorClientId;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, obj);
}

}  // namespace fulla::oauth2::protocol
