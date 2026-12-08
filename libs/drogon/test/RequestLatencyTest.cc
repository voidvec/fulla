#include "../src/observability/RequestLatency.h"
#include "../src/observability/ControllerLatency.h"

#include <fulla/common/testing/FakeMetrics.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ::fulla::common::testing::FakeMetrics;
using ::fulla::drogon::observability::detail::withRequestLatency;

TEST(RequestLatency, CopiesShareOneObservationAndForwardEveryReference)
{
    auto metrics = std::make_shared<FakeMetrics>();
    const std::string response = "owned-response";
    std::atomic<int> calls{0};
    std::atomic<int> wrongReferences{0};
    std::function<void(const std::string &)> original = [&](const std::string &value) {
        if (&value != &response)
            ++wrongReferences;
        ++calls;
    };
    auto wrapped = withRequestLatency(metrics, "token", "postgres", std::move(original));
    std::vector<std::thread> threads;
    for (int i = 0; i != 8; ++i)
        threads.emplace_back([copy = wrapped, &response] {
            for (int n = 0; n != 8; ++n)
                copy(response);
        });
    for (auto &thread : threads)
        thread.join();
    EXPECT_EQ(calls.load(), 64);
    EXPECT_EQ(wrongReferences.load(), 0);
    ASSERT_EQ(metrics->count(), 1u);
    const auto &sample = metrics->samples().front();
    EXPECT_EQ(sample.kind, FakeMetrics::Kind::Histogram);
    EXPECT_EQ(sample.name, "oauth2_latency_seconds");
    ASSERT_EQ(sample.labels.size(), 3u);
    EXPECT_EQ(sample.labels.at("operation"), "token");
    EXPECT_EQ(sample.labels.at("storage"), "postgres");
    EXPECT_EQ(sample.labels.at("status_class"), "na");
    EXPECT_TRUE(std::isfinite(sample.value));
    EXPECT_GE(sample.value, 0);
}

TEST(RequestLatency, DoesNotObserveDestructionAndKeepsMetricsAlive)
{
    auto metrics = std::make_shared<FakeMetrics>();
    std::function<void(int)> original = [](int) {};
    {
        auto unused = withRequestLatency(metrics, "login", "memory", std::move(original));
    }
    EXPECT_EQ(metrics->count(), 0u);
    std::weak_ptr<FakeMetrics> weak = metrics;
    original = [](int) {};
    auto first = withRequestLatency(metrics, "login", "memory", std::move(original));
    original = [](int) {};
    auto second = withRequestLatency(metrics, "login", "memory", std::move(original));
    first(1);
    second(2);
    EXPECT_EQ(metrics->count(), 2u);
    metrics.reset();
    EXPECT_FALSE(weak.expired());
    first = {};
    EXPECT_FALSE(weak.expired());
    second = {};
    EXPECT_TRUE(weak.expired());
}

TEST(RequestLatency, InvalidMetadataAndMissingEmitterKeepTheOriginalCallback)
{
    auto metrics = std::make_shared<FakeMetrics>();
    int sum = 0;
    for (int kind = 0; kind != 3; ++kind)
    {
        std::function<void(int)> original = [&](int value) { sum += value; };
        auto wrapped = withRequestLatency(kind == 0 ? nullptr : metrics,
          kind == 1 ? "user-123" : "token", kind == 2 ? "tenant-123" : "memory",
          std::move(original));
        wrapped(7);
    }
    EXPECT_EQ(sum, 21);
    EXPECT_EQ(metrics->count(), 0u);
}

class ThrowingMetrics final : public FakeMetrics
{
  public:
    void observeHistogram(const std::string &, const ::fulla::common::ports::MetricLabels &, double) override
    {
        throw std::runtime_error("backend unavailable");
    }
};

