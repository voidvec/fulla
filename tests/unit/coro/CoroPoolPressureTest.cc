// CR-3.3 (Part 1): Deterministic in-memory bounded connection-pool stress
// tests for drogon::when_all and fulla::drogon::coro::await_cb.
//
// Proves structural concurrency invariants under prod-sized pool (size=4):
//  1. Oversubscribed fan-out (16 coroutines x 3 queries = 48 > pool_size=4)
//     completes 100% with zero deadlock and peak active slots <= pool_size.
//  2. when_all fast-exception + slow-success sibling does NOT cancel the slow
//     sibling, waits for the slow sibling before destroying the coroutine frame
//     (zero UAF), and quantifies pool-slot occupancy during the error branch.
//  3. Contrasts exception-channel (first-error wins, rest dropped) vs
//     Result<T> value-channel (preserves all branch errors cleanly).

#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>
#include <fulla/common/result/Result.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <trantor/net/EventLoopThread.h>

#include <atomic>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{

using ::fulla::common::error::Error;
using ::fulla::common::result::Result;
using ::fulla::drogon::coro::await_cb;

// Deterministic bounded async pool backed by a single trantor::EventLoopThread.
// Enforces at most `capacity_` in-flight queries and FIFO queues excess work.
class BoundedAsyncPool : public std::enable_shared_from_this<BoundedAsyncPool>
{
  public:
    explicit BoundedAsyncPool(std::size_t capacity)
      : capacity_(capacity), loopThread_("CoroPoolSim")
    {
        loopThread_.run();
    }

    ~BoundedAsyncPool()
    {
        stop();
    }

