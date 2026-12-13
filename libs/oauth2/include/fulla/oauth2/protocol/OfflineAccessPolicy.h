#pragma once

#include <algorithm>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fulla::oauth2::protocol
{

inline constexpr const char *kOfflineAccessScope = "offline_access";
inline constexpr const char *kOfflineAccessPolicyLegacy = "legacy";
inline constexpr const char *kOfflineAccessPolicyStrict = "strict";

inline bool isValidOfflineAccessPolicy(std::string_view policy)
{
    return policy == kOfflineAccessPolicyLegacy || policy == kOfflineAccessPolicyStrict;
}

inline bool hasWhitespaceToken(std::string_view list, std::string_view target)
{
    std::size_t i = 0;
    const std::size_t n = list.size();
    while (i < n)
    {
        while (i < n && (list[i] == ' ' || list[i] == '\t' || list[i] == '\r' || list[i] == '\n'))
            ++i;
        const std::size_t start = i;
        while (i < n && list[i] != ' ' && list[i] != '\t' && list[i] != '\r' && list[i] != '\n')
            ++i;
        if (i > start && list.substr(start, i - start) == target)
            return true;
    }
    return false;
}

inline bool hasOfflineAccessScope(std::string_view scope)
{
    return hasWhitespaceToken(scope, kOfflineAccessScope);
}

inline bool hasPromptValue(std::string_view prompt, std::string_view value)
{
    return hasWhitespaceToken(prompt, value);
}

inline std::string stripScopeToken(std::string_view scope, std::string_view tokenToStrip)
{
    std::string out;
    std::size_t i = 0;
    const std::size_t n = scope.size();
    while (i < n)
    {
        while (i < n && (scope[i] == ' ' || scope[i] == '\t' || scope[i] == '\r' || scope[i] == '\n'))
            ++i;
        const std::size_t start = i;
        while (i < n && scope[i] != ' ' && scope[i] != '\t' && scope[i] != '\r' && scope[i] != '\n')
            ++i;
        if (i > start)
        {
            const std::string_view tok = scope.substr(start, i - start);
            if (tok != tokenToStrip)
            {
                if (!out.empty())
                    out.push_back(' ');
                out.append(tok.data(), tok.size());
            }
        }
    }
    return out;
}

inline bool clientExplicitlyAllowsRefreshGrant(const std::vector<std::string> &allowedGrantTypes)
{
    if (allowedGrantTypes.empty())
        return true;
    return std::find(allowedGrantTypes.begin(), allowedGrantTypes.end(), "refresh_token") !=
           allowedGrantTypes.end();
}

/// OIDC Core 1.0 §11 refresh-token issuance decision (v1.8.0 R3).
/// - legacy (default): preserves existing unconditional refresh_token issuance.
/// - strict: requires explicit `refresh_token` in allowed_grant_types (when non-empty),
///   `offline_access` present in granted scope, and (when provided on authorization code)
///   codeOfflineGranted == true.
inline bool shouldIssueRefreshToken(
  std::string_view offlineAccessPolicy,
  std::string_view grantedScope,
  const std::optional<bool> &codeOfflineGranted,
  const std::vector<std::string> &allowedGrantTypes
)
{
    if (offlineAccessPolicy != kOfflineAccessPolicyStrict)
        return true;

    if (!clientExplicitlyAllowsRefreshGrant(allowedGrantTypes))
        return false;

    if (!hasOfflineAccessScope(grantedScope))
        return false;

    if (codeOfflineGranted.has_value() && !*codeOfflineGranted)
        return false;

    return true;
}

}  // namespace fulla::oauth2::protocol
