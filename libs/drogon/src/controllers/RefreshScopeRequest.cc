#include "RefreshScopeRequest.h"

namespace fulla::drogon::controllers::detail
{
namespace
{
int hex(char ch) noexcept
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

bool decodeByte(std::string_view input, std::size_t &at, char &ch) noexcept
{
    ch = input[at];
    if (ch == '+')
        ch = ' ';
    else if (ch == '%')
    {
        if (input.size() - at < 3)
            return false;
        const int high = hex(input[at + 1]);
        const int low = hex(input[at + 2]);
        if (high < 0 || low < 0)
            return false;
        ch = static_cast<char>(high * 16 + low);
        at += 2;
    }
    return true;
}

bool scopeKey(std::string_view key) noexcept
{
    constexpr std::string_view expected = "scope";
    std::size_t decoded = 0;
    for (std::size_t i = 0; i < key.size(); ++i)
    {
        char ch = 0;
        if (!decodeByte(key, i, ch) || decoded == expected.size() || ch != expected[decoded])
            return false;
        ++decoded;
    }
    return decoded == expected.size();
}

bool formMediaType(std::string_view value) noexcept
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
        const auto ch = value[i];
        const auto lower = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
        if (lower != form[i])
            return false;
    }
    return true;
}

void scan(std::string_view input, ParsedRefreshScope &result, bool &seen)
{
    while (!input.empty())
    {
        const auto end = input.find('&');
        const auto field = input.substr(0, end);
        const auto equal = field.find('=');
        if (scopeKey(field.substr(0, equal)))
        {
            if (seen)
            {
                result.invalidRequest = true;
                return;
            }
            seen = true;
            const auto value =
              equal == std::string_view::npos ? std::string_view{} : field.substr(equal + 1);
            for (std::size_t i = 0; i < value.size(); ++i)
            {
                char ch = 0;
                if (!decodeByte(value, i, ch))
                {
                    result.invalidRequest = true;
                    return;
                }
                if (result.scope.value.size() < 256 && !result.scope.exceedsSizeLimit)
                    result.scope.value += ch;
                else
                    result.scope.exceedsSizeLimit = true;
            }
        }
        if (end == std::string_view::npos)
            break;
        input.remove_prefix(end + 1);
    }
}
}  // namespace

ParsedRefreshScope parseRefreshScopeRequest(
  std::string_view query,
  std::string_view body,
  std::string_view contentType
)
{
    ParsedRefreshScope result;
    if (!body.empty() && !formMediaType(contentType))
    {
        result.invalidRequest = true;
        return result;
    }
    bool seen = false;
    scan(query, result, seen);
    if (result.invalidRequest)
        return result;
    scan(body, result, seen);
    return result;
}
}  // namespace fulla::drogon::controllers::detail
