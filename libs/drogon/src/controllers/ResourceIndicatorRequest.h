#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace fulla::drogon::controllers::detail
{

struct ParsedResourceIndicatorRequest
{
    /// Malformed percent-encoding, non-form POST content type, or resource
    /// supplied in URL query on a POST protocol endpoint (Decision 1A).
    bool invalidRequest = false;
    /// Empty resource value, count/length overflow, or invalid absolute URI.
    bool invalidTarget = false;
    std::string errorDescription;
    /// Canonicalized, deduplicated, lexicographically sorted resource indicators.
    std::vector<std::string> resources;
    /// True if at least one `resource` key appeared in the parsed input.
    bool present = false;
};

/// Parse all `resource` parameters from a raw URL query string (GET /oauth2/authorize),
/// avoiding Drogon's map folding on repeated keys.
ParsedResourceIndicatorRequest parseAuthorizeResourceIndicators(
  std::string_view query,
  bool allowInsecureHttp = false
);

/// Parse all `resource` parameters from a POST form-encoded protocol endpoint
/// (/oauth2/par, /oauth2/token, /oauth2/device_authorization).
/// Enforces Decision 1A: any `resource` key in `query` yields invalidRequest=true.
ParsedResourceIndicatorRequest parseFormResourceIndicators(
  std::string_view query,
  std::string_view body,
  std::string_view contentType,
  bool allowInsecureHttp = false
);

/// Returns true if the raw URL query string contains any `resource` key
/// (regardless of value). Used for RFC 9126 PAR override defense.
bool queryHasResourceParameter(std::string_view query);

}  // namespace fulla::drogon::controllers::detail
