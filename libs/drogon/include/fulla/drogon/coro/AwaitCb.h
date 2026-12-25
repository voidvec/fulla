#pragma once

// Generic callback-to-coroutine bridge (CR-3.2).
//
// Design guarantees (per ADR-0017 and roadmap CR-3.2 / R16 / R20):
//   1. Lock-free 3-phase atomic state machine + `bool await_suspend`:
//      if the underlying callback completes synchronously (e.g. cache hit or
//      storage-memory) before `await_suspend` returns, `await_suspend` returns
//      `false` to skip suspension without re-entering `handle.resume()`
//      (prevents unbounded stack growth on synchronous hot loops).
//   2. Exactly-once completion (`claimed_` atomic exchange): when a timeout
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
    explicit CallbackBridgeAwaiter(StartFn &&startFn)
      : state_(std::make_shared<detail::AwaitCbState<T>>()),
        startFn_(std::forward<StartFn>(startFn))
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
/// Races `startFn` against a timer scheduled on `loop`. Whichever completes
/// first resumes the coroutine; the late competitor is atomically dropped with
/// no UAF even after the coroutine frame has been destroyed.
template <typename T, typename StartFn, typename TimeoutFn>
[[nodiscard]] auto await_cb_with_timeout(
  trantor::EventLoop *loop,
  double timeoutSeconds,
  StartFn &&startFn,
  TimeoutFn &&onTimeout
)
{
    static_assert(
      !std::is_reference_v<T> && !std::is_void_v<T>,
      "await_cb_with_timeout<T> requires a non-void value type T"
    );
    auto wrapped = [loop,
                    timeoutSeconds,
                    start = std::forward<StartFn>(startFn),
                    timeoutFactory = std::forward<TimeoutFn>(onTimeout)](
                     std::function<void(T)> &&cb
                   ) mutable {
        auto sharedCb = std::make_shared<std::function<void(T)>>(std::move(cb));
        auto fired = std::make_shared<std::atomic<bool>>(false);
        trantor::TimerId timerId = 0;
        const bool hasTimer = (loop != nullptr && timeoutSeconds > 0.0);
        if (hasTimer)
        {
            timerId = loop->runAfter(
              timeoutSeconds,
              [sharedCb, fired, timeoutFactory]() {
                  if (!fired->exchange(true, std::memory_order_acq_rel))
                  {
                      (*sharedCb)(timeoutFactory());
                  }
              }
            );
        }
        start([sharedCb, fired, loop, hasTimer, timerId](T v) {
            if (!fired->exchange(true, std::memory_order_acq_rel))
            {
                if (hasTimer)
                {
                    loop->invalidateTimer(timerId);
                }
                (*sharedCb)(std::move(v));
            }
        });
    };
    return await_cb<T>(std::move(wrapped));
}

}  // namespace fulla::drogon::coro