TEST(RequestLatency, MetricFailureForwardsAndOriginalCallbackExceptionsRemainVisible)
{
    auto throwing = std::make_shared<ThrowingMetrics>();
    int calls = 0;
    std::function<void(int)> original = [&](int value) { calls += value; };
    auto wrapped = withRequestLatency(throwing, "revoke", "unknown", std::move(original));
    EXPECT_NO_THROW(wrapped(3));
    EXPECT_EQ(calls, 3);
    auto metrics = std::make_shared<FakeMetrics>();
    original = [](int) { throw std::logic_error("original callback error"); };
    auto failed = withRequestLatency(metrics, "revoke", "unknown", std::move(original));
    EXPECT_THROW(failed(0), std::logic_error);
    EXPECT_THROW(failed(0), std::logic_error);
    EXPECT_EQ(metrics->count(), 1u);
}

struct CopyFailure
{
    std::shared_ptr<bool> fail;
    std::shared_ptr<int> calls;
    CopyFailure(std::shared_ptr<bool> shouldFail, std::shared_ptr<int> count) :
        fail(std::move(shouldFail)), calls(std::move(count))
    {
    }
    CopyFailure(const CopyFailure &other) : fail(other.fail), calls(other.calls)
    {
        if (*fail)
            throw std::runtime_error("callback copy failed");
    }
    void operator()(int value) const
    {
        *calls += value;
    }
};

TEST(RequestLatency, CallbackCopyFailureReturnsTheStillUsableOriginal)
{
    auto metrics = std::make_shared<FakeMetrics>();
    auto fail = std::make_shared<bool>(false);
    auto calls = std::make_shared<int>(0);
    std::function<void(int)> original = CopyFailure(fail, calls);
    *fail = true;
    auto wrapped = withRequestLatency(metrics, "introspect", "redis", std::move(original));
    ASSERT_TRUE(wrapped);
    EXPECT_NO_THROW(wrapped(5));
    EXPECT_EQ(*calls, 5);
    EXPECT_EQ(metrics->count(), 0u);
}

TEST(RequestLatencyBridge, BeforeStartupKeepsTheOriginalResponseWithoutPluginLookup)
{
    ASSERT_FALSE(::drogon::app().isRunning());
    const auto response = ::drogon::HttpResponse::newHttpResponse();
    int calls = 0;
    ::fulla::drogon::observability::detail::HttpResponseCallback original =
      [&](const ::drogon::HttpResponsePtr &value) {
          EXPECT_EQ(value, response);
          ++calls;
      };
    original = ::fulla::drogon::observability::detail::observeControllerRequest(
      nullptr, "token", std::move(original)
    );
    EXPECT_NO_THROW(original(response));
    EXPECT_EQ(calls, 1);
}

TEST(RequestLatency, HttpResponseMapsStatusCodeToBoundedStatusClass)
{
    auto metrics = std::make_shared<FakeMetrics>();
    const std::vector<std::pair<::drogon::HttpStatusCode, std::string>> cases{
      {::drogon::k200OK, "2xx"},
      {::drogon::k302Found, "3xx"},
      {::drogon::k400BadRequest, "4xx"},
      {::drogon::k401Unauthorized, "4xx"},
      {::drogon::k429TooManyRequests, "4xx"},
      {::drogon::k500InternalServerError, "5xx"},
    };
    for (const auto &[code, expectedClass] : cases)
    {
        auto resp = ::drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(code);
        ::fulla::drogon::observability::detail::HttpResponseCallback cb =
          [](const ::drogon::HttpResponsePtr &) {};
        auto wrapped = withRequestLatency(metrics, "token", "postgres", std::move(cb));
        wrapped(resp);
        ASSERT_FALSE(metrics->samples().empty());
        const auto &sample = metrics->samples().back();
        EXPECT_EQ(sample.labels.at("status_class"), expectedClass);
    }
    ::fulla::drogon::observability::detail::HttpResponseCallback nullCb =
      [](const ::drogon::HttpResponsePtr &) {};
    auto wrappedNull = withRequestLatency(metrics, "token", "postgres", std::move(nullCb));
    wrappedNull(nullptr);
    EXPECT_EQ(metrics->samples().back().labels.at("status_class"), "5xx");
}
}  // namespace
