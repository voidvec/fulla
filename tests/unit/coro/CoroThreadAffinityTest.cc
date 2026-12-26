// FT-4.1: Thread-affinity and shutdown-guard verification for non-fast
// Drogon DB/Redis clients (is_fast: false) and trantor::EventLoop switching.

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <trantor/net/EventLoopThread.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace
{

using ::fulla::drogon::coro::await_cb;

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

DROGON_TEST(Unit_P0_CoroThreadAffinity_NonFastResumesOnWorkerAndSwitchesBack)
{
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

    std::thread::id workerTid;
    std::thread::id resumedAfterAwaitTid;
    std::thread::id afterSwitchBackTid;
    JoinGuard worker;

    // Run coroutine starting on ioLoop via promise/future synchronization.
    std::promise<bool> donePromise;
    auto doneFuture = donePromise.get_future();

    ioLoop->runInLoop([&]() {
        ::drogon::async_run([&]() -> ::drogon::Task<void> {
            try
            {
                const int val = co_await await_cb<int>([&](std::function<void(int)> &&cb) {
                    worker.thread = std::thread([cb = std::move(cb), &workerTid]() mutable {
                        workerTid = std::this_thread::get_id();
                        cb(123);
                    });
                });

                resumedAfterAwaitTid = std::this_thread::get_id();
                co_await ::drogon::switchThreadCoro(ioLoop);
                afterSwitchBackTid = std::this_thread::get_id();
                donePromise.set_value(val == 123);
            }
            catch (...)
            {
                donePromise.set_value(false);
            }
        });
    });

    REQUIRE(doneFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK(doneFuture.get());
    CHECK(workerTid != ioTid);
    // In non-fast mode (await_cb), resumption happens on the callback worker thread.
    CHECK(resumedAfterAwaitTid == workerTid);
    // After switchThreadCoro(ioLoop), execution returns to the IO loop thread.
    CHECK(afterSwitchBackTid == ioTid);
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
    // Coroutines resuming from DB/worker threads must check loop->isRunning()
    // before scheduling switchThreadCoro(loop) to avoid leaking frames onto a
    // stopped EventLoop whose funcs_ queue is no longer drained (R21).
    auto loopThread = std::make_unique<trantor::EventLoopThread>("CoroQuitGuard");
    loopThread->run();
    trantor::EventLoop *loop = loopThread->getLoop();
    REQUIRE(loop != nullptr);
    CHECK(loop->isRunning());

    loop->quit();
    // Wait until the loop exits its run loop.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (loop->isRunning() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(!loop->isRunning());
}
