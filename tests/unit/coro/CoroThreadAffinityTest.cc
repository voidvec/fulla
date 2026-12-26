// FT-4.1: Thread-affinity and shutdown-guard verification for non-fast
// Drogon DB/Redis clients (is_fast: false) and trantor::EventLoop switching.

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThread.h>

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <utility>

namespace
{

using ::fulla::drogon::coro::await_cb;

struct AffinityState
{
    std::thread::id workerTid;
    std::thread::id resumedAfterAwaitTid;
    std::thread::id afterSwitchBackTid;
    std::promise<bool> donePromise;
    std::thread workerThread;
};

::drogon::Task<void> runAffinityCoroutine(
  trantor::EventLoop *ioLoop,
  std::shared_ptr<AffinityState> state
)
{
    try
    {
        const int val = co_await await_cb<int>(
          [ioLoop, state](std::function<void(int)> &&cb) mutable {
              // Gate the worker thread on ioLoop->queueInLoop so it cannot
              // fire cb(123) before await_suspend() finishes its CAS to
              // kSuspended -- guaranteeing deterministic worker-thread resume.
              auto suspendedPromise = std::make_shared<std::promise<void>>();
              auto suspendedFuture = suspendedPromise->get_future().share();
              ioLoop->queueInLoop([suspendedPromise]() { suspendedPromise->set_value(); });

              state->workerThread = std::thread(
                [cb = std::move(cb), state, suspendedFuture = std::move(suspendedFuture)]() mutable {
                    suspendedFuture.wait();
                    state->workerTid = std::this_thread::get_id();
                    cb(123);
                }
              );
          }
        );

        state->resumedAfterAwaitTid = std::this_thread::get_id();
        co_await ::drogon::switchThreadCoro(ioLoop);
        state->afterSwitchBackTid = std::this_thread::get_id();
        state->donePromise.set_value(val == 123);
    }
    catch (...)
    {
        try
        {
            state->donePromise.set_value(false);
        }
        catch (...)
        {
        }
    }
}

}  // namespace

DROGON_TEST(Unit_P0_CoroThreadAffinity_NonFastResumesOnWorkerAndSwitchesBack)
{
    auto state = std::make_shared<AffinityState>();
    auto doneFuture = state->donePromise.get_future();

    trantor::EventLoopThread ioLoopThread("CoroAffinityIO");
    ioLoopThread.run();
    trantor::EventLoop *ioLoop = ioLoopThread.getLoop();

    // Capture the IO loop thread id directly on the IO loop.
    std::promise<std::thread::id> ioTidPromise;
    auto ioTidFuture = ioTidPromise.get_future();
    ioLoop->runInLoop([&ioTidPromise]() {
        ioTidPromise.set_value(std::this_thread::get_id());
    });
    const std::thread::id ioTid = ioTidFuture.get();

    ioLoop->runInLoop([ioLoop, state]() {
        ::drogon::async_run([ioLoop, state]() -> ::drogon::Task<void> {
            co_await runAffinityCoroutine(ioLoop, state);
        });
    });

    const bool completed =
      (doneFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    // Stop ioLoopThread first so no task can still be assigning state->workerThread
    // or touching state->donePromise when we join workerThread and read results.
    ioLoop->quit();
    ioLoopThread.wait();
    if (state->workerThread.joinable())
    {
        state->workerThread.join();
    }

    REQUIRE(completed);
    CHECK(doneFuture.get());
    CHECK(state->workerTid != ioTid);
    // In non-fast mode (await_cb), resumption happens on the callback worker thread.
    CHECK(state->resumedAfterAwaitTid == state->workerTid);
    // After switchThreadCoro(ioLoop), execution returns to the IO loop thread.
    CHECK(state->afterSwitchBackTid == ioTid);
}

DROGON_TEST(Unit_P0_CoroThreadAffinity_HasFastDbClientFalseWhenNonFast)
{
    // Test configs run with is_fast: false (or memory-only without DB clients).
    // Drogon 1.9.14 provides hasFastDbClient(), which must safely return false
    // when no fast DB client is configured (note: Drogon 1.9.14 has no
    // hasFastRedisClient(), so callers must never probe getFastRedisClient()
    // blindly).
    CHECK(!::drogon::app().hasFastDbClient("default"));
}

DROGON_TEST(Unit_P0_CoroThreadAffinity_StoppedEventLoopGuard)
{
    // Verify trantor::EventLoop::isRunning() transitions to false after quit().
    // Keep the EventLoop alive on a dedicated thread's stack behind a release
    // gate so main-thread inspection after quit() never triggers heap-UAF.
    std::promise<trantor::EventLoop *> loopPtrPromise;
    auto loopPtrFuture = loopPtrPromise.get_future();
    std::promise<void> exitedLoopPromise;
    auto exitedLoopFuture = exitedLoopPromise.get_future();
    std::promise<void> allowDestroyPromise;
    auto allowDestroyFuture = allowDestroyPromise.get_future();

    std::thread loopThread([&]() {
        trantor::EventLoop loop;
        loop.runInLoop([&]() { loopPtrPromise.set_value(&loop); });
        loop.loop();
        exitedLoopPromise.set_value();
        allowDestroyFuture.wait();
    });

    trantor::EventLoop *loopPtr = loopPtrFuture.get();
    REQUIRE(loopPtr != nullptr);
    CHECK(loopPtr->isRunning());

    loopPtr->quit();
    REQUIRE(exitedLoopFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK(!loopPtr->isRunning());

    allowDestroyPromise.set_value();
    loopThread.join();
}
