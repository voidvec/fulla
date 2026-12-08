#pragma once

#include "../adapters/LatencyHistogramPolicy.h"

#include <drogon/HttpResponse.h>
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

inline std::string_view extractLatencyStatusClass() noexcept
{
    return "na";
}

inline std::string_view extractLatencyStatusClass(const ::drogon::HttpResponsePtr &resp) noexcept
{
    return resp ? ::fulla::drogon::adapters::detail::latencyStatusClassForHttpCode(
                    static_cast<int>(resp->getStatusCode())
                  )
                : std::string_view{"5xx"};
}

template <typename First, typename... Rest>
inline std::string_view extractLatencyStatusClass(const First &, const Rest &...) noexcept
{
    return "na";
}

struct RequestLatencyState
{
    std::shared_ptr<::fulla::common::ports::IMetrics> metrics;
    std::string operation;
    std::string storage;
    std::chrono::steady_clock::time_point started;
    std::atomic<bool> observed{false};

    RequestLatencyState(
      std::shared_ptr<::fulla::common::ports::IMetrics> emitter,
      std::string_view op,
      std::string_view store,
      std::chrono::steady_clock::time_point start
    ) :
        metrics(std::move(emitter)), operation(op), storage(store), started(start)
    {
    }

    void observeOnce(std::string_view statusClass = "na") noexcept
    {
        if (observed.exchange(true))
            return;
        try
        {
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            const std::string_view safeStatus =
              ::fulla::drogon::adapters::detail::containsLatencyLabel(
                ::fulla::drogon::adapters::detail::kLatencyStatusClasses, statusClass
              )
                ? statusClass
                : std::string_view{"na"};
            ::fulla::common::ports::MetricLabels labels{
              {"operation", operation},
              {"storage", storage},
              {"status_class", std::string(safeStatus)}
            };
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
          ::fulla::drogon::adapters::detail::kLatencyHistogramName, operation, storage, "na", 0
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
            state->observeOnce(extractLatencyStatusClass(args...));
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
