#pragma once

// Framework-neutral C++20 lazy coroutine Task<T> for Fulla Domain libraries
// (libs/common, libs/oauth2, libs/identity) — CR-2.1 / D7.
//
// Design contract:
//   - Zero Drogon dependency (depends only on standard C++20 <coroutine>).
//   - Lazy execution (initial_suspend = suspend_always) with symmetric transfer
//     on completion (O(1) stack depth across arbitrarily deep synchronous loops).
//   - Reference specializations Task<T&> are explicitly forbidden via static_assert.
//   - Safe destruction: destroying an unawaited or suspended Task cleanly
//     destroys its coroutine frame without leaking or UB.
//   - Interoperable with drogon::Task<T> in both directions via standard
//     co_await protocol. Concurrency combinators (when_all) live in the
//     Adapter layer, not here.

#include <coroutine>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>

namespace fulla::common::coro
{

template <typename T = void>
class [[nodiscard]] Task
{
    static_assert(!std::is_reference_v<T>,
                  "fulla::common::coro::Task<T&> is forbidden; return by value or pointer");

  public:
    struct promise_type
    {
        std::optional<T> value_;
        std::exception_ptr exception_;
        std::coroutine_handle<> continuation_{std::noop_coroutine()};

        Task get_return_object() noexcept
        {
            return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept
        {
            return {};
        }

        struct FinalAwaiter
        {
            bool await_ready() const noexcept
            {
                return false;
            }

            std::coroutine_handle<> await_suspend(
              std::coroutine_handle<promise_type> h
            ) noexcept
            {
                auto cont = h.promise().continuation_;
                return cont ? cont : std::noop_coroutine();
            }

            void await_resume() const noexcept
            {
            }
        };

        FinalAwaiter final_suspend() noexcept
        {
            return {};
        }

        template <typename U>
        void return_value(U &&val) noexcept(std::is_nothrow_constructible_v<T, U &&>)
        {
            value_.emplace(std::forward<U>(val));
        }

        void unhandled_exception() noexcept
        {
            exception_ = std::current_exception();
        }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    Task() noexcept = default;
    explicit Task(handle_type h) noexcept : handle_(h)
    {
    }

    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, nullptr))
    {
    }

    Task &operator=(Task &&other) noexcept
    {
        if (this != &other)
        {
            if (handle_)
                handle_.destroy();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;

    ~Task()
    {
        if (handle_)
            handle_.destroy();
    }

    bool valid() const noexcept
    {
        return handle_ != nullptr;
    }

    bool done() const noexcept
    {
        return !handle_ || handle_.done();
    }

    struct Awaiter
    {
        handle_type handle_;

        bool await_ready() const noexcept
        {
            return !handle_ || handle_.done();
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiting) noexcept
        {
            handle_.promise().continuation_ = awaiting;
            return handle_;
        }

        T await_resume()
        {
            auto &p = handle_.promise();
            if (p.exception_)
                std::rethrow_exception(p.exception_);
            return std::move(*p.value_);
        }
    };

    Awaiter operator co_await() && noexcept
    {
        return Awaiter{handle_};
    }

    Awaiter operator co_await() & noexcept
    {
        return Awaiter{handle_};
    }

  private:
    handle_type handle_{nullptr};
};

template <>
class [[nodiscard]] Task<void>
{
  public:
    struct promise_type
    {
        std::exception_ptr exception_;
        std::coroutine_handle<> continuation_{std::noop_coroutine()};

        Task<void> get_return_object() noexcept
        {
            return Task<void>{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept
        {
            return {};
        }

        struct FinalAwaiter
        {
            bool await_ready() const noexcept
            {
                return false;
            }

            std::coroutine_handle<> await_suspend(
              std::coroutine_handle<promise_type> h
            ) noexcept
            {
                auto cont = h.promise().continuation_;
                return cont ? cont : std::noop_coroutine();
            }

            void await_resume() const noexcept
            {
            }
        };

        FinalAwaiter final_suspend() noexcept
        {
            return {};
        }

        void return_void() noexcept
        {
        }

        void unhandled_exception() noexcept
        {
            exception_ = std::current_exception();
        }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    Task() noexcept = default;
    explicit Task(handle_type h) noexcept : handle_(h)
    {
    }

    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, nullptr))
    {
    }

    Task &operator=(Task &&other) noexcept
    {
        if (this != &other)
        {
            if (handle_)
                handle_.destroy();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;

    ~Task()
    {
        if (handle_)
            handle_.destroy();
    }

    bool valid() const noexcept
    {
        return handle_ != nullptr;
    }

    bool done() const noexcept
    {
        return !handle_ || handle_.done();
    }

    struct Awaiter
    {
        handle_type handle_;

        bool await_ready() const noexcept
        {
            return !handle_ || handle_.done();
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiting) noexcept
        {
            handle_.promise().continuation_ = awaiting;
            return handle_;
        }

        void await_resume()
        {
            auto &p = handle_.promise();
            if (p.exception_)
                std::rethrow_exception(p.exception_);
        }
    };

    Awaiter operator co_await() && noexcept
    {
        return Awaiter{handle_};
    }

    Awaiter operator co_await() & noexcept
    {
        return Awaiter{handle_};
    }

  private:
    handle_type handle_{nullptr};
};

}  // namespace fulla::common::coro
