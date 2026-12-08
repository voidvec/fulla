#include <fulla/drogon/adapters/DrogonMetrics.h>

#include "CacheCounter.h"
#include "ClientCounter.h"
#include "LatencyHistogram.h"
#include "MetricLabelSchema.h"

#include <drogon/drogon.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Counter.h>

#include <sstream>
#include <stdexcept>

namespace fulla::drogon::adapters
{

namespace
{
namespace dm = ::drogon::monitoring;

// Format the metric name + labels into the same "[METRIC] <name> k=v ..."
// log line the legacy fulla::drogon::observability::Metrics statics
// produced, so log consumers see no change. value is appended as val=
// (matching observeLatency/updateActiveTokens).
std::string formatMetric(
  const std::string &name,
  const fulla::common::ports::MetricLabels &labels,
  double value
)
{
    std::ostringstream oss;
    oss << "[METRIC] " << name;
    for (const auto &kv : labels)
    {
        oss << " " << kv.first << "=" << kv.second;
    }
    oss << " val=" << value;
    return oss.str();
}

}  // namespace

DrogonMetrics::DrogonMetrics(ClientCounterExportMode mode) :
    clientCounterExportMode_(mode)
{
    if (mode != ClientCounterExportMode::Legacy && mode != ClientCounterExportMode::Bounded)
    {
        throw std::invalid_argument("Invalid DrogonMetrics::ClientCounterExportMode");
    }
}

std::shared_ptr<dm::CollectorBase> DrogonMetrics::resolveCollector(
  const std::string &name,
  const std::function<std::shared_ptr<dm::CollectorBase>()> &create
)
{
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = collectors_.find(name);
    if (it != collectors_.end())
    {
        return it->second;
    }
    // The templated getPlugin<T>() asserts before startup and caches a
    // static raw pointer; skip the lookup until the framework is running.
    if (!::drogon::app().isRunning())
    {
        return nullptr;
    }
    auto plugin = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    if (!plugin)
    {
        return nullptr;
    }
    std::shared_ptr<dm::CollectorBase> collector;
    try
    {
        collector = plugin->getCollector(name);
    }
    catch (...)
    {
        collector = create();
        try
        {
            plugin->registerCollector(collector);
        }
        catch (...)
        {
            // Another DrogonMetrics instance registered the same name first.
            collector = plugin->getCollector(name);
        }
    }
    collectors_.emplace(name, collector);
    return collector;
}

void DrogonMetrics::incrementCounter(
  const std::string &name,
  const fulla::common::ports::MetricLabels &labels,
  double value
)
{
    // Derive bounded client aggregates independently of raw export mode,
    // caching the verified aggregate collectors per DrogonMetrics instance.
    if (const auto sample = detail::validateClientAggregateInput(name, labels, value))
    {
        try
        {
            auto &app = ::drogon::app();
            if (app.isRunning())
            {
                const std::string aggName(sample->name);
                std::shared_ptr<detail::ClientAggregateCollector> cached;
                {
                    std::lock_guard<std::mutex> guard(mutex_);
                    const auto it = collectors_.find(aggName);
                    if (it != collectors_.end())
                    {
                        cached =
                          std::dynamic_pointer_cast<detail::ClientAggregateCollector>(it->second);
                    }
                }
                if (cached)
                {
                    detail::incrementClientAggregateWithCollector(cached, *sample, value);
                }
                else
                {
                    auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
                      app.getPlugin("drogon::plugin::PromExporter")
                    );
                    auto resolved = detail::resolveClientAggregateCollector(
                      exporter, aggName, !sample->error.empty()
                    );
                    if (resolved)
                    {
                        {
                            std::lock_guard<std::mutex> guard(mutex_);
                            collectors_.emplace(aggName, resolved);
                        }
                        detail::incrementClientAggregateWithCollector(resolved, *sample, value);
                    }
                }
            }
        }
        catch (...)
        {
        }
    }
    // Export is best-effort: a collector/label mismatch must never break
    // the request path; the [METRIC] log line below remains the fallback.
    if (detail::isReservedCacheFamily(name))
    {
        // The bounded cache family goes through the whitelist helper ONLY:
        // the generic path would double-count it and admit unbounded label
        // values. The templated getPlugin<T>() asserts before startup and
        // caches a static raw pointer, so use the running check and the
        // non-template lookup for this family.
        try
        {
            auto &app = ::drogon::app();
            if (app.isRunning())
            {
                auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
                  app.getPlugin("drogon::plugin::PromExporter")
                );
                detail::incrementCacheCounter(exporter, name, labels, value);
            }
        }
        catch (...)
        {
        }
    }
    else if (
      !detail::isReservedLatencyFamily(name) && !detail::isClientAggregateFamily(name) &&
      (clientCounterExportMode_ == ClientCounterExportMode::Legacy ||
       !detail::isLegacyClientCounter(name))
    )
    {
        try
        {
            auto names = detail::labelNames(labels);
            auto collector = resolveCollector(name, [&]() {
                return std::make_shared<dm::Collector<dm::Counter>>(name, name, names);
            });
            if (auto typed = std::dynamic_pointer_cast<dm::Collector<dm::Counter>>(collector))
            {
                if (detail::metricLabelSchemaMatches(typed->labelsNames(), names))
                {
                    typed->metric(detail::labelValues(labels, typed->labelsNames()))->increment(value);
                }
            }
        }
        catch (...)
        {
        }
    }
    try
    {
        LOG_INFO << formatMetric(name, labels, value);
    }
    catch (...)
    {
    }
}