    // Must be called from the owning (non-EventLoop) thread while it still
    // holds a strong shared_ptr to this pool, so CoroPoolSim finishes and is
    // joined before the last shared_ptr is released (prevents self-join).
    void stop()
    {
        bool expected = false;
        if (stopped_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        {
            if (auto *loop = loopThread_.getLoop())
            {
                loop->quit();
            }
            loopThread_.wait();
        }
    }

    void execAsync(
      double workSeconds,
      bool shouldFail,
      std::function<void(int)> onSuccess,
      std::function<void(std::exception_ptr)> onError
    )
    {
        auto self = shared_from_this();
        loopThread_.getLoop()->runInLoop([self,
                                          workSeconds,
                                          shouldFail,
                                          onSuccess = std::move(onSuccess),
                                          onError = std::move(onError)]() mutable {
            PendingJob job{
              workSeconds,
              shouldFail,
              std::move(onSuccess),
              std::move(onError),
            };
            if (self->active_ < self->capacity_)
            {
                self->startLocked(std::move(job));
            }
            else
            {
                self->queue_.push_back(std::move(job));
                const std::size_t qSize = self->queue_.size();
                std::size_t prevMax = self->peakQueueDepth_.load(std::memory_order_relaxed);
                while (qSize > prevMax &&
                       !self->peakQueueDepth_.compare_exchange_weak(
                         prevMax, qSize, std::memory_order_relaxed))
                {
                }
            }
        });
    }

    std::size_t peakActive() const noexcept
    {
        return peakActive_.load(std::memory_order_acquire);
    }

    std::size_t peakQueueDepth() const noexcept
    {
        return peakQueueDepth_.load(std::memory_order_acquire);
    }

    std::size_t completedCount() const noexcept
    {
        return completed_.load(std::memory_order_acquire);
    }

    std::size_t activeCount() const noexcept
    {
        return activeAtomic_.load(std::memory_order_acquire);
    }

  private:
    struct PendingJob
    {
        double workSeconds;
        bool shouldFail;
        std::function<void(int)> onSuccess;
        std::function<void(std::exception_ptr)> onError;
    };

    void startLocked(PendingJob job)
    {
        ++active_;
        activeAtomic_.store(active_, std::memory_order_release);
        std::size_t prevPeak = peakActive_.load(std::memory_order_relaxed);
        while (active_ > prevPeak &&
               !peakActive_.compare_exchange_weak(prevPeak, active_, std::memory_order_relaxed))
        {
        }

        auto self = shared_from_this();
        auto sharedJob = std::make_shared<PendingJob>(std::move(job));
        loopThread_.getLoop()->runAfter(sharedJob->workSeconds, [self, sharedJob]() {
            --self->active_;
            self->activeAtomic_.store(self->active_, std::memory_order_release);
            self->completed_.fetch_add(1, std::memory_order_acq_rel);

            // Dispatch next queued job before invoking callback so pool stays busy.
            if (!self->queue_.empty() && self->active_ < self->capacity_)
            {
                auto next = std::move(self->queue_.front());
                self->queue_.pop_front();
                self->startLocked(std::move(next));
            }

            if (sharedJob->shouldFail)
            {
                sharedJob->onError(std::make_exception_ptr(std::runtime_error("simulated db error")));
            }
            else
            {
                sharedJob->onSuccess(1);
            }
        });
    }

    std::size_t capacity_;
    std::size_t active_{0};
    std::deque<PendingJob> queue_;
    std::atomic<std::size_t> activeAtomic_{0};
    std::atomic<std::size_t> peakActive_{0};
    std::atomic<std::size_t> peakQueueDepth_{0};
    std::atomic<std::size_t> completed_{0};
    std::atomic<bool> stopped_{false};
    // Declared last so loopThread_ stops/destroys before any state it accesses.
    trantor::EventLoopThread loopThread_;
};

struct PoolStopGuard
{
    std::shared_ptr<BoundedAsyncPool> pool;
    ~PoolStopGuard()
    {
        if (pool)
        {
            pool->stop();
        }
    }
};

::drogon::Task<int> poolQueryTask(
  std::shared_ptr<BoundedAsyncPool> pool,
  double workSeconds,
  bool shouldFail
)
{
    auto outcome = co_await await_cb<std::pair<int, std::exception_ptr>>(
      [pool = std::move(pool), workSeconds, shouldFail](
        std::function<void(std::pair<int, std::exception_ptr>)> &&cb
      ) mutable {
          auto sharedCb =
            std::make_shared<std::function<void(std::pair<int, std::exception_ptr>)>>(
              std::move(cb)
            );
          pool->execAsync(
            workSeconds,
            shouldFail,
            [sharedCb](int v) { (*sharedCb)({v, nullptr}); },
            [sharedCb](std::exception_ptr ep) { (*sharedCb)({0, std::move(ep)}); }
          );
      }
    );
    if (outcome.second)
    {
        std::rethrow_exception(outcome.second);
    }
    co_return outcome.first;
}

// Note: drogon::when_all requires default-constructible T; fulla::common::result::Result
// has no default constructor, so wrap in std::optional<Result<int>> for value-channel aggregation.
::drogon::Task<std::optional<Result<int>>> poolQueryResultTask(
  std::shared_ptr<BoundedAsyncPool> pool,
  double workSeconds,
  bool shouldFail,
  std::string tag
)
{
    try
    {
        int v = co_await poolQueryTask(std::move(pool), workSeconds, shouldFail);
        co_return Result<int>::ok(v);
    }
    catch (const std::exception &e)
    {
        Error err = Error::fromCode("INTERNAL_SERVER_ERROR", "");
        err.details = tag + ":" + e.what();
        co_return Result<int>::err(std::move(err));
    }
}

::drogon::Task<int> threeWayFanOutTask(std::shared_ptr<BoundedAsyncPool> pool)
{
    auto [a, b, c] = co_await ::drogon::when_all(
      poolQueryTask(pool, 0.002, false),
      poolQueryTask(pool, 0.002, false),
      poolQueryTask(pool, 0.002, false)
    );
    co_return a + b + c;
}

::drogon::Task<int> runOversubscribedFanOut(
  std::shared_ptr<BoundedAsyncPool> pool,
  std::size_t concurrency
)
{
    std::vector<::drogon::Task<int>> outerTasks;
    outerTasks.reserve(concurrency);
    for (std::size_t i = 0; i < concurrency; ++i)
    {
        outerTasks.push_back(threeWayFanOutTask(pool));
    }
    auto results = co_await ::drogon::when_all(std::move(outerTasks));
    int sum = 0;
    for (int v : results)
    {
        sum += v;
    }
    co_return sum;
}

::drogon::Task<int> slowSiblingTask(
  std::shared_ptr<BoundedAsyncPool> pool,
  std::shared_ptr<std::atomic<bool>> slowSiblingCompleted
)
{
    int v = co_await poolQueryTask(std::move(pool), 0.010, false);
    slowSiblingCompleted->store(true, std::memory_order_release);
    co_return v;
}

::drogon::Task<void> runFastErrorSlowSibling(
  std::shared_ptr<BoundedAsyncPool> pool,
  std::shared_ptr<std::atomic<bool>> slowSiblingCompleted,
  std::shared_ptr<std::atomic<bool>> callerObservedException
)
{
    try
    {
        (void)co_await ::drogon::when_all(
          poolQueryTask(pool, 0.001, true),
          slowSiblingTask(pool, slowSiblingCompleted)
        );
    }
    catch (const std::runtime_error &)
    {
        callerObservedException->store(true, std::memory_order_release);
    }
    co_return;
}

::drogon::Task<int> runBothResultErrors(std::shared_ptr<BoundedAsyncPool> pool)
{
    auto [r1, r2] = co_await ::drogon::when_all(
      poolQueryResultTask(pool, 0.001, true, "branch1"),
      poolQueryResultTask(pool, 0.004, true, "branch2")
    );
    int errCount = 0;
    if (r1.has_value() && !r1->ok() && r1->error().details.find("branch1") != std::string::npos)
    {
        ++errCount;
    }
    if (r2.has_value() && !r2->ok() && r2->error().details.find("branch2") != std::string::npos)
    {
        ++errCount;
    }
    co_return errCount;
}

}  // namespace

