#pragma once

#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <json/json.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace fulla::drogon::plugin::detail
{

inline ::fulla::drogon::adapters::DrogonMetrics::ClientCounterExportMode
parseClientCounterExportMode(const Json::Value &pluginConfig)
{
    using Mode = ::fulla::drogon::adapters::DrogonMetrics::ClientCounterExportMode;
    if (!pluginConfig.isObject() || !pluginConfig.isMember("metrics"))
        return Mode::Legacy;
    const auto &metrics = pluginConfig["metrics"];
    if (!metrics.isObject())
        throw std::invalid_argument(
          "Invalid OAuth2Plugin.config.metrics: expected a JSON object"
        );
    if (!metrics.isMember("client_counter_export"))
        return Mode::Legacy;
    const auto &field = metrics["client_counter_export"];
    if (!field.isString())
        throw std::invalid_argument(
          "Invalid OAuth2Plugin.config.metrics.client_counter_export: "
          "expected string \"legacy\" or \"bounded\""
        );
    const std::string value = field.asString();
    if (value == "legacy")
        return Mode::Legacy;
    if (value == "bounded")
        return Mode::Bounded;
    throw std::invalid_argument(
      "Invalid OAuth2Plugin.config.metrics.client_counter_export: "
      "expected \"legacy\" or \"bounded\""
    );
}

inline std::shared_ptr<::fulla::drogon::adapters::DrogonMetrics>
createConfiguredMetrics(const Json::Value &pluginConfig)
{
    const auto mode = parseClientCounterExportMode(pluginConfig);
    return std::make_shared<::fulla::drogon::adapters::DrogonMetrics>(mode);
}

}  // namespace fulla::drogon::plugin::detail
