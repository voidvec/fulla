#include <fulla/oauth2/protocol/ResourceIndicator.h>

#include <json/json.h>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace fulla::oauth2::protocol
{

namespace
{

char toLowerAscii(char c) noexcept
{
    if (c >= 'A' && c <= 'Z')
        return static_cast<char>(c + ('a' - 'A'));
    return c;
}

std::string lowerAscii(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (char c : sv)
        out.push_back(toLowerAscii(c));
    return out;
}

bool isDangerousScheme(std::string_view schemeLower) noexcept
{
    return schemeLower == "javascript" || schemeLower == "data" || schemeLower == "file" ||
           schemeLower == "vbscript" || schemeLower == "blob";
}

bool isLoopbackHost(std::string_view hostLower) noexcept
{
    return hostLower == "localhost" || hostLower == "127.0.0.1" || hostLower == "[::1]" ||
           hostLower == "::1";
}

bool hasDotPathSegment(std::string_view path) noexcept
{
    std::size_t pos = 0;
    while (pos < path.size())
    {
        if (path[pos] == '/')
        {
            ++pos;
            continue;
        }
        const std::size_t next = path.find('/', pos);
        const std::string_view seg =
          (next == std::string_view::npos) ? path.substr(pos) : path.substr(pos, next - pos);
        if (seg == "." || seg == "..")
            return true;
        if (next == std::string_view::npos)
            break;
        pos = next + 1;
    }
    return false;
}

bool parseValidPort(std::string_view portStr, int &outPort) noexcept
{
    if (portStr.empty() || portStr.size() > 5)
        return false;
    int value = 0;
    for (char c : portStr)
    {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    if (value < 1 || value > 65535)
        return false;
    outPort = value;
    return true;
}

}  // namespace

ResourceValidationResult validateAndNormalizeResourceIndicator(
  std::string_view raw,
  bool allowInsecureHttp
)
{
    if (raw.empty())
        return {false, "", "resource must not be empty"};

    if (raw.size() > kMaxResourceIndicatorLength)
        return {false, "", "resource exceeds maximum length of 255 characters"};

    for (char c : raw)
    {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7F)
            return {false, "", "resource must not contain control characters"};
    }

    const std::size_t colon = raw.find(':');
    if (colon == std::string_view::npos || colon == 0)
        return {false, "", "resource must be an absolute URI with a scheme"};

    const std::string_view scheme = raw.substr(0, colon);
    if (!std::isalpha(static_cast<unsigned char>(scheme[0])))
        return {false, "", "resource must be an absolute URI with a scheme"};

    for (char c : scheme)
    {
        const auto uc = static_cast<unsigned char>(c);
        if (!std::isalpha(uc) && !std::isdigit(uc) && c != '+' && c != '-' && c != '.')
            return {false, "", "resource scheme contains invalid characters"};
    }

    if (raw.find('#') != std::string_view::npos)
        return {false, "", "resource must not contain a fragment"};

    if (raw.find_first_of(" \t\r\n") != std::string_view::npos)
        return {false, "", "resource must not contain whitespace"};

    const std::string schemeLower = lowerAscii(scheme);
    if (isDangerousScheme(schemeLower))
        return {false, "", "resource URI scheme is not permitted"};

    const std::string_view rest = raw.substr(colon + 1);
    if (rest.empty())
        return {false, "", "resource must be a complete absolute URI"};

    if (schemeLower == "http" || schemeLower == "https")
    {
        if (rest.size() < 3 || rest.substr(0, 2) != "//")
            return {false, "", "http/https resource must include an authority host"};

        const std::string_view afterSlashes = rest.substr(2);
        const std::size_t delim = afterSlashes.find_first_of("/?");
        const std::string_view authority =
          (delim == std::string_view::npos) ? afterSlashes : afterSlashes.substr(0, delim);
        const std::string_view pathAndQuery =
          (delim == std::string_view::npos) ? std::string_view{} : afterSlashes.substr(delim);

        if (authority.empty())
            return {false, "", "http/https resource must include a non-empty host"};
        if (authority.find('@') != std::string_view::npos)
            return {false, "", "resource must not contain userinfo"};

        std::string_view hostPart;
        std::string_view portPart;
        if (authority.front() == '[')
        {
            const std::size_t closeBracket = authority.find(']');
            if (closeBracket == std::string_view::npos || closeBracket == 1)
                return {false, "", "resource contains malformed IPv6 host"};
            hostPart = authority.substr(0, closeBracket + 1);
            const std::string_view trailing = authority.substr(closeBracket + 1);
            if (!trailing.empty())
            {
                if (trailing.front() != ':')
                    return {false, "", "resource contains malformed host authority"};
                portPart = trailing.substr(1);
            }
        }
        else
        {
            const std::size_t portColon = authority.find(':');
            if (portColon != std::string_view::npos)
            {
                hostPart = authority.substr(0, portColon);
                portPart = authority.substr(portColon + 1);
                if (portPart.find(':') != std::string_view::npos)
                    return {false, "", "resource contains malformed host port"};
            }
            else
            {
                hostPart = authority;
            }
        }

        if (hostPart.empty())
            return {false, "", "http/https resource must include a non-empty host"};

        int portNum = 0;
        if (!portPart.empty() && !parseValidPort(portPart, portNum))
            return {false, "", "resource contains an invalid port"};

        const std::string hostLower = lowerAscii(hostPart);
        if (schemeLower == "http" && !allowInsecureHttp && !isLoopbackHost(hostLower))
            return {false, "", "http resource indicator is only allowed for loopback hosts"};

        const std::size_t queryPos = pathAndQuery.find('?');
        const std::string_view pathOnly =
          (queryPos == std::string_view::npos) ? pathAndQuery : pathAndQuery.substr(0, queryPos);
        if (hasDotPathSegment(pathOnly))
            return {false, "", "resource path must not contain relative dot segments"};

        std::string normalized;
        normalized.reserve(raw.size());
        normalized += schemeLower;
        normalized += "://";
        normalized += hostLower;
        const bool isDefaultPort = (schemeLower == "https" && portNum == 443) ||
                                   (schemeLower == "http" && portNum == 80);
        if (portNum > 0 && !isDefaultPort)
        {
            normalized.push_back(':');
            normalized += std::to_string(portNum);
        }
        normalized.append(pathAndQuery.data(), pathAndQuery.size());

        if (normalized.size() > kMaxResourceIndicatorLength)
            return {false, "", "resource exceeds maximum length of 255 characters"};

        return {true, std::move(normalized), ""};
    }

    std::string normalized;
    normalized.reserve(raw.size());
    normalized += schemeLower;
    normalized.push_back(':');
    normalized.append(rest.data(), rest.size());
    return {true, std::move(normalized), ""};
}

CanonicalResourcesResult canonicalizeResourceIndicators(
  const std::vector<std::string> &rawResources,
  bool allowInsecureHttp
)
{
    if (rawResources.size() > kMaxResourceIndicatorCount)
        return {false, {}, "too many resource indicators (maximum 8)"};

    CanonicalResourcesResult out;
    out.resources.reserve(rawResources.size());
    for (const auto &raw : rawResources)
    {
        auto v = validateAndNormalizeResourceIndicator(raw, allowInsecureHttp);
        if (!v.ok)
            return {false, {}, std::move(v.error)};
        out.resources.push_back(std::move(v.normalized));
    }
    std::sort(out.resources.begin(), out.resources.end());
    out.resources.erase(std::unique(out.resources.begin(), out.resources.end()), out.resources.end());
    out.ok = true;
    return out;
}

bool isResourceAllowedForClient(
  const std::string &normalizedResource,
  const std::vector<std::string> &clientAllowedResources,
  bool allowInsecureHttp
)
{
    if (clientAllowedResources.empty())
        return true;

    for (const auto &entry : clientAllowedResources)
    {
        if (entry == normalizedResource)
            return true;
        auto v = validateAndNormalizeResourceIndicator(entry, allowInsecureHttp);
        if (v.ok && v.normalized == normalizedResource)
            return true;
    }
    return false;
}

AudienceResolutionResult resolveIssuedAccessTokenAudience(
  const std::string &clientId,
  const std::optional<std::vector<std::string>> &approvedResources,
  const std::vector<std::string> &clientAllowedResources,
  const std::optional<std::string> &requestedResource,
  bool allowLegacyUnboundResourceRebind,
  bool allowInsecureHttp
)
{
    if (requestedResource.has_value())
    {
        auto v = validateAndNormalizeResourceIndicator(*requestedResource, allowInsecureHttp);
        if (!v.ok)
            return {false, "", std::move(v.error)};

        if (!isResourceAllowedForClient(v.normalized, clientAllowedResources, allowInsecureHttp))
            return {false, "", "requested resource is not allowed for this client"};

        if (!approvedResources.has_value())
        {
            if (allowLegacyUnboundResourceRebind)
                return {true, std::move(v.normalized), ""};
            return {false, "", "requested resource was not approved during authorization"};
        }

        if (approvedResources->empty())
            return {false, "", "requested resource was not approved during authorization"};

        const bool approved =
          std::find(approvedResources->begin(), approvedResources->end(), v.normalized) !=
          approvedResources->end();
        if (!approved)
            return {false, "", "requested resource is not in the approved resource set"};

        return {true, std::move(v.normalized), ""};
    }

    // Omitted resource parameter at token/refresh time.
    if (!approvedResources.has_value() || approvedResources->empty())
        return {true, clientId, ""};

    if (approvedResources->size() > 1)
    {
        return {
          false,
          "",
          "multiple resources were approved during authorization; specify a single target resource"
        };
    }

    const std::string &singleTarget = (*approvedResources)[0];
    if (!isResourceAllowedForClient(singleTarget, clientAllowedResources, allowInsecureHttp))
        return {false, "", "approved resource is no longer allowed for this client"};

    return {true, singleTarget, ""};
}

AudienceResolutionResult resolveClientCredentialsAudience(
  const std::string &clientId,
  const std::vector<std::string> &clientAllowedResources,
  const std::optional<std::string> &requestedResource,
  bool allowInsecureHttp
)
{
    if (requestedResource.has_value())
    {
        auto v = validateAndNormalizeResourceIndicator(*requestedResource, allowInsecureHttp);
        if (!v.ok)
            return {false, "", std::move(v.error)};
        if (!isResourceAllowedForClient(v.normalized, clientAllowedResources, allowInsecureHttp))
            return {false, "", "requested resource is not allowed for this client"};
        return {true, std::move(v.normalized), ""};
    }

    if (clientAllowedResources.empty())
        return {true, clientId, ""};

    auto canon = canonicalizeResourceIndicators(clientAllowedResources, allowInsecureHttp);
    if (!canon.ok || canon.resources.empty())
        return {false, "", "client allowed_resources configuration is invalid"};

    if (canon.resources.size() == 1)
        return {true, canon.resources[0], ""};

    return {
      false,
      "",
      "multiple allowed_resources are configured for this client; specify a single target resource"
    };
}

bool isRefreshAccessAudienceAllowed(
  const std::string &accessAudience,
  const std::string &clientId,
  const std::optional<std::vector<std::string>> &approvedResources
)
{
    if (!approvedResources.has_value())
    {
        // Legacy pre-R2 refresh token (NULL column): accept unbound (empty) audience
        // from low-level repository callers, clientId default, or a valid absolute
        // URI when TokenService explicitly allowed legacy rebind.
        if (accessAudience.empty() || accessAudience == clientId)
            return true;
        return validateAndNormalizeResourceIndicator(accessAudience, /*allowInsecureHttp=*/true).ok;
    }

    if (approvedResources->empty())
    {
        // Post-R2 grant with no approved resources ('[]'): only unbound (empty)
        // or clientId default.
        return accessAudience.empty() || accessAudience == clientId;
    }

    // Post-R2 resource-bound grant: audience MUST be non-empty and one of the
    // approved targets (fail-closed: never mint an unbound token from a bound RT).
    if (accessAudience.empty())
        return false;

    return std::find(approvedResources->begin(), approvedResources->end(), accessAudience) !=
           approvedResources->end();
}

std::string serializeResourceListJson(const std::vector<std::string> &resources)
{
    Json::Value arr(Json::arrayValue);
    for (const auto &r : resources)
        arr.append(r);
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, arr);
}

std::optional<std::vector<std::string>> parseResourceListJson(std::string_view jsonText)
{
    if (jsonText.empty())
        return std::nullopt;
    Json::Value root;
    Json::CharReaderBuilder reader;
    std::string errs;
    std::istringstream ss(std::string(jsonText.data(), jsonText.size()));
    if (!Json::parseFromStream(reader, ss, &root, &errs) || !root.isArray())
        return std::nullopt;
    std::vector<std::string> out;
    out.reserve(root.size());
    for (const auto &item : root)
    {
        if (!item.isString())
            return std::nullopt;
        out.push_back(item.asString());
    }
    return out;
}

}  // namespace fulla::oauth2::protocol
