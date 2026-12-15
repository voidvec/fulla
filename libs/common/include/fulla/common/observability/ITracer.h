#pragma once

#include <fulla/common/observability/TraceContext.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fulla::common::observability
{

// OTLP SpanKind enum values (opentelemetry.proto.trace.v1.Span.SpanKind).
enum class SpanKind : int
{
    Internal = 1,
    Server = 2,
    Client = 3
};

struct SpanData
{
    std::string traceId;
    std::string spanId;
    std::string parentSpanId;
    std::string name;
    SpanKind kind = SpanKind::Internal;
    int64_t startTimeUnixNano = 0;
    int64_t endTimeUnixNano = 0;
    bool statusOk = true;
    std::string statusMessage;
    std::vector<std::pair<std::string, std::string>> attributes;
};

inline int64_t nowUnixNano()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch()
    )
      .count();
}

/**
 * @brief Framework-free asynchronous distributed tracing port (P3-7 O2).
 * Contexts are passed explicitly by value across async callbacks (never
 * via thread_local storage).
 */
class ITracer
{
  public:
    virtual ~ITracer() = default;

    /// Derive a new child TraceContext (fresh spanId, parentSpanId = parent.spanId).
    virtual TraceContext startChildContext(const TraceContext &parent) const = 0;

    /// Create a brand-new root TraceContext (honoring sampling configuration).
    virtual TraceContext startRootContext(
      const std::optional<TraceContext> &incomingParent
    ) const = 0;

    /// Enqueue a completed span for non-blocking background export.
    virtual void recordSpan(SpanData span) = 0;

    /// Number of spans dropped due to bounded queue saturation (observability).
    virtual uint64_t droppedSpanCount() const = 0;
};

/**
 * @brief RAII helper for timing a synchronous or callback-owned async phase.
 * Safe to hold inside a std::shared_ptr captured by an async callback.
 */
class ScopedSpan
{
  public:
    ScopedSpan(
      std::shared_ptr<ITracer> tracer,
      const TraceContext &ctx,
      std::string name,
      SpanKind kind = SpanKind::Internal
    )
        : tracer_(std::move(tracer)), active_(tracer_ != nullptr && ctx.sampled && ctx.isValid())
    {
        if (active_)
        {
            span_.traceId = ctx.traceId;
            span_.spanId = ctx.spanId;
            span_.parentSpanId = ctx.parentSpanId;
            span_.name = std::move(name);
            span_.kind = kind;
            span_.startTimeUnixNano = nowUnixNano();
        }
    }

    ~ScopedSpan() { end(); }

    ScopedSpan(const ScopedSpan &) = delete;
    ScopedSpan &operator=(const ScopedSpan &) = delete;

    void setAttribute(std::string key, std::string value)
    {
        if (active_ && span_.attributes.size() < 32)
            span_.attributes.emplace_back(std::move(key), std::move(value));
    }

    void setError(std::string message)
    {
        if (active_)
        {
            span_.statusOk = false;
            span_.statusMessage = std::move(message);
        }
    }

    void end()
    {
        if (!active_)
            return;
        active_ = false;
        span_.endTimeUnixNano = nowUnixNano();
        if (span_.endTimeUnixNano < span_.startTimeUnixNano)
            span_.endTimeUnixNano = span_.startTimeUnixNano;
        if (tracer_)
            tracer_->recordSpan(std::move(span_));
    }

  private:
    std::shared_ptr<ITracer> tracer_;
    SpanData span_;
    bool active_ = false;
};

}  // namespace fulla::common::observability
