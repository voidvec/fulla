#pragma once

#include "ClientCounterPolicy.h"

#include <fulla/common/ports/IMetrics.h>
#include <drogon/HttpAppFramework.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Counter.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fulla::drogon::adapters::detail
{

using ClientAggregateCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;

inline const std::vector<std::string> &clientAggregateLabelNames(bool failed)
{
    static const std::vector<std::string> kErrorNames{"operation", "error"};
    static const std::vector<std::string> kRequestNames{"operation"};
    return failed ? kErrorNames : kRequestNames;
}

inline std::optional<ClientAggregateSample> validateClientAggregateInput(
  const std::string &source,
  const ::fulla::common::ports::MetricLabels &labels,
  double value
) noexcept
{
    if (!isLegacyClientCounter(source))
        return std::nullopt;
    const bool failed = source == "oauth2_introspect_errors_total" ||
                        source == "oauth2_revocation_errors_total";
    if (labels.size() != (failed ? 2u : 1u) || labels.find("client_id") == labels.end())
        return std::nullopt;
    const auto error = labels.find("error");
    if (failed && error == labels.end())
        return std::nullopt;
    return selectClientAggregate(source, failed ? error->second : "", value);
}

inline std::shared_ptr<ClientAggregateCollector> resolveClientAggregateCollector(
  ::drogon::plugin::PromExporter *exporter,
  const std::string &name,
  bool failed
) noexcept
{
    try
    {
        if (!exporter || !isClientAggregateFamily(name))
            return nullptr;
        const auto &names = clientAggregateLabelNames(failed);
        std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
        try
        {
            collector = exporter->getCollector(name);
        }
        catch (...)
        {
            auto created = std::make_shared<ClientAggregateCollector>(
              name, "OAuth2 legacy client events", names
            );
            try
            {
                exporter->registerCollector(created);
                collector = std::move(created);
            }
            catch (...)
            {
                // A concurrent registration won; never increment the loser.
                collector = exporter->getCollector(name);
            }
        }
        auto typed = std::dynamic_pointer_cast<ClientAggregateCollector>(collector);
        if (!typed || typed->labelsNames() != names)
            return nullptr;
        return typed;
    }
    catch (...)
    {
        return nullptr;
    }
}

inline bool incrementClientAggregateWithCollector(
  const std::shared_ptr<ClientAggregateCollector> &collector,
  const ClientAggregateSample &sample,
  double value
) noexcept
{
    try
    {
        if (!collector)
            return false;
        std::vector<std::string> values{std::string(sample.operation)};
        if (!sample.error.empty())
            values.emplace_back(sample.error);
        collector->metric(values)->increment(value);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

inline bool incrementClientAggregate(
  ::drogon::plugin::PromExporter *exporter,
  const std::string &source,
  const ::fulla::common::ports::MetricLabels &labels,
  double value
) noexcept
{
    try
    {
        if (!exporter)
            return false;
        const auto sample = validateClientAggregateInput(source, labels, value);
        if (!sample)
            return false;
        const bool failed = !sample->error.empty();
        auto typed = resolveClientAggregateCollector(exporter, std::string(sample->name), failed);
        return incrementClientAggregateWithCollector(typed, *sample, value);
    }
    catch (...)
    {
        return false;
    }
}

inline void recordClientAggregate(
  const std::string &source,
  const ::fulla::common::ports::MetricLabels &labels,
  double value = 1
) noexcept
{
    if (!isLegacyClientCounter(source))
        return;
    try
    {
        auto &app = ::drogon::app();
        if (!app.isRunning())
            return;
        auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
          app.getPlugin("drogon::plugin::PromExporter")
        );
        incrementClientAggregate(exporter, source, labels, value);
    }
    catch (...)
    {
    }
}
}  // namespace fulla::drogon::adapters::detail
