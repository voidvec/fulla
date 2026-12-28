#pragma once

// Unified coroutine controller trampoline (CR-2.3).
//
// Design guarantees:
//   1. Accepts ONLY a controller member function pointer + by-value forwarded
//      path arguments (lambdas are rejected at compile time to eliminate [&]
//      dangling-reference captures across suspension points).
//   2. Copies every path argument by value into the coroutine frame so
//      references to HttpBinder temporaries never dangle after suspension.
//   3. Guarantees exactly-once HTTP response delivery via OnceResponse.
//   4. Unifies exception handling: try wraps only co_await; std::exception
//      delegates to app().getExceptionHandler() (with a 500 JSON fallback when
//      unregistered, e.g. in tests/embedders); non-std::exception logs and
//      returns the same 500 JSON fallback.

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/utils/coroutine.h>
#include <fulla/drogon/observability/RequestContextHelper.h>
#include <json/json.h>
#include <trantor/utils/Logger.h>

#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

namespace fulla::drogon::coro
{

using HttpCallback = std::function<void(const ::drogon::HttpResponsePtr &)>;

/// Exactly-once response wrapper for coroutine handlers (R16).
class OnceResponse
{
  public:
    explicit OnceResponse(HttpCallback &&cb) : cb_(std::move(cb))
    {
    }

    bool respond(const ::drogon::HttpResponsePtr &resp) noexcept
    {
        if (responded_.exchange(true, std::memory_order_acq_rel))
        {
            return false;
        }
        if (cb_)
        {
            try
            {
                cb_(resp);
            }
            catch (const std::exception &ex)
            {
                LOG_ERROR << "OnceResponse: response callback threw: " << ex.what();
            }
            catch (...)
            {
                LOG_ERROR << "OnceResponse: response callback threw unknown exception";
            }
        }
        return true;
    }

    bool hasResponded() const noexcept
    {
        return responded_.load(std::memory_order_acquire);
    }

  private:
    std::atomic<bool> responded_{false};
    HttpCallback cb_;
};

namespace detail
{

inline ::drogon::HttpResponsePtr makeFallback500Response()
{
    Json::Value body;
    body["error"] = "server_error";
    body["error_description"] = "Internal server error";
    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(body);
    resp->setStatusCode(::drogon::k500InternalServerError);
    return resp;
}

inline void handleCoroException(
  const std::exception &ex,
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<OnceResponse> &once
)
{
    const auto &handler = ::drogon::app().getExceptionHandler();
    if (handler)
    {
        try
        {
            handler(ex, req, [once](const ::drogon::HttpResponsePtr &resp) {
                once->respond(resp ? resp : makeFallback500Response());
            });
            return;
        }
        catch (...)
        {
            LOG_ERROR << "CoroTrampoline: exception handler itself threw on path: "
                      << (req ? req->path() : "<null>");
        }
    }
    LOG_ERROR << "CoroTrampoline: unhandled std::exception (" << ex.what()
              << ") on path: " << (req ? req->path() : "<null>");
    once->respond(makeFallback500Response());
}

}  // namespace detail

/// Dispatch a controller coroutine member returning drogon::Task<HttpResponsePtr>.
/// Path parameters are explicitly copied by value into the coroutine frame.
template <typename Ctrl, typename... MethodParams, typename... CallArgs>
void dispatchCoro(
  const ::drogon::HttpRequestPtr &req,
  HttpCallback &&callback,
  ::drogon::Task<::drogon::HttpResponsePtr> (Ctrl::*method)(
    const ::drogon::HttpRequestPtr &,
    MethodParams...
  ),
  Ctrl *ctrl,
  CallArgs &&...args
)
{
    static_assert(
      sizeof...(MethodParams) == sizeof...(CallArgs),
      "dispatchCoro argument count must match controller coroutine method parameters"
    );

    auto once = std::make_shared<OnceResponse>(std::move(callback));
    auto ownedArgs = std::make_tuple(std::decay_t<CallArgs>(std::forward<CallArgs>(args))...);

    // H-5: tag request on the calling IO thread before async_run so
    // PostHandlingAdvice always observes the attribute via happens-before.
    fulla::drogon::observability::markRequestCoroDispatched(req);

    ::drogon::async_run(
      [req, once, method, ctrl, ownedArgs = std::move(ownedArgs)]() mutable -> ::drogon::Task<> {
          ::drogon::HttpResponsePtr resp;
          try
          {
              resp = co_await std::apply(
                [ctrl, method, &req](auto &...unpacked) -> ::drogon::Task<::drogon::HttpResponsePtr> {
                    return (ctrl->*method)(req, unpacked...);
                },
                ownedArgs
              );
          }
          catch (const std::exception &ex)
          {
              detail::handleCoroException(ex, req, once);
              co_return;
          }
          catch (...)
          {
              LOG_ERROR << "CoroTrampoline: unhandled non-std exception on path: "
                        << (req ? req->path() : "<null>");
              once->respond(detail::makeFallback500Response());
              co_return;
          }

          once->respond(resp ? resp : detail::makeFallback500Response());
      }
    );
}

}  // namespace fulla::drogon::coro
