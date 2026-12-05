#include <fulla/oauth2/protocol/RefreshScope.h>

#include <array>
#include <cstddef>

namespace fulla::oauth2::protocol
{
namespace
{
using Tokens = std::array<std::string_view, 128>;

bool parse(std::string_view scope, Tokens &tokens, std::size_t &count) noexcept
{
    count = 0;
    if (scope.empty() || scope.size() > 256)
        return false;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= scope.size(); ++i)
    {
        if (i == scope.size() || scope[i] == ' ')
        {
            if (i == start || count == tokens.size())
                return false;
            const auto token = scope.substr(start, i - start);
            // Insertion sort also deduplicates without allocating.
            std::size_t at = 0;
            while (at < count && tokens[at] < token)
                ++at;
            if (at == count || tokens[at] != token)
            {
                for (std::size_t j = count; j > at; --j)
                    tokens[j] = tokens[j - 1];
                tokens[at] = token;
                ++count;
            }
            start = i + 1;
            continue;
        }
        const auto ch = static_cast<unsigned char>(scope[i]);
        if (!(ch == 0x21 || (ch >= 0x23 && ch <= 0x5b) || (ch >= 0x5d && ch <= 0x7e)))
            return false;
    }
    return true;
}
}  // namespace

std::optional<std::string> canonicalizeRefreshScope(std::string_view scope)
{
    Tokens tokens{};
    std::size_t count = 0;
    if (!parse(scope, tokens, count))
        return std::nullopt;
    std::string result;
    result.reserve(scope.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        if (i != 0)
            result += ' ';
        result.append(tokens[i].data(), tokens[i].size());
    }
    return result;
}

bool isRefreshAccessScopeAllowed(std::string_view candidate, std::string_view grant) noexcept
{
    if (candidate == grant)
        return true;
    Tokens tokens{};
    std::size_t count = 0;
    if (!parse(candidate, tokens, count))
        return false;
    std::array<bool, 128> matched{};
    std::size_t remaining = count;
    std::size_t start = 0;
    while (start < grant.size())
    {
        const auto end = grant.find(' ', start);
        const auto token = grant.substr(start, end == std::string_view::npos ? end : end - start);
        std::size_t lo = 0;
        std::size_t hi = count;
        while (lo < hi)
        {
            const auto mid = lo + (hi - lo) / 2;
            if (tokens[mid] < token)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < count && tokens[lo] == token && !matched[lo])
        {
            matched[lo] = true;
            if (--remaining == 0)
                return true;
        }
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    return false;
}
}  // namespace fulla::oauth2::protocol
