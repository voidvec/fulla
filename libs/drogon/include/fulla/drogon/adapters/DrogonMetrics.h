#pragma once

// M8 Task 40 (fulla-sdk-refactor, design.md §5.2 decision b):
// Adapter-side default implementation of fulla::common::ports::IMetrics,
// the Domain-facing metrics port. Mirrors DrogonAuditSink's shape/rationale:
// Drogon-layer controllers (and any future Domain service) emit metrics through
// the IMetrics port (getMetrics()) instead of calling the fulla::drogon::
// observability::Metrics statics directly, keeping the call sites decoupled
// from the concrete log-based emitter.
//
// The port is generic (incrementCounter(name, labels, value)); this adapter
// exports counters and gauges through drogon::plugin::PromExporter (the
// production backend named in the IMetrics port contract) AND retains the
// "[METRIC] <name> key=value ..." log line the legacy Metrics::* statics
// produced, so log-scraping consumers are unchanged. When no PromExporter
// plugin is configured the adapter degrades to log-only.
//
// observeHistogram exports the bounded oauth2_latency_seconds family using
// fixed second buckets and the existing event loop (no additional thread).
// Other histogram families remain log-only.
//
// ClientCounterExportMode controls whether this adapter instance emits the four
// legacy raw client_id counter/gauge families alongside bounded client
// aggregates (Legacy, default) or suppresses raw client_id writes while
// retaining bounded aggregates and [METRIC] logs (Bounded).

#include <fulla/common/ports/IMetrics.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace drogon::monitoring
{
class CollectorBase;
}

namespace fulla::drogon::adapters
{

/**
 * @brief Exports IMetrics counters/gauges and bounded latency histograms via PromExporter; forwards
 * every call to Drogon's LOG_ emitter as a "[METRIC] <name> k=v ..." line.
 * One instance may be shared across threads; the collector cache is
 * mutex-guarded and the underlying collectors are thread-safe.
 */
class DrogonMetrics : public fulla::common::ports::IMetrics
{
  public:
    enum class ClientCounterExportMode
    {
        Legacy,
        Bounded
    };

    DrogonMetrics() = default;
    explicit DrogonMetrics(ClientCounterExportMode mode);

    void incrementCounter(
      const std::string &name,
      const fulla::common::ports::MetricLabels &labels,
      double value = 1.0
    ) override;

    void setGauge(
      const std::string &name,
      const fulla::common::ports::MetricLabels &labels,
      double value
    ) override;

    void observeHistogram(
      const std::string &name,
      const fulla::common::ports::MetricLabels &labels,
      double value
    ) override;

  private:
    std::shared_ptr<::drogon::monitoring::CollectorBase> resolveCollector(
      const std::string &name,
      const std::function<
        std::shared_ptr<::drogon::monitoring::CollectorBase>()> &create);

    const ClientCounterExportMode clientCounterExportMode_{ClientCounterExportMode::Legacy};
    std::mutex mutex_;
    std::unordered_map<
      std::string,
      std::shared_ptr<::drogon::monitoring::CollectorBase>>
      collectors_;
};

}  // namespace fulla::drogon::adapters