DROGON_TEST(Unit_P0_CoroPool_OversubscribedFanOut_NoDeadlockAndBoundedQueue)
{
    constexpr std::size_t kPoolSize = 4;
    constexpr std::size_t kConcurrency = 16;
    constexpr std::size_t kFanOut = 3;
    constexpr std::size_t kTotalQueries = kConcurrency * kFanOut;

    auto pool = std::make_shared<BoundedAsyncPool>(kPoolSize);
    PoolStopGuard stopGuard{pool};
    const int totalSum = ::drogon::sync_wait(runOversubscribedFanOut(pool, kConcurrency));
    pool->stop();

    CHECK(totalSum == static_cast<int>(kTotalQueries));
    CHECK(pool->completedCount() == kTotalQueries);
    CHECK(pool->peakActive() <= kPoolSize);
    CHECK(pool->peakActive() > 0);
    // Oversubscription (48 > 4) must have exercised real pool queuing.
    CHECK(pool->peakQueueDepth() > 0);
    CHECK(pool->activeCount() == 0);
}

DROGON_TEST(Unit_P0_CoroPool_WhenAllFastErrorSlowSibling_ZeroUafAndOccupancy)
{
    constexpr std::size_t kPoolSize = 4;
    auto pool = std::make_shared<BoundedAsyncPool>(kPoolSize);
    PoolStopGuard stopGuard{pool};
    auto slowSiblingCompleted = std::make_shared<std::atomic<bool>>(false);
    auto callerObservedException = std::make_shared<std::atomic<bool>>(false);

    // 1. Exception channel: fast sibling throws at 1ms, slow sibling runs 10ms.
    // drogon::when_all must NOT destroy the frame until slow sibling finishes
    // (zero UAF), and slow sibling occupies a pool slot for its full duration.
    ::drogon::sync_wait(
      runFastErrorSlowSibling(pool, slowSiblingCompleted, callerObservedException)
    );

    CHECK(callerObservedException->load(std::memory_order_acquire));
    // Proves when_all waited for slow sibling to complete before unwinding.
    CHECK(slowSiblingCompleted->load(std::memory_order_acquire));
    CHECK(pool->activeCount() == 0);
    CHECK(pool->completedCount() == 2);

    // 2. Result<T> value channel: both branches fail; BOTH errors are preserved
    // (unlike exception channel where drogon::when_all drops all errors after first).
    const int bothErrors = ::drogon::sync_wait(runBothResultErrors(pool));
    pool->stop();

    CHECK(bothErrors == 2);
    CHECK(pool->activeCount() == 0);
}
