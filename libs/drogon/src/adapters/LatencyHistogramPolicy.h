#pragma once

#include <array>
#include <cmath>
#include <string_view>

namespace fulla::drogon::adapters::detail
{

inline constexpr char kLatencyHistogramName[] = "oauth2_latency_seconds";
inline constexpr std::array<std::string_view, 5> kLatencyOperations{
  "authorize", "login", "token", "introspect", "revoke"
};
inline constexpr std::array<std::string_view, 4> kLatencyStorages{
  "memory", "postgres", "redis", "unknown"
};
inline constexpr std::array<std::string_view, 5> kLatencyStatusClasses{
  "2xx", "3xx", "4xx", "5xx", "na"
};
inline constexpr std::array<double, 12> kLatencyBuckets{
  0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0
};

// Reserve the emitted sample names as well as the collector's base name.
inline constexpr bool isReservedLatencyFamily(std::string_view name) noexcept
{
    return name == kLatencyHistogramName || name == "oauth2_latency_seconds_bucket" ||
           name == "oauth2_latency_seconds_sum" || name == "oauth2_latency_seconds_count";
}

inline constexpr std::string_view latencyStatusClassForHttpCode(int statusCode) noexcept
{
    if (statusCode >= 200 && statusCode < 300)
        return "2xx";
    if (statusCode >= 300 && statusCode < 400)
        return "3xx";
    if (statusCode >= 400 && statusCode < 500)
        return "4xx";
    return "5xx";
}

template <std::size_t N>
inline constexpr bool containsLatencyLabel(
  const std::array<std::string_view, N> &values,
  std::string_view value
) noexcept
{
    for (const auto allowed : values)
    {
        if (allowed == value)
            return true;
    }
    return false;
}

// Unknown labels are rejected, never implicitly collapsed into "unknown".
inline bool isValidLatencySample(
  std::string_view name,
  std::string_view operation,
  std::string_view storage,
  std::string_view statusClass,
  double seconds
) noexcept
{
    return name == kLatencyHistogramName && containsLatencyLabel(kLatencyOperations, operation) &&
           containsLatencyLabel(kLatencyStorages, storage) &&
           containsLatencyLabel(kLatencyStatusClasses, statusClass) && std::isfinite(seconds) &&
           seconds >= 0;
}

}  // namespace fulla::drogon::adapters::detail
