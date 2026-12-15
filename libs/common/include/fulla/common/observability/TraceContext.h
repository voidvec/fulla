#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace fulla::common::observability
{

struct TraceContext
{
    std::string traceId;       // 32 lowercase hex chars (16 bytes)
    std::string spanId;        // 16 lowercase hex chars (8 bytes)
    std::string parentSpanId;  // optional 16 lowercase hex chars
    uint8_t traceFlags = 0;    // bit 0 = sampled
    bool sampled = false;

    bool isValid() const { return traceId.size() == 32 && spanId.size() == 16; }
};

struct RequestContext
{
    std::string requestId;
    TraceContext trace;
};

inline bool isLowerHexString(std::string_view sv)
{
    for (unsigned char c : sv)
    {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok)
            return false;
    }
    return true;
}

inline bool isAllZeroHex(std::string_view sv)
{
    for (char c : sv)
    {
        if (c != '0')
            return false;
    }
    return true;
}

/**
 * @brief Strictly parse a W3C Trace Context `traceparent` header:
 *   `00-<32-hex-trace-id>-<16-hex-parent-id>-<2-hex-flags>` (55 bytes exact).
 * Rejects malformed length, unsupported version "ff", uppercase/non-hex chars,
 * and all-zero trace_id or parent_id. Never throws.
 */
inline std::optional<TraceContext> parseTraceparent(std::string_view raw)
{
    // Strip optional leading/trailing ASCII whitespace (bounded).
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
        raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
        raw.remove_suffix(1);

    if (raw.size() != 55)
        return std::nullopt;
    if (raw[2] != '-' || raw[35] != '-' || raw[52] != '-')
        return std::nullopt;

    const std::string_view version = raw.substr(0, 2);
    const std::string_view traceId = raw.substr(3, 32);
    const std::string_view parentId = raw.substr(36, 16);
    const std::string_view flagsHex = raw.substr(53, 2);

    if (version != "00")
        return std::nullopt;
    if (!isLowerHexString(traceId) || !isLowerHexString(parentId) || !isLowerHexString(flagsHex))
        return std::nullopt;
    if (isAllZeroHex(traceId) || isAllZeroHex(parentId))
        return std::nullopt;

    auto hexNibble = [](char c) -> uint8_t {
        return static_cast<uint8_t>((c >= '0' && c <= '9') ? (c - '0') : (10 + (c - 'a')));
    };
    const uint8_t flags =
      static_cast<uint8_t>((hexNibble(flagsHex[0]) << 4) | hexNibble(flagsHex[1]));

    TraceContext ctx;
    ctx.traceId = std::string(traceId);
    ctx.parentSpanId = std::string(parentId);
    ctx.traceFlags = flags;
    ctx.sampled = (flags & 0x01u) != 0;
    return ctx;
}

inline std::string formatTraceparent(const TraceContext &ctx)
{
    if (!ctx.isValid())
        return {};
    static constexpr char kHex[] = "0123456789abcdef";
    const uint8_t flags = ctx.sampled ? static_cast<uint8_t>(ctx.traceFlags | 0x01u)
                                      : static_cast<uint8_t>(ctx.traceFlags & ~0x01u);
    std::string out;
    out.reserve(55);
    out += "00-";
    out += ctx.traceId;
    out += '-';
    out += ctx.spanId;
    out += '-';
    out.push_back(kHex[(flags >> 4) & 0x0Fu]);
    out.push_back(kHex[flags & 0x0Fu]);
    return out;
}

/**
 * @brief Normalize an HTTP request path into a low-cardinality route template
 * for span names and `http.route` attributes: strips query strings, replaces
 * numeric IDs, UUIDs, and long opaque tokens (>= 24 chars) with `:id`, and
 * caps total length to 128 bytes.
 */
inline std::string normalizeHttpRouteTemplate(std::string_view rawPath)
{
    const size_t qPos = rawPath.find('?');
    if (qPos != std::string_view::npos)
        rawPath = rawPath.substr(0, qPos);
    if (rawPath.empty())
        return "/";

    auto isDynamicSegment = [](std::string_view seg) -> bool {
        if (seg.empty())
            return false;
        // Pure integer segment.
        bool allDigits = true;
        for (unsigned char c : seg)
        {
            if (c < '0' || c > '9')
            {
                allDigits = false;
                break;
            }
        }
        if (allDigits)
            return true;
        // Canonical 36-char UUID (8-4-4-4-12).
        if (seg.size() == 36 && seg[8] == '-' && seg[13] == '-' && seg[18] == '-' && seg[23] == '-')
        {
            bool hexOk = true;
            for (size_t i = 0; i < 36; ++i)
            {
                if (i == 8 || i == 13 || i == 18 || i == 23)
                    continue;
                const unsigned char c = static_cast<unsigned char>(seg[i]);
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                {
                    hexOk = false;
                    break;
                }
            }
            if (hexOk)
                return true;
        }
        // Long opaque identifiers (tokens, hashes, base64url handles).
        if (seg.size() >= 24 && seg.find('.') == std::string_view::npos &&
            seg.find("openid-configuration") == std::string_view::npos &&
            seg.find("oauth-authorization-server") == std::string_view::npos)
        {
            return true;
        }
        return false;
    };

    std::string out;
    out.reserve((rawPath.size() < 128 ? rawPath.size() : 128));
    size_t i = 0;
    while (i < rawPath.size())
    {
        if (rawPath[i] == '/')
        {
            if (out.empty() || out.back() != '/')
                out.push_back('/');
            ++i;
            continue;
        }
        const size_t nextSlash = rawPath.find('/', i);
        const std::string_view seg =
          (nextSlash == std::string_view::npos) ? rawPath.substr(i) : rawPath.substr(i, nextSlash - i);
        if (isDynamicSegment(seg))
            out += ":id";
        else
            out.append(seg.data(), seg.size());
        if (out.size() >= 128)
        {
            out.resize(128);
            break;
        }
        if (nextSlash == std::string_view::npos)
            break;
        i = nextSlash;
    }
    if (out.empty())
        return "/";
    return out;
}

}  // namespace fulla::common::observability
