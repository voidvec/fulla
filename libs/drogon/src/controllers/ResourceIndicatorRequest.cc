#include "ResourceIndicatorRequest.h"

#include <fulla/oauth2/protocol/ResourceIndicator.h>

#include <algorithm>

namespace fulla::drogon::controllers::detail
{

namespace
{

int hexDigit(char ch) noexcept
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

bool decodeFormByte(std::string_view input, std::size_t &at, char &ch) noexcept
{
    ch = input[at];
    if (ch == '+')
    {
        ch = ' ';
        return true;
    }
    if (ch == '%')
    {
        if (input.size() - at < 3)
            return false;
        const int hi = hexDigit(input[at + 1]);
        const int lo = hexDigit(input[at + 2]);
        if (hi < 0 || lo < 0)
            return false;
        ch = static_cast<char>(hi * 16 + lo);
        at += 2;
    }
    return true;
}

bool isResourceKey(std::string_view key, bool &malformedKey) noexcept
{
    constexpr std::string_view expected = "resource";
    std::size_t decoded = 0;
    for (std::size_t i = 0; i < key.size(); ++i)
    {
        char ch = 0;
        if (!decodeFormByte(key, i, ch))
        {
            malformedKey = true;
            return false;
        }
        if (decoded == expected.size() || ch != expected[decoded])
            return false;
        ++decoded;
    }
    return decoded == expected.size();
}

bool isFormUrlEncodedMediaType(std::string_view value) noexcept
{
    value = value.substr(0, value.find(';'));
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
        value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
        value.remove_suffix(1);
    constexpr std::string_view form = "application/x-www-form-urlencoded";
    if (value.size() != form.size())
        return false;
    for (std::size_t i = 0; i < form.size(); ++i)
    {
        const char ch = value[i];
        const char lower = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
        if (lower != form[i])
            return false;
    }
    return true;
}

void scanResources(
  std::string_view input,
  bool allowInsecureHttp,
  ParsedResourceIndicatorRequest &result
)
{
    std::size_t rawCount = 0;
    while (!input.empty())
    {
        const std::size_t amp = input.find('&');
        const std::string_view field = input.substr(0, amp);
        const std::size_t eq = field.find('=');
        bool malformedKey = false;
        if (isResourceKey(field.substr(0, eq), malformedKey))
        {
            result.present = true;
            ++rawCount;
            if (rawCount > fulla::oauth2::protocol::kMaxResourceIndicatorCount)
            {
                result.invalidTarget = true;
                result.errorDescription = "too many resource indicators (maximum 8)";
                result.resources.clear();
                return;
            }
            const std::string_view rawVal =
              (eq == std::string_view::npos) ? std::string_view{} : field.substr(eq + 1);
            std::string decoded;
            decoded.reserve(std::min<std::size_t>(
              rawVal.size(), fulla::oauth2::protocol::kMaxResourceIndicatorLength
            ));
            for (std::size_t i = 0; i < rawVal.size(); ++i)
            {
                char ch = 0;
                if (!decodeFormByte(rawVal, i, ch))
                {
                    result.invalidRequest = true;
                    result.errorDescription = "malformed percent-encoding in resource parameter";
                    result.resources.clear();
                    return;
                }
                if (decoded.size() >= fulla::oauth2::protocol::kMaxResourceIndicatorLength)
                {
                    result.invalidTarget = true;
                    result.errorDescription = "resource exceeds maximum length of 255 characters";
                    result.resources.clear();
                    return;
                }
                decoded.push_back(ch);
            }
            auto validated =
              fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
                decoded, allowInsecureHttp
              );
            if (!validated.ok)
            {
                result.invalidTarget = true;
                result.errorDescription = std::move(validated.error);
                result.resources.clear();
                return;
            }
            result.resources.push_back(std::move(validated.normalized));
        }
        else if (malformedKey)
        {
            // Ignore malformed unrelated keys; only resource decoding errors abort.
        }

        if (amp == std::string_view::npos)
            break;
        input.remove_prefix(amp + 1);
    }

    std::sort(result.resources.begin(), result.resources.end());
    result.resources.erase(
      std::unique(result.resources.begin(), result.resources.end()), result.resources.end()
    );
}

}  // namespace

bool queryHasResourceParameter(std::string_view query)
{
    while (!query.empty())
    {
        const std::size_t amp = query.find('&');
        const std::string_view field = query.substr(0, amp);
        const std::size_t eq = field.find('=');
        bool malformedKey = false;
        if (isResourceKey(field.substr(0, eq), malformedKey))
            return true;
        if (amp == std::string_view::npos)
            break;
        query.remove_prefix(amp + 1);
    }
    return false;
}

ParsedResourceIndicatorRequest parseAuthorizeResourceIndicators(
  std::string_view query,
  bool allowInsecureHttp
)
{
    ParsedResourceIndicatorRequest result;
    scanResources(query, allowInsecureHttp, result);
    return result;
}

ParsedResourceIndicatorRequest parseFormResourceIndicators(
  std::string_view query,
  std::string_view body,
  std::string_view contentType,
  bool allowInsecureHttp
)
{
    ParsedResourceIndicatorRequest result;
    // Decision 1A (RFC 6749 §3.2 / RFC 8707 / RFC 9126 §2.1 / RFC 8628 §3.1):
    // POST protocol endpoints must not accept resource parameters in the URL query.
    if (queryHasResourceParameter(query))
    {
        result.invalidRequest = true;
        result.errorDescription =
          "resource parameter must be sent in the request body, not the query string";
        return result;
    }
    if (!body.empty() && !isFormUrlEncodedMediaType(contentType))
    {
        result.invalidRequest = true;
        result.errorDescription =
          "POST request body must use application/x-www-form-urlencoded";
        return result;
    }
    scanResources(body, allowInsecureHttp, result);
    return result;
}

}  // namespace fulla::drogon::controllers::detail
