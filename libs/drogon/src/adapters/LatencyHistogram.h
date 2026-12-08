#pragma once

#include "LatencyHistogramPolicy.h"

#include <fulla/common/ports/IMetrics.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Histogram.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace fulla::drogon::adapters::detail
{

// A distinct collector type proves ownership of the fixed cumulative policy.
// An external Collector<Histogram> cannot prove its buckets/window match ours.
class LatencyHistogram final : public ::drogon::monitoring::Histogram
{
  public:
    LatencyHistogram(
      const std::string &name,
      const std::vector<std::string> &labelNames,
      const std::vector<std::string> &labelValues,
      ::trantor::EventLoop *loop
    ) :
        Histogram(
          name,
          labelNames,
          labelValues,
          std::vector<double>(kLatencyBuckets.begin(), kLatencyBuckets.end()),
          std::chrono::duration<double>::zero(),
          0,
          loop
        )
    {
    }
};

using LatencyHistogramCollector = ::drogon::monitoring::Collector<LatencyHistogram>;

inline const std::vector<std::string> &latencyHistogramLabelNames()
{
    static const std::vector<std::string> kNames{"operation", "storage", "status_class"};
    return kNames;
}

inline std::shared_ptr<LatencyHistogramCollector> resolveLatencyHistogramCollector(
  ::drogon::plugin::PromExporter *exporter,
  const std::string &name
) noexcept
{
    try
    {
        if (!exporter || name != kLatencyHistogramName)
            return nullptr;

        std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
        try
        {
            // Fast path: look up the base collector first so steady-state calls
            // never throw on non-existent _bucket/_sum/_count suffix lookups.
            collector = exporter->getCollector(name);
        }
        catch (...)
        {
            // First-registration path only: reject pre-registered suffix
            // collectors that would duplicate emitted Prometheus sample names.
            // Registry has no cross-name transaction: third parties must not
            // register these reserved names directly while the adapter runs.
            for (const auto *suffix : {"_bucket", "_sum", "_count"})
            {
                std::shared_ptr<::drogon::monitoring::CollectorBase> conflict;
                try
                {
                    conflict = exporter->getCollector(name + suffix);
                }
                catch (...)
                {
                }
                if (conflict)
                    return nullptr;
            }

            auto created = std::make_shared<LatencyHistogramCollector>(
              name, "OAuth2 operation latency in seconds", latencyHistogramLabelNames()
            );
            try
            {
                exporter->registerCollector(created);
                collector = std::move(created);
            }
            catch (...)
            {
                // Observe the winning registered collector, never the loser.
                collector = exporter->getCollector(name);
            }
        }

        auto typed = std::dynamic_pointer_cast<LatencyHistogramCollector>(collector);
        if (!typed || typed->labelsNames() != latencyHistogramLabelNames())
            return nullptr;
        return typed;
    }
    catch (...)
    {
        return nullptr;
    }
}

inline bool observeLatencyHistogramWithCollector(
  const std::shared_ptr<LatencyHistogramCollector> &collector,
  ::trantor::EventLoop *loop,
  const std::string &name,
  const ::fulla::common::ports::MetricLabels &labels,
  double seconds
) noexcept
{
    try
    {
        if (!collector || !loop || labels.size() != 3)
            return false;
        const auto operation = labels.find("operation");
        const auto storage = labels.find("storage");
        const auto statusClass = labels.find("status_class");
        if (operation == labels.end() || storage == labels.end() || statusClass == labels.end() ||
            !isValidLatencySample(
              name, operation->second, storage->second, statusClass->second, seconds
            ))
            return false;
        collector->metric({operation->second, storage->second, statusClass->second}, loop)
          ->observe(seconds);
        return true;
    }
    catch (...)
    {
        // Observability must never change the outcome of an OAuth operation.
        return false;
    }
}

inline bool observeLatencyHistogram(
  ::drogon::plugin::PromExporter *exporter,
  ::trantor::EventLoop *loop,
  const std::string &name,
  const ::fulla::common::ports::MetricLabels &labels,
  double seconds
) noexcept
{
    try
    {
        if (!exporter || !loop || labels.size() != 3)
            return false;
        const auto operation = labels.find("operation");
        const auto storage = labels.find("storage");
        const auto statusClass = labels.find("status_class");
        if (operation == labels.end() || storage == labels.end() || statusClass == labels.end() ||
            !isValidLatencySample(
              name, operation->second, storage->second, statusClass->second, seconds
            ))
            return false;
        auto typed = resolveLatencyHistogramCollector(exporter, name);
        if (!typed)
            return false;
        typed->metric({operation->second, storage->second, statusClass->second}, loop)
          ->observe(seconds);
        return true;
    }
    catch (...)
    {
        // Observability must never change the outcome of an OAuth operation.
        return false;
    }
}

}  // namespace fulla::drogon::adapters::detail
