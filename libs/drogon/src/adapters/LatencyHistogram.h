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
        if (!exporter || !loop || labels.size() != 2)
            return false;
        const auto operation = labels.find("operation");
        const auto storage = labels.find("storage");
        if (operation == labels.end() || storage == labels.end() ||
            !isValidLatencySample(name, operation->second, storage->second, seconds))
            return false;

        // Independently registered suffix collectors would duplicate samples.
        // Registry has no cross-name transaction: third parties must not
        // register these reserved names directly while the adapter is running.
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
                return false;
        }

        using Collector = ::drogon::monitoring::Collector<LatencyHistogram>;
        std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
        try
        {
            collector = exporter->getCollector(name);
        }
        catch (...)
        {
            auto created = std::make_shared<Collector>(
              name, "OAuth2 operation latency in seconds", std::vector<std::string>{"operation", "storage"}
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
        auto typed = std::dynamic_pointer_cast<Collector>(collector);
        if (!typed || typed->labelsNames() != std::vector<std::string>{"operation", "storage"})
            return false;
        typed->metric({operation->second, storage->second}, loop)->observe(seconds);
        return true;
    }
    catch (...)
    {
        // Observability must never change the outcome of an OAuth operation.
        return false;
    }
}

}  // namespace fulla::drogon::adapters::detail
