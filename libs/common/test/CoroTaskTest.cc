// CR-2.1: Framework-neutral fulla::common::coro::Task<T> contract tests.
// Pure C++20 + GTest, zero Drogon dependency.

#include <fulla/common/coro/Task.h>

#include <gtest/gtest.h>

#include <atomic>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace
{

using fulla::common::coro::Task;

// Minimal synchronous driver for pure Domain-layer Task<T> tests (no EventLoop).
template <typename T>
struct SyncRunner
{
    struct promise_type
    {
        std::optional<T> value;
        std::exception_ptr ex;
        bool finished = false;

        SyncRunner get_return_object()
        {
            return SyncRunner{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept
        {
            finished = true;
            return {};
        }
        void return_value(T v) { value.emplace(std::move(v)); }
        void unhandled_exception() { ex = std::current_exception(); }
    };

    std::coroutine_handle<promise_type> h;
    ~SyncRunner()
    {
        if (h)
            h.destroy();
    }
    T result()
    {
        if (h.promise().ex)
            std::rethrow_exception(h.promise().ex);
        return std::move(*h.promise().value);
    }
};

template <typename T>
T syncRun(Task<T> task)
{
    auto runner = [](Task<T> t) -> SyncRunner<T> { co_return co_await std::move(t); }(std::move(task));
    return runner.result();
}

void syncRunVoid(Task<void> task)
{
    struct VoidRunner
    {
        struct promise_type
        {
            std::exception_ptr ex;
            VoidRunner get_return_object()
            {
                return VoidRunner{std::coroutine_handle<promise_type>::from_promise(*this)};
            }
            std::suspend_never initial_suspend() noexcept { return {}; }
            std::suspend_always final_suspend() noexcept { return {}; }
            void return_void() noexcept {}
            void unhandled_exception() { ex = std::current_exception(); }
        };
        std::coroutine_handle<promise_type> h;
        ~VoidRunner()
        {
            if (h)
                h.destroy();
        }
    };
    auto r = [](Task<void> t) -> VoidRunner { co_await std::move(t); }(std::move(task));
    if (r.h.promise().ex)
        std::rethrow_exception(r.h.promise().ex);
}

Task<int> returnSyncInt(int v)
{
    co_return v;
}

Task<std::string> returnSyncString(std::string s)
{
    co_return s + "-ok";
}

Task<void> voidStep(std::atomic<int> &counter)
{
    counter.fetch_add(1);
    co_return;
}

Task<int> throwingTask()
{
    throw std::runtime_error("domain-coro-boom");
    co_return 0;
}

TEST(CoroTaskTest, LazyDestructionHasNoSideEffects)
{
    std::atomic<int> sideEffects{0};
    {
        Task<void> unawaited = voidStep(sideEffects);
        EXPECT_TRUE(unawaited.valid());
        EXPECT_FALSE(unawaited.done());
    }
    EXPECT_EQ(sideEffects.load(), 0);
}

TEST(CoroTaskTest, ValueAndVoidReturnWork)
{
    EXPECT_EQ(syncRun(returnSyncInt(42)), 42);
    EXPECT_EQ(syncRun(returnSyncString("fulla")), "fulla-ok");

    std::atomic<int> counter{0};
    syncRunVoid(voidStep(counter));
    EXPECT_EQ(counter.load(), 1);
}

TEST(CoroTaskTest, ExceptionPropagatesToCaller)
{
    EXPECT_THROW(static_cast<void>(syncRun(throwingTask())), std::runtime_error);
}

TEST(CoroTaskTest, TenThousandSynchronousHitsDoNotOverflowStack)
{
    // CR-2.1 requirement: 10,000 consecutive synchronous co_await iterations
    // must run in O(1) stack depth via symmetric transfer.
    auto loopTask = []() -> Task<int> {
        int sum = 0;
        for (int i = 0; i < 10000; ++i)
        {
            sum += co_await returnSyncInt(1);
        }
        co_return sum;
    };

    EXPECT_EQ(syncRun(loopTask()), 10000);
}

}  // namespace
