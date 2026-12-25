// CR-3.2: Contract tests for fulla::drogon::coro::await_cb and
// await_cb_with_timeout (three-phase atomic state machine, bool await_suspend
// non-reentrancy, late-callback drop without UAF, exception routing,
// lvalue/move-only callable support, and 10,000 sync-hit loop).

#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>
#include <fulla/common/coro/Task.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <trantor/net/EventLoopThread.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{

using fulla::drogon::coro::await_cb;
using fulla::drogon::coro::await_cb_with_timeout;

struct MoveOnlyToken
{
    std::string value;
    MoveOnlyToken() = delete;
    explicit MoveOnlyToken(std::string v) : value(std::move(v))
    {
    }
    MoveOnlyToken(const MoveOnlyToken &) = delete;
    MoveOnlyToken &operator=(const MoveOnlyToken &) = delete;
    MoveOnlyToken(MoveOnlyToken &&) noexcept = default;
    MoveOnlyToken &operator=(MoveOnlyToken &&) noexcept = default;
};

struct JoinGuard
{
    std::thread thread;
    ~JoinGuard()
    {
        if (thread.joinable())
        {
            thread.join();
        }
    }
};

}  // namespace

DROGON_TEST(Unit_P0_AwaitCb_SyncAsyncVoidAndMoveOnlyWork)
{
    // 1. Synchronous completion (cache-hit / storage-memory shape) + lvalue callable
    std::thread::id beforeSyncTid;
    std::thread::id afterSyncTid;
    auto lvalueStarter = [](std::function<void(int)> &&cb) { cb(42); };
    auto syncVal = ::drogon::sync_wait([&]() -> ::drogon::Task<int> {
        beforeSyncTid = std::this_thread::get_id();
        int v = co_await await_cb<int>(lvalueStarter);
        afterSyncTid = std::this_thread::get_id();
        co_return v;
    }());
    CHECK(syncVal == 42);
    CHECK(afterSyncTid == beforeSyncTid);

    // 2. Asynchronous completion on background thread + MoveOnly non-default-constructible type
    JoinGuard worker;
    auto asyncToken = ::drogon::sync_wait([&worker]() -> ::drogon::Task<MoveOnlyToken> {
        co_return co_await await_cb<MoveOnlyToken>(
          [&worker](std::function<void(MoveOnlyToken)> &&cb) {
              worker.thread = std::thread([c = std::move(cb)]() mutable {
                  std::this_thread::sleep_for(std::chrono::milliseconds(10));
                  c(MoveOnlyToken{"ok-async"});
              });
          }
        );
    }());
    CHECK(asyncToken.value == "ok-async");

    // 3. Void specialization
    std::atomic<bool> voidDone{false};
    ::drogon::sync_wait([&]() -> ::drogon::Task<> {
        co_await await_cb<void>([&](std::function<void()> &&cb) {
            voidDone.store(true, std::memory_order_release);
            cb();
        });
    }());
    CHECK(voidDone.load(std::memory_order_acquire) == true);

    // 4. Synchronous exception thrown inside startFn propagates cleanly
    bool caught = false;
    try
    {
        (void)::drogon::sync_wait([]() -> ::drogon::Task<int> {
            co_return co_await await_cb<int>([](std::function<void(int)> &&) {
                throw std::runtime_error("startFn sync failure");
            });
        }());
    }
    catch (const std::runtime_error &e)
    {
        caught = (std::string(e.what()) == "startFn sync failure");
    }
    CHECK(caught == true);
}

