// libs/drogon/test/InProcessListenerGate.h
//
// Readiness gate for fixtures that run drogon::app().run() on a background
// thread and then talk to it over loopback HTTP.
//
// A beginning advice is not a readiness signal. Drogon binds every listener
// while app().run() is still being set up (so app().getListeners() already
// reports the ephemeral port), but HttpAppFrameworkImpl::run() posts ::listen()
// to the listener's own event loop only after the LAST beginning advice has
// returned (ListenerManager::startListening -> TcpServer::start ->
// loop_->runInLoop). A promise resolved from an advice is therefore honoured
// before that deferred ::listen() has run, and a connect landing in that window
// never reaches the server: Linux refuses it at once with
// ReqResult::BadServerAddress; Windows keeps it pending until the listener is
// up.
//
// That race made ClientMetricModeHttp.{Default,Legacy} fail intermittently on
// Linux CI, in well under 0.1 s, with
// "introspect 200 failed: reqResult=3 status=-1 body=<null>".
//
// The gate keeps probing until the server answers HTTP. Only the refused
// connect is retried, so a server that answers wrongly still fails at once.
// The probe targets an unregistered path: any status code proves the listener
// accepted the connection, and no fixture handler runs.

#pragma once

#include <drogon/HttpClient.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpTypes.h>
#include <drogon/drogon.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

namespace fulla::drogon::test
{
// Blocks the calling non-loop thread until the in-process app answers HTTP on
// baseUrl. Returns false, with `error` set, once `timeout` has elapsed or the
// probe fails for a reason other than the deferred-listen race above.
inline bool waitForInProcessListener(
  const std::string &baseUrl,
  std::string &error,
  std::chrono::milliseconds timeout = std::chrono::seconds(10)
)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
    while (std::chrono::steady_clock::now() < deadline)
    {
        auto probe = ::drogon::HttpRequest::newHttpRequest();
        probe->setPath("/fulla-listener-probe");
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        const auto [result, response] = client->sendRequest(probe, remaining);
        if (result == ::drogon::ReqResult::Ok && response)
            return true;
        if (result != ::drogon::ReqResult::BadServerAddress)
        {
            error = "listener probe to " + baseUrl +
                    " ended with ReqResult=" + std::to_string(static_cast<int>(result));
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(10)));
    }
    error = "listener probe to " + baseUrl + " was still refused after " +
            std::to_string(timeout.count()) + " ms";
    return false;
}

}  // namespace fulla::drogon::test
