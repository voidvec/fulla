#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace fulla::oauth2::protocol
{

// An empty value is omission. Overflow must never become a truncated grant.
struct RefreshScopeRequest
{
    std::string value;
    bool exceedsSizeLimit = false;
};

// Explicit scope only: empty, malformed and over-limit inputs return nullopt.
std::optional<std::string> canonicalizeRefreshScope(std::string_view scope);

// Preserves exact legacy equality. Otherwise requires a valid nonempty subset.
// No allocation; intended for the authoritative rotation lock.
bool isRefreshAccessScopeAllowed(std::string_view candidate, std::string_view grant) noexcept;

}  // namespace fulla::oauth2::protocol