DROGON_TEST(Unit_P0_AwaitCb_DuplicateAndLateTimeoutCallbacksAreDropped)
{
    // 1. Duplicate callback invocation delivers only the first value
    auto firstWins = ::drogon::sync_wait([]() -> ::drogon::Task<std::string> {
        co_return co_await await_cb<std::string>([](std::function<void(std::string)> &&cb) {
            cb("first");
            cb("second-must-be-dropped");
        });
    }());
    CHECK(firstWins == "first");

    // 2. Timeout beats late business callback; late callback fires AFTER
    //    coroutine frame is destroyed and must not UAF or crash.
    trantor::EventLoopThread loopThread;
    loopThread.run();
    auto *loop = loopThread.getLoop();

    std::atomic<bool> lateCallbackInvoked{false};
    std::function<void(std::string)> capturedLateCb;

    // Move-only timeoutFactory proves non-copyable factories are supported.
    auto moveOnlyTag = std::make_unique<std::string>("timed-out");
    auto timedOutVal = ::drogon::sync_wait([&]() -> ::drogon::Task<std::string> {
        co_return co_await await_cb_with_timeout<std::string>(
          loop,
          0.03,
          [&](std::function<void(std::string)> &&cb) { capturedLateCb = std::move(cb); },
          [tag = std::move(moveOnlyTag)]() mutable { return *tag; }
        );
    }());
    CHECK(timedOutVal == "timed-out");

    // Coroutine frame is now destroyed; invoking late callback must be safe no-op.
    REQUIRE(static_cast<bool>(capturedLateCb));
    capturedLateCb("late-business-result");
    lateCallbackInvoked.store(true, std::memory_order_release);
    CHECK(lateCallbackInvoked.load(std::memory_order_acquire) == true);

    // 3. Fast business completion cancels the pending timeout timer cleanly.
    auto timeoutFactoryCalled = std::make_shared<std::atomic<bool>>(false);
    auto fastVal = ::drogon::sync_wait([loop, timeoutFactoryCalled]() -> ::drogon::Task<std::string> {
        co_return co_await await_cb_with_timeout<std::string>(
          loop,
          0.03,
          [](std::function<void(std::string)> &&cb) { cb("fast-win"); },
          [timeoutFactoryCalled]() {
              timeoutFactoryCalled->store(true, std::memory_order_release);
              return std::string("should-not-fire");
          }
        );
    }());
    CHECK(fastVal == "fast-win");

    // 4. Synchronous throw from startFn cancels timer and propagates exception.
    auto throwTimerFired = std::make_shared<std::atomic<bool>>(false);
    bool caughtStartThrow = false;
    try
    {
        (void)::drogon::sync_wait([loop, throwTimerFired]() -> ::drogon::Task<std::string> {
            co_return co_await await_cb_with_timeout<std::string>(
              loop,
              0.03,
              [](std::function<void(std::string)> &&) {
                  throw std::runtime_error("timeout start boom");
              },
              [throwTimerFired]() {
                  throwTimerFired->store(true, std::memory_order_release);
                  return std::string("ghost-timeout");
              }
            );
        }());
    }
    catch (const std::runtime_error &e)
    {
        caughtStartThrow = (std::string(e.what()) == "timeout start boom");
    }
    CHECK(caughtStartThrow == true);

    // 5. Exception thrown by timeoutFactory is routed to the coroutine instead
    //    of escaping to the EventLoop or hanging the coroutine.
    bool caughtFactoryThrow = false;
    try
    {
        (void)::drogon::sync_wait([loop]() -> ::drogon::Task<std::string> {
            co_return co_await await_cb_with_timeout<std::string>(
              loop,
              0.02,
              [](std::function<void(std::string)> &&) {},
              []() -> std::string { throw std::runtime_error("timeout factory boom"); }
            );
        }());
    }
    catch (const std::runtime_error &e)
    {
        caughtFactoryThrow = (std::string(e.what()) == "timeout factory boom");
    }
    CHECK(caughtFactoryThrow == true);

    // Barrier: wait past the 30ms timers so any uncancelled timer would have fired.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(timeoutFactoryCalled->load(std::memory_order_acquire) == false);
    CHECK(throwTimerFired->load(std::memory_order_acquire) == false);
}

DROGON_TEST(Unit_P0_AwaitCb_TenThousandSyncHitsDoNotOverflowStack)
{
    // Verifies bool await_suspend returns false on sync completion (no
    // recursive handle.resume() stack growth across 10,000 iterations).
    auto sum = ::drogon::sync_wait([]() -> ::drogon::Task<int> {
        int acc = 0;
        for (int i = 0; i < 10000; ++i)
        {
            const int v = co_await await_cb<int>([](std::function<void(int)> &&cb) { cb(1); });
            acc += v;
        }
        co_return acc;
    }());
    CHECK(sum == 10000);
}
