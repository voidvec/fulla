#pragma once

#include <fulla/common/observability/TraceContext.h>
#include <fulla/common/ports/ILogger.h>
#include <json/json.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fulla::common::observability
{

enum class LogFormat
{
    Text,
    Json
};

inline LogFormat parseLogFormat(std::string_view raw)
{
    if (raw == "json" || raw == "JSON")
        return LogFormat::Json;
    return LogFormat::Text;
}

inline const char *logLevelToString(fulla::common::ports::LogLevel level)
{
    switch (level)
    {
        case fulla::common::ports::LogLevel::Trace: return "TRACE";
        case fulla::common::ports::LogLevel::Debug: return "DEBUG";
        case fulla::common::ports::LogLevel::Info: return "INFO";
        case fulla::common::ports::LogLevel::Warn: return "WARN";
        case fulla::common::ports::LogLevel::Error: return "ERROR";
        case fulla::common::ports::LogLevel::Fatal: return "FATAL";
    }
    return "INFO";
}

/**
 * @brief Redact secrets (Bearer tokens, passwords, client_secret, refresh/access
 * tokens, PEM private keys) and cap message length to prevent secret leakage or
 * log flooding (P3-7 O3).
 */
std::string sanitizeLogMessage(std::string_view raw, size_t maxBytes = 4096);

/**
 * @brief Format a single-line structured JSON application log entry carrying
 * trusted correlation fields (`timestamp`, `level`, `component`, `message`,
 * `request_id`, `trace_id`, `span_id`) separately from sanitized message text.
 */
std::string formatStructuredLogJson(
  fulla::common::ports::LogLevel level,
  std::string_view component,
  std::string_view message,
  const RequestContext *ctx = nullptr,
  const std::vector<std::pair<std::string, std::string>> &extraFields = {}
);

}  // namespace fulla::common::observability
