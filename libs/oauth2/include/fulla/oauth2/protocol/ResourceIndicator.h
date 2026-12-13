#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fulla::oauth2::protocol
{

/// RFC 8707 §2: bounded resource indicator length (matches VARCHAR(255)
/// audience column) and per-request count cap (anti-DoS).
inline constexpr std::size_t kMaxResourceIndicatorLength = 255;
inline constexpr std::size_t kMaxResourceIndicatorCount = 8;

struct ResourceValidationResult
{
    bool ok = false;
    std::string normalized;
    std::string error;
};

struct CanonicalResourcesResult
{
    bool ok = false;
    std::vector<std::string> resources;
    std::string error;
};

struct AudienceResolutionResult
{
    bool ok = false;
    std::string audience;
    std::string error;
};

/// Validate and canonicalize a single RFC 8707 §2 resource indicator:
/// - non-empty, <= kMaxResourceIndicatorLength bytes
/// - no ASCII control chars (0x00-0x1F, 0x7F), whitespace, or '#' fragment
/// - valid RFC 3986 absolute URI (scheme + non-empty scheme-specific part)
/// - scheme lowercased; dangerous schemes (javascript/data/file/vbscript/blob) rejected
/// - for http/https: host required & lowercased, no userinfo@, default port stripped,
///   no '.' / '..' path dot-segments; plain http rejected unless loopback or
///   allowInsecureHttp == true.
ResourceValidationResult validateAndNormalizeResourceIndicator(
  std::string_view raw,
  bool allowInsecureHttp = false
);

/// Validate, normalize, deduplicate, and lexicographically sort a list of
/// RFC 8707 resource indicators (enforcing kMaxResourceIndicatorCount before
/// deduplication).
CanonicalResourcesResult canonicalizeResourceIndicators(
  const std::vector<std::string> &rawResources,
  bool allowInsecureHttp = false
);

/// Check whether a normalized resource indicator is permitted by a client's
/// registered allowed_resources allowlist (empty allowlist = unrestricted).
bool isResourceAllowedForClient(
  const std::string &normalizedResource,
  const std::vector<std::string> &clientAllowedResources,
  bool allowInsecureHttp = false
);

/// Resolve the issued single-target access token audience for authorization_code,
/// device_code, and refresh_token grants using the three-state approvedResources
/// model:
/// - nullopt: legacy pre-R2 grant (omitted -> clientId; explicit resource rejected
///   by default unless allowLegacyUnboundResourceRebind == true)
/// - empty vector: post-R2 grant with no approved resource (omitted -> clientId;
///   explicit resource ALWAYS rejected with invalid_target)
/// - non-empty vector: post-R2 bound grant (explicit must be in approved set AND
///   client allowlist; omitted inherits unique target if size==1, or fails if size>1).
AudienceResolutionResult resolveIssuedAccessTokenAudience(
  const std::string &clientId,
  const std::optional<std::vector<std::string>> &approvedResources,
  const std::vector<std::string> &clientAllowedResources,
  const std::optional<std::string> &requestedResource,
  bool allowLegacyUnboundResourceRebind = false,
  bool allowInsecureHttp = false
);

/// Resolve the issued single-target access token audience for client_credentials.
AudienceResolutionResult resolveClientCredentialsAudience(
  const std::string &clientId,
  const std::vector<std::string> &clientAllowedResources,
  const std::optional<std::string> &requestedResource,
  bool allowInsecureHttp = false
);

/// Repository-level rotation invariant check: verify that a newly rotated
/// access token's audience is consistent with the refresh token's approved
/// resource binding.
bool isRefreshAccessAudienceAllowed(
  const std::string &accessAudience,
  const std::string &clientId,
  const std::optional<std::vector<std::string>> &approvedResources
);

/// Serialize a list of normalized resource indicators as a compact JSON array.
std::string serializeResourceListJson(const std::vector<std::string> &resources);

/// Parse a JSON array of strings into a resource list. Returns std::nullopt on
/// malformed JSON or non-string elements.
std::optional<std::vector<std::string>> parseResourceListJson(std::string_view jsonText);

}  // namespace fulla::oauth2::protocol
