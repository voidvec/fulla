// CR-2.1 & CR-2.5: Drogon <-> fulla::common::coro::Task<T> interoperability,
// when_all fast-error/slow-success lifetime safety, and #2640 CallbackAwaiter
// by-value return verification.

#include <fulla/common/coro/Task.h>

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace
{

using fulla::common::coro::Task;

Task<std::string> neutralLeaf(std::string prefix)
{
    co_return prefix + "-from-neutral";
}

Task<void> neutralVoidLeaf(std::atomic<bool> &flag)
{
    flag.store(true);
    co_return;
}

Task<int> neutralThrowingLeaf()
{
    throw std::runtime_error("neutral-boom");
    co_return 0;
}

drogon::Task<int> drogonLeaf(int v)
{
    co_return v * 2;
}

drogon::Task<int> drogonThrowingLeaf()
{
    throw std::runtime_error("drogon-boom");
    co_return 0;
}

}  // namespace

DROGON_TEST(Unit_P0_CoroInterop_DrogonAwaitsNeutralTask_ReturnsValue)
{
    auto coro = []() -> drogon::Task<std::string> {
        std::atomic<bool> flag{false};
        co_await neutralVoidLeaf(flag);
        auto s = co_await neutralLeaf("drogon");
        co_return flag.load() ? s : std::string("bad");
    };

    const std::string res = drogon::sync_wait(coro());
    CHECK(res == "drogon-from-neutral");
}

DROGON_TEST(Unit_P0_CoroInterop_NeutralAwaitsDrogonTask_PropagatesException)
{
    auto neutralOuter = []() -> Task<int> {
        int a = co_await drogonLeaf(21);
        co_return a;
    };
    auto driverOk = [&]() -> drogon::Task<int> { co_return co_await neutralOuter(); };
    CHECK(drogon::sync_wait(driverOk()) == 42);

    // Exception from neutral -> drogon
    bool caughtNeutral = false;
    try
    {
        auto driverErr = []() -> drogon::Task<int> { co_return co_await neutralThrowingLeaf(); };
        (void)drogon::sync_wait(driverErr());
    }
    catch (const std::runtime_error &e)
    {
        caughtNeutral = std::string(e.what()) == "neutral-boom";
    }
    CHECK(caughtNeutral);

    // Exception from drogon -> neutral -> drogon
    bool caughtDrogon = false;
    try
    {
        auto neutralWrap = []() -> Task<int> { co_return co_await drogonThrowingLeaf(); };
        auto driverErr2 = [&]() -> drogon::Task<int> { co_return co_await neutralWrap(); };
        (void)drogon::sync_wait(driverErr2());
    }
    catch (const std::runtime_error &e)
    {
        caughtDrogon = std::string(e.what()) == "drogon-boom";
    }
    CHECK(caughtDrogon);
}

DROGON_TEST(Unit_P0_CoroInterop_WhenAllFastErrorSlowSuccess_WaitsForBothWithoutUaf)
{
    // CR-2.1 requirement: when_all with one fast-throwing child and one slow
    // succeeding child must NOT resume early or destroy the slow child's state
    // before it completes (no UAF).
    auto slowCompleted = std::make_shared<std::atomic<bool>>(false);
    auto *loop = drogon::app().getIOLoop(0);

    auto fastErr = [loop]() -> drogon::Task<int> {
        co_await drogon::sleepCoro(loop, std::chrono::milliseconds(5));
        throw std::runtime_error("fast-child-error");
        co_return 1;
    };

    auto slowOk = [loop, slowCompleted]() -> drogon::Task<int> {
        co_await drogon::sleepCoro(loop, std::chrono::milliseconds(40));
        slowCompleted->store(true);
        co_return 2;
    };

    bool caught = false;
    bool slowFinishedBeforeResume = false;
    try
    {
        auto combined = [&]() -> drogon::Task<void> {
            (void)co_await drogon::when_all(fastErr(), slowOk());
        };
        drogon::sync_wait(combined());
    }
    catch (const std::runtime_error &e)
    {
        caught = std::string(e.what()) == "fast-child-error";
        slowFinishedBeforeResume = slowCompleted->load();
    }

    CHECK(caught);
    CHECK(slowFinishedBeforeResume);
}

DROGON_TEST(Unit_P0_CoroInterop_CallbackAwaiter2640_ReturnsByValue)
{
    // CR-2.5 requirement: compile-time proof that upstream #2640 (50746249)
    // backport is active — CallbackAwaiter<T>::await_resume() returns T by
    // value, NOT const T& (which caused UAF on temporary awaiters).
    using ResumeRet = decltype(std::declval<drogon::CallbackAwaiter<std::string>>().await_resume());
    static_assert(!std::is_reference_v<ResumeRet>,
                  "Drogon #2640 patch missing: CallbackAwaiter::await_resume() must return by value");
    static_assert(std::is_same_v<ResumeRet, std::string>,
                  "CallbackAwaiter<std::string>::await_resume() must return std::string");

    struct ValueAwaiter : public drogon::CallbackAwaiter<std::string>
    {
        void await_suspend(std::coroutine_handle<> h)
        {
            setValue(std::string("patched-2640-value"));
            h.resume();
        }
    };

    auto coro = []() -> drogon::Task<std::string> {
        // Safe even when bound to const auto& because await_resume() returns
        // a prvalue materializing a lifetime-extended temporary.
        const auto &val = co_await ValueAwaiter{};
        co_return val;
    };

    CHECK(drogon::sync_wait(coro()) == "patched-2640-value");
}
