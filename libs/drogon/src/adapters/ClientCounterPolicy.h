#pragma once

#include <cmath>
#include <optional>
#include <string_view>

namespace fulla::drogon::adapters::detail
{
inline constexpr char kClientRequestsName[] = "oauth2_client_requests_total";
inline constexpr char kClientErrorsName[] = "oauth2_client_errors_total";

inline constexpr bool isClientAggregateFamily(std::string_view name) noexcept
{
    return name == kClientRequestsName || name == kClientErrorsName;
}

inline constexpr bool isLegacyClientCounter(std::string_view name) noexcept
{
    return name == "oauth2_introspect_requests_total" ||
           name == "oauth2_introspect_errors_total" ||
           name == "oauth2_revocation_requests_total" ||
           name == "oauth2_revocation_errors_total";
}

struct ClientAggregateSample
{
    std::string_view name;
    std::string_view operation;
    std::string_view error;
};

inline std::optional<ClientAggregateSample> selectClientAggregate(
  std::string_view source,
  std::string_view error,
  double value
) noexcept
{
    if (!isLegacyClientCounter(source) || !std::isfinite(value) || value < 0)
        return std::nullopt;
    const bool introspect = source == "oauth2_introspect_requests_total" ||
                            source == "oauth2_introspect_errors_total";
    const bool failed = source == "oauth2_introspect_errors_total" ||
                        source == "oauth2_revocation_errors_total";
    // Returned views always refer to literals, never caller-owned strings.
    const std::string_view operation = introspect ? "introspect" : "revoke";
    if (!failed)
        return ClientAggregateSample{kClientRequestsName, operation, {}};
    const std::string_view category = error == "invalid_client" ? "invalid_client" :
                                      error == "unauthorized_client" ? "unauthorized_client" : "other";
    return ClientAggregateSample{kClientErrorsName, operation, category};
}
}  // namespace fulla::drogon::adapters::detail
