#include <fulla/common/observability/StructuredLogger.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace fulla::common::observability
{

namespace
{

std::string formatUtcIso8601Now()
{
    const auto now = std::chrono::system_clock::now();
    const auto secs = std::chrono::time_point_cast<std::chrono::seconds>(now);
    const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - secs).count();
    const std::time_t tt = std::chrono::system_clock::to_time_t(secs);
    std::tm utcTm{};
#ifdef _WIN32
    gmtime_s(&utcTm, &tt);
#else
    gmtime_r(&tt, &utcTm);
#endif
    const unsigned msClamped =
      (ms >= 0 && ms < 1000) ? static_cast<unsigned>(ms) : 0u;
    char dateBuf[32];
    const size_t dateLen = std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%dT%H:%M:%S", &utcTm);
    char msBuf[16];
    std::snprintf(msBuf, sizeof(msBuf), ".%03uZ", msClamped);
    std::string out(dateBuf, dateLen);
    out.append(msBuf);
    return out;
}

void redactPrefixToken(std::string &text, std::string_view marker)
{
    size_t pos = 0;
    while ((pos = text.find(marker, pos)) != std::string::npos)
    {
        const size_t valStart = pos + marker.size();
        size_t valEnd = valStart;
        while (valEnd < text.size())
        {
            const char c = text[valEnd];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '&' || c == '"' ||
                c == '\'' || c == ',' || c == ';' || c == '}' || c == ')')
            {
                break;
            }
            ++valEnd;
        }
        if (valEnd > valStart)
        {
            text.replace(valStart, valEnd - valStart, "[REDACTED]");
            pos = valStart + 10;
        }
        else
        {
            pos = valStart;
        }
    }
}

}  // namespace

std::string sanitizeLogMessage(std::string_view raw, size_t maxBytes)
{
    std::string out(raw.substr(0, (std::min)(raw.size(), maxBytes)));

    // Redact PEM private key blocks first.
    size_t pemPos = 0;
    while ((pemPos = out.find("-----BEGIN ", pemPos)) != std::string::npos)
    {
        const size_t keyMarker = out.find("PRIVATE KEY-----", pemPos);
        if (keyMarker != std::string::npos && keyMarker - pemPos < 48)
        {
            const size_t endMarker = out.find("-----END ", keyMarker);
            size_t endPos = out.size();
            if (endMarker != std::string::npos)
            {
                const size_t closeDashes = out.find("-----", endMarker + 9);
                if (closeDashes != std::string::npos)
                    endPos = closeDashes + 5;
            }
            out.replace(pemPos, endPos - pemPos, "[REDACTED_PEM]");
            pemPos += 14;
        }
        else
        {
            pemPos += 11;
        }
    }

    // Redact common secret key=value / Bearer token patterns.
    for (const std::string_view marker : {
           std::string_view("Bearer "),
           std::string_view("bearer "),
           std::string_view("password="),
           std::string_view("passwd="),
           std::string_view("client_secret="),
           std::string_view("refresh_token="),
           std::string_view("access_token="),
           std::string_view("secret_id="),
           std::string_view("X-Vault-Token: "),
           std::string_view("\"password\":\""),
           std::string_view("\"client_secret\":\""),
           std::string_view("\"refresh_token\":\""),
           std::string_view("\"access_token\":\"")
         })
    {
        redactPrefixToken(out, marker);
    }

    // Strip raw newlines to preserve single-line JSON/log framing.
    for (char &c : out)
    {
        if (c == '\r' || c == '\n')
            c = ' ';
    }

    if (raw.size() > maxBytes)
        out += "...[truncated]";
    return out;
}

std::string formatStructuredLogJson(
  fulla::common::ports::LogLevel level,
  std::string_view component,
  std::string_view message,
  const RequestContext *ctx,
  const std::vector<std::pair<std::string, std::string>> &extraFields
)
{
    Json::Value root(Json::objectValue);
    root["timestamp"] = formatUtcIso8601Now();
    root["level"] = logLevelToString(level);
    root["component"] = std::string(component.empty() ? "fulla" : component);
    root["message"] = sanitizeLogMessage(message);

    if (ctx)
    {
        if (!ctx->requestId.empty())
            root["request_id"] = ctx->requestId;
        if (!ctx->trace.traceId.empty())
            root["trace_id"] = ctx->trace.traceId;
        if (!ctx->trace.spanId.empty())
            root["span_id"] = ctx->trace.spanId;
    }

    for (const auto &[k, v] : extraFields)
    {
        if (k.empty())
            continue;
        // Never allow extra fields to overwrite trusted envelope keys.
        if (k == "timestamp" || k == "level" || k == "component" || k == "message" ||
            k == "request_id" || k == "trace_id" || k == "span_id")
            continue;
        root[k] = sanitizeLogMessage(v, 512);
    }

    Json::StreamWriterBuilder sw;
    sw["indentation"] = "";
    return Json::writeString(sw, root);
}

}  // namespace fulla::common::observability
