#pragma once

#include "ClientCounterPolicy.h"

#include <fulla/common/ports/IMetrics.h>
#include <drogon/HttpAppFramework.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Counter.h>

#include <memory>
#include <string>
#include <vector>

namespace fulla::drogon::adapters::detail
{
inline bool incrementClientAggregate(
  ::drogon::plugin::PromExporter *exporter,
  const std::string &source,
  const ::fulla::common::ports::MetricLabels &labels,
  double value
) noexcept
{
    try
    {
        if (!exporter || !isLegacyClientCounter(source))
            return false;
        const bool failed = source == "oauth2_introspect_errors_total" ||
                            source == "oauth2_revocation_errors_total";
        if (labels.size() != (failed ? 2u : 1u) || labels.find("client_id") == labels.end())
            return false;
        const auto error = labels.find("error");
        if (failed && error == labels.end())
            return false;
        const auto sample = selectClientAggregate(source, failed ? error->second : "", value);
        if (!sample)
            return false;

        using Collector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;
        const std::string name(sample->name);
        const std::vector<std::string> names = failed ?
          std::vector<std::string>{"operation", "error"} : std::vector<std::string>{"operation"};
        std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
        try
        {
            collector = exporter->getCollector(name);
        }
        catch (...)
        {
        }
        if (!collector)
        {
            auto created = std::make_shared<Collector>(name, "OAuth2 legacy client events", names);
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
        auto typed = std::dynamic_pointer_cast<Collector>(collector);
        if (!typed || typed->labelsNames() != names)
            return false;
        std::vector<std::string> values{std::string(sample->operation)};
        if (failed)
            values.emplace_back(sample->error);
        typed->metric(values)->increment(value);
        return true;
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
