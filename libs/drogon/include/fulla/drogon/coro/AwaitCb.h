#pragma once

// Generic callback-to-coroutine bridge (CR-3.2).
//
// Design guarantees (per ADR-0017 and roadmap CR-3.2 / R16 / R20):
//   1. Lock-free 3-phase atomic state machine + `bool await_suspend`:
//      if the underlying callback completes synchronously (e.g. cache hit or
//      storage-memory) before `await_suspend` returns, `await_suspend` returns
//      `false` to skip suspension without re-entering `handle.resume()`
//      (prevents unbounded stack growth on synchronous hot loops).
//   2. Exactly-once completion (`claimed` atomic exchange): when a timeout
//      timer races with a late business callback, the loser is silently
//      dropped while `std::shared_ptr<State>` keeps the control block alive
//      even after the coroutine frame has already been destroyed (zero UAF).
//   3. By-value result transfer only (`static_assert(!std::is_reference_v<T>)`)
//      aligned with #2640 and `fulla::common::coro::Task<T>`.
//   4. Works with both `drogon::Task<R>` and `fulla::common::coro::Task<R>`.

#include <trantor/net/EventLoop.h>

#include <atomic>
#include <coroutine>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace fulla::drogon::coro
{

namespace detail
{

enum class AwaitPhase : int
{
    kPending = 0,
    kSuspended = 1,
    kCompleted = 2,
};

template <typename T>
struct AwaitCbState
{
    static_assert(
      !std::is_reference_v<T>,
      "await_cb<T> forbids reference types; return by value"
    );

    std::atomic<bool> claimed{false};
    std::atomic<int> phase{static_cast<int>(AwaitPhase::kPending)};
    std::coroutine_handle<> handle{};
    std::optional<T> value;
    std::exception_ptr exception;

    void completeValue(T v) noexcept
    {
        if (claimed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        try
        {
            value.emplace(std::move(v));
        }
        catch (...)
        {
            exception = std::current_exception();
        }
        finishAndMaybeResume();
    }

    void completeException(std::exception_ptr ep) noexcept
    {
        if (claimed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        exception = std::move(ep);
        finishAndMaybeResume();
    }

    void finishAndMaybeResume() noexcept
    {
        const int prev =
          phase.exchange(static_cast<int>(AwaitPhase::kCompleted), std::memory_order_acq_rel);
        if (prev == static_cast<int>(AwaitPhase::kSuspended) && handle)
        {
            handle.resume();
        }
    }
};

template <>
struct AwaitCbState<void>
{
    std::atomic<bool> claimed{false};
    std::atomic<int> phase{static_cast<int>(AwaitPhase::kPending)};
    std::coroutine_handle<> handle{};
    std::exception_ptr exception;

    void completeVoid() noexcept
    {
        if (claimed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        finishAndMaybeResume();
    }

    void completeException(std::exception_ptr ep) noexcept
    {
        if (claimed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        exception = std::move(ep);
        finishAndMaybeResume();
    }

    void finishAndMaybeResume() noexcept
    {
        const int prev =
          phase.exchange(static_cast<int>(AwaitPhase::kCompleted), std::memory_order_acq_rel);
        if (prev == static_cast<int>(AwaitPhase::kSuspended) && handle)
        {
            handle.resume();
        }
    }
};

}  // namespace detail

template <typename T, typename StartFn>
class [[nodiscard]] CallbackBridgeAwaiter
{
    static_assert(
      !std::is_reference_v<T>,
      "await_cb<T> forbids reference types; return by value"
    );

  public:
    explicit CallbackBridgeAwaiter(StartFn startFn)
      : state_(std::make_shared<detail::AwaitCbState<T>>()),
        startFn_(std::move(startFn))
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    bool await_suspend(std::coroutine_handle<> h)
    {
        state_->handle = h;
        try
        {
            if constexpr (std::is_void_v<T>)
            {
                auto state = state_;
                std::function<void()> cb = [state]() { state->completeVoid(); };
                startFn_(std::move(cb));
            }
            else
            {
                auto state = state_;
                std::function<void(T)> cb = [state](T v) { state->completeValue(std::move(v)); };
                startFn_(std::move(cb));
            }
        }
        catch (...)
        {
            state_->completeException(std::current_exception());
        }

        int expected = static_cast<int>(detail::AwaitPhase::kPending);
        // If callback already completed synchronously, CAS fails and we return
        // false to resume immediately without re-entering handle.resume().
        return state_->phase.compare_exchange_strong(
          expected,
          static_cast<int>(detail::AwaitPhase::kSuspended),
          std::memory_order_acq_rel,
          std::memory_order_acquire
        );
    }

    T await_resume()
    {
        if (state_->exception)
        {
            std::rethrow_exception(state_->exception);
        }
        if constexpr (!std::is_void_v<T>)
        {
            return std::move(*state_->value);
        }
    }

  private:
    std::shared_ptr<detail::AwaitCbState<T>> state_;
    StartFn startFn_;
};

/// Timeout-bounded awaiter that routes exceptions from both `startFn` and
/// `timeoutFactory` back into the awaiting coroutine (never escaping to the
/// EventLoop) and cancels the timer on early business completion or sync throw.
template <typename T, typename StartFn, typename TimeoutFn>
class [[nodiscard]] TimeoutCallbackBridgeAwaiter
{
    static_assert(
      !std::is_reference_v<T> && !std::is_void_v<T>,
      "await_cb_with_timeout<T> requires a non-void value type T"
    );

  public:
    TimeoutCallbackBridgeAwaiter(
      trantor::EventLoop *loop,
      double timeoutSeconds,
      StartFn startFn,
      TimeoutFn timeoutFn
    )
      : state_(std::make_shared<detail::AwaitCbState<T>>()),
        loop_(loop),
        timeoutSeconds_(timeoutSeconds),
        startFn_(std::move(startFn)),
        timeoutFactory_(std::make_shared<TimeoutFn>(std::move(timeoutFn)))
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    bool await_suspend(std::coroutine_handle<> h)
    {
        state_->handle = h;
        const bool hasTimer = (loop_ != nullptr && timeoutSeconds_ > 0.0);
        trantor::TimerId timerId = 0;

        if (hasTimer)
        {
            auto state = state_;
            auto factory = timeoutFactory_;
#if defined(_MSC_VER)
// C4702: when a test's timeoutFactory always throws, MSVC flags the lambda
// epilogue as unreachable under /W4 /WX. The code is reachable for other T.
#pragma warning(push)
#pragma warning(disable : 4702)
#endif
            timerId = loop_->runAfter(
              timeoutSeconds_,
              [state, factory]() {
                  try
                  {
                      state->completeValue((*factory)());
                  }
                  catch (...)
                  {
                      state->completeException(std::current_exception());
                  }
              }
            );
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        }

        try
        {
            auto state = state_;
            trantor::EventLoop *loop = loop_;
            std::function<void(T)> cb = [state, loop, hasTimer, timerId](T v) {
                if (hasTimer)
                {
                    loop->invalidateTimer(timerId);
                }
                state->completeValue(std::move(v));
            };
            startFn_(std::move(cb));
        }
        catch (...)
        {
            if (hasTimer)
            {
                loop_->invalidateTimer(timerId);
            }
            state_->completeException(std::current_exception());
        }

        int expected = static_cast<int>(detail::AwaitPhase::kPending);
        return state_->phase.compare_exchange_strong(
          expected,
          static_cast<int>(detail::AwaitPhase::kSuspended),
          std::memory_order_acq_rel,
          std::memory_order_acquire
        );
    }

    T await_resume()
    {
        if (state_->exception)
        {
            std::rethrow_exception(state_->exception);
        }
        return std::move(*state_->value);
    }

  private:
    std::shared_ptr<detail::AwaitCbState<T>> state_;
    trantor::EventLoop *loop_;
    double timeoutSeconds_;
    StartFn startFn_;
    std::shared_ptr<TimeoutFn> timeoutFactory_;
};

/// Bridge an async callback-based operation returning `T` (or `void`) into a
/// C++20 awaitable.
///
/// `startFn` must accept `std::function<void(T)> &&` (or `std::function<void()> &&`
/// when `T` is `void`) and invoke it once (synchronously or asynchronously).
template <typename T, typename StartFn>
[[nodiscard]] auto await_cb(StartFn &&startFn)
{
    return CallbackBridgeAwaiter<T, std::decay_t<StartFn>>(std::forward<StartFn>(startFn));
}

/// Timeout-bounded variant of `await_cb<T>`.
///
/// Races `startFn` against a timer scheduled on `loop`. Caller must ensure
/// `loop` outlives all in-flight callbacks (e.g. `app().getLoop()`).
template <typename T, typename StartFn, typename TimeoutFn>
[[nodiscard]] auto await_cb_with_timeout(
  trantor::EventLoop *loop,
  double timeoutSeconds,
  StartFn &&startFn,
  TimeoutFn &&onTimeout
)
{
    return TimeoutCallbackBridgeAwaiter<T, std::decay_t<StartFn>, std::decay_t<TimeoutFn>>(
      loop,
      timeoutSeconds,
      std::forward<StartFn>(startFn),
      std::forward<TimeoutFn>(onTimeout)
    );
}

}  // namespace fulla::drogon::coro
