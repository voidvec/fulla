#pragma once

#include "../adapters/LatencyHistogramPolicy.h"

#include <fulla/common/ports/IMetrics.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace fulla::drogon::observability::detail
{

struct RequestLatencyState
{
    std::shared_ptr<::fulla::common::ports::IMetrics> metrics;
    ::fulla::common::ports::MetricLabels labels;
    std::chrono::steady_clock::time_point started;
    std::atomic<bool> observed{false};

    RequestLatencyState(
      std::shared_ptr<::fulla::common::ports::IMetrics> emitter,
      std::string_view operation,
      std::string_view storage,
      std::chrono::steady_clock::time_point start
    ) :
        metrics(std::move(emitter)),
        labels{{"operation", std::string(operation)}, {"storage", std::string(storage)}},
        started(start)
    {
    }

    void observeOnce() noexcept
    {
        if (observed.exchange(true))
            return;
        try
        {
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            metrics->observeHistogram(
              ::fulla::drogon::adapters::detail::kLatencyHistogramName, labels, elapsed.count()
            );
        }
        catch (...)
        {
            // A failed observation must not prevent the original response.
        }
    }
};

template <typename... Args>
std::function<void(Args...)> withRequestLatency(
  std::shared_ptr<::fulla::common::ports::IMetrics> metrics,
  std::string_view operation,
  std::string_view storage,
  std::function<void(Args...)> &&callback
) noexcept
{
    const auto started = std::chrono::steady_clock::now();
    if (!metrics || !::fulla::drogon::adapters::detail::isValidLatencySample(
          ::fulla::drogon::adapters::detail::kLatencyHistogramName, operation, storage, 0
        ))
        return std::move(callback);
    try
    {
        auto state = std::make_shared<RequestLatencyState>(
          std::move(metrics), operation, storage, started
        );
        // Copy the original until every potentially throwing allocation is
        // complete. Moving it into the lambda first could lose the response
        // callback if std::function subsequently fails to allocate.
        return std::function<void(Args...)>([state, original = callback](Args... args) {
            state->observeOnce();
            // Preserve arguments, repeat invocations and callback exceptions.
            original(std::forward<Args>(args)...);
        });
    }
    catch (...)
    {
        return std::move(callback);
    }
}

}  // namespace fulla::drogon::observability::detail