void DrogonMetrics::setGauge(
  const std::string &name,
  const fulla::common::ports::MetricLabels &labels,
  double value
)
{
    try
    {
        auto &app = ::drogon::app();
        if (app.isRunning())
        {
            auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
              app.getPlugin("drogon::plugin::PromExporter")
            );
            detail::setGaugeSample(
              exporter,
              name,
              labels,
              value,
              clientCounterExportMode_ == ClientCounterExportMode::Legacy
            );
        }
    }
    catch (...)
    {
    }
    try
    {
        LOG_INFO << formatMetric(name, labels, value);
    }
    catch (...)
    {
    }
}

void DrogonMetrics::observeHistogram(
  const std::string &name,
  const fulla::common::ports::MetricLabels &labels,
  double value
)
{
    if (name == detail::kLatencyHistogramName)
    {
        try
        {
            auto &app = ::drogon::app();
            if (app.isRunning())
            {
                std::shared_ptr<detail::LatencyHistogramCollector> cached;
                {
                    std::lock_guard<std::mutex> guard(mutex_);
                    const auto it = collectors_.find(name);
                    if (it != collectors_.end())
                    {
                        cached =
                          std::dynamic_pointer_cast<detail::LatencyHistogramCollector>(it->second);
                    }
                }
                if (cached)
                {
                    detail::observeLatencyHistogramWithCollector(
                      cached, app.getLoop(), name, labels, value
                    );
                }
                else
                {
                    auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
                      app.getPlugin("drogon::plugin::PromExporter")
                    );
                    if (labels.size() == 3)
                    {
                        const auto op = labels.find("operation");
                        const auto st = labels.find("storage");
                        const auto sc = labels.find("status_class");
                        if (op != labels.end() && st != labels.end() && sc != labels.end() &&
                            detail::isValidLatencySample(
                              name, op->second, st->second, sc->second, value
                            ))
                        {
                            auto resolved = detail::resolveLatencyHistogramCollector(exporter, name);
                            if (resolved)
                            {
                                {
                                    std::lock_guard<std::mutex> guard(mutex_);
                                    collectors_.emplace(name, resolved);
                                }
                                detail::observeLatencyHistogramWithCollector(
                                  resolved, app.getLoop(), name, labels, value
                                );
                            }
                        }
                    }
                }
            }
        }
        catch (...)
        {
        }
    }
    try
    {
        LOG_INFO << formatMetric(name, labels, value);
    }
    catch (...)
    {
    }
}

}  // namespace fulla::drogon::adapters
