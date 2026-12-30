#pragma once

#include <fulla/common/observability/ITracer.h>
#include <json/json.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fulla::drogon::adapters
{

struct OtlpHttpRequest
{
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    long timeoutMs = 3000;
};

struct OtlpHttpResponse
{
    long statusCode = 0;
    std::string transportError;
};

using OtlpHttpTransport = std::function<OtlpHttpResponse(const OtlpHttpRequest &)>;

struct OtlpHttpTracerConfig
{
    bool enabled = false;
    std::string endpoint = "http://localhost:4318/v1/traces";
    std::string serviceName = "fulla-auth";
    std::string serviceVersion = "1.10.1";
    double sampleRatio = 1.0;       // 0.0..1.0
    size_t maxQueueSize = 2048;     // bounded queue (drops on saturation)
    size_t maxBatchSize = 128;
    int64_t batchIntervalMs = 2000;
    long timeoutMs = 3000;
    std::vector<std::pair<std::string, std::string>> headers;
};

/**
 * @brief Zero-external-SDK OTLP/HTTP JSON asynchronous tracer (P3-7 O2).
 *
 * Exports standard `opentelemetry.proto.trace.v1.TracesData` JSON to any
 * OTLP/HTTP receiver (Jaeger 1.35+, OpenTelemetry Collector, Grafana Tempo)
 * on a dedicated background thread with bounded queue, bounded timeout, and
 * non-blocking failure isolation.
 */
class OtlpHttpTracer : public fulla::common::observability::ITracer
{
  public:
    explicit OtlpHttpTracer(
      OtlpHttpTracerConfig config,
      OtlpHttpTransport transport = nullptr
    );
    ~OtlpHttpTracer() override;

    OtlpHttpTracer(const OtlpHttpTracer &) = delete;
    OtlpHttpTracer &operator=(const OtlpHttpTracer &) = delete;

    fulla::common::observability::TraceContext startChildContext(
      const fulla::common::observability::TraceContext &parent
    ) const override;

    fulla::common::observability::TraceContext startRootContext(
      const std::optional<fulla::common::observability::TraceContext> &incomingParent
    ) const override;

    void recordSpan(fulla::common::observability::SpanData span) override;

    uint64_t droppedSpanCount() const override
    {
        return droppedSpans_.load(std::memory_order_relaxed);
    }

    uint64_t exportedSpanCount() const
    {
        return exportedSpans_.load(std::memory_order_relaxed);
    }

    uint64_t exportFailureCount() const
    {
        return exportFailures_.load(std::memory_order_relaxed);
    }

    /// Synchronously flush queued spans (bounded); safe to call in tests or before shutdown.
    void flush();

    /// Stop background worker after flushing pending spans within a bounded budget.
    void shutdown();

    /// Build canonical OTLP/HTTP JSON payload for a batch of spans (public for testing).
    Json::Value buildOtlpPayload(
      const std::vector<fulla::common::observability::SpanData> &batch
    ) const;

  private:
    static std::string randomHexBytes(size_t numBytes);
    bool shouldSample(const std::string &traceId) const;
    void workerLoop();
    void exportBatch(const std::vector<fulla::common::observability::SpanData> &batch);
    static OtlpHttpResponse defaultCurlTransport(const OtlpHttpRequest &req);

    OtlpHttpTracerConfig config_;
    OtlpHttpTransport transport_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<fulla::common::observability::SpanData> queue_;
    bool stopRequested_ = false;
    std::thread worker_;

    std::atomic<uint64_t> droppedSpans_{0};
    std::atomic<uint64_t> exportedSpans_{0};
    std::atomic<uint64_t> exportFailures_{0};
};

}  // namespace fulla::drogon::adapters
