#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <fulla/drogon/observability/Metrics.h>
#include "../src/adapters/ClientCounterPolicy.h"
#include "InProcessListenerGate.h"
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <drogon/plugins/PromExporter.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
std::string baseUrl;
using Key = std::pair<std::string, std::string>;
using Samples = std::map<Key, double>;
using ClientKey = std::tuple<std::string, std::string, std::string>;
using ClientSamples = std::map<ClientKey, double>;

bool parseClientSamples(const std::string &body, ClientSamples &out)
{
    using namespace ::fulla::drogon::adapters::detail;
    out.clear();
    std::map<std::string, int> types;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("# TYPE ", 0) == 0)
        {
            const auto end = line.find_first_of(" \t", 7);
            const std::string name = line.substr(7, end == std::string::npos ? end : end - 7);
            if (!isClientAggregateFamily(name))
                continue;
            if (line != "# TYPE " + name + " counter" || ++types[name] != 1)
                return false;
            continue;
        }
        const auto nameEnd = line.find_first_of("{ \t");
        const std::string name = line.substr(0, nameEnd);
        if (!isClientAggregateFamily(name))
            continue;
        const auto open = line.find('{');
        const auto close = line.find('}');
        if (open != name.size() || close == std::string::npos || close <= open ||
            close + 1 >= line.size() || (line[close + 1] != ' ' && line[close + 1] != '\t'))
            return false;
        std::map<std::string, std::string> labels;
        const std::string text = line.substr(open + 1, close - open - 1);
        std::size_t pos = 0;
        while (pos < text.size())
        {
            const auto eq = text.find('=', pos);
            if (eq == std::string::npos || eq == pos || eq + 1 >= text.size() || text[eq + 1] != '"')
                return false;
            const auto quote = text.find('"', eq + 2);
            if (quote == std::string::npos)
                return false;
            if (!labels.emplace(text.substr(pos, eq - pos), text.substr(eq + 2, quote - eq - 2)).second)
                return false;
            pos = quote + 1;
            if (pos < text.size())
            {
                if (text[pos] != ',' || ++pos == text.size())
                    return false;
            }
        }
        const auto operation = labels.find("operation");
        if (operation == labels.end() ||
            (operation->second != "introspect" && operation->second != "revoke"))
            return false;
        std::string error;
        if (name == kClientErrorsName)
        {
            const auto found = labels.find("error");
            if (labels.size() != 2u || found == labels.end())
                return false;
            error = found->second;
            if (error != "invalid_client" && error != "unauthorized_client" && error != "other")
                return false;
        }
        else if (labels.size() != 1u)
            return false;
        double value = 0;
        std::istringstream number(line.substr(close + 1));
        if (!(number >> value) || !std::isfinite(value) || value < 0)
            return false;
        number >> std::ws;
        if (!number.eof() || !out.emplace(ClientKey{name, operation->second, error}, value).second)
            return false;
    }
    return types[kClientRequestsName] == 1 && types[kClientErrorsName] == 1 && !out.empty();
}

ClientSamples collectClientSamples(::drogon::plugin::PromExporter &exporter)
{
    using namespace ::fulla::drogon::adapters::detail;
    ClientSamples result;
    for (const auto *name : {kClientRequestsName, kClientErrorsName})
    {
        for (const auto &group : exporter.getCollector(name)->collect())
        {
            std::map<std::string, std::string> labels;
            for (const auto &label : group.metric->labels())
                labels.emplace(label.first, label.second);
            if (group.samples.size() != 1u || labels.count("operation") != 1u)
                return {};
            const auto error = labels.count("error") ? labels.at("error") : "";
            if (!result.emplace(ClientKey{name, labels.at("operation"), error}, group.samples.front().value).second)
                return {};
        }
    }
    return result;
}

bool matchesExpected(const std::string &body, const Samples &expected)
{
    if (body.find("# TYPE oauth2_latency_seconds histogram") == std::string::npos)
        return false;
    Samples actual;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("oauth2_latency_seconds_", 0) != 0)
            continue;
        if (line.find("operation=\"login\"") == std::string::npos ||
            line.find("storage=\"unknown\"") == std::string::npos ||
            line.find("status_class=\"na\"") == std::string::npos)
            return false;
        const auto open = line.find('{');
        const auto close = line.find('}');
        if (open == std::string::npos || close == std::string::npos)
            return false;
        std::string le;
        const auto leStart = line.find("le=\"");
        if (leStart != std::string::npos)
        {
            const auto leEnd = line.find('"', leStart + 4);
            if (leEnd == std::string::npos)
                return false;
            le = line.substr(leStart + 4, leEnd - leStart - 4);
        }
        double value = 0;
        std::istringstream valueStream(line.substr(close + 1));
        if (!(valueStream >> value) || !std::isfinite(value) ||
            !actual.emplace(Key{line.substr(0, open), le}, value).second)
            return false;
    }
    if (actual.size() != expected.size())
        return false;
    for (const auto &sample : expected)
    {
        const auto found = actual.find(sample.first);
        if (found == actual.end() || std::abs(found->second - sample.second) > 1e-9)
            return false;
    }
    return true;
}

TEST(LatencyHistogramExport, RealHttpExportsWithInfoDisabledAtStartup)
{
    ASSERT_GE(::trantor::Logger::logLevel(), ::trantor::Logger::kWarn);
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    ASSERT_NE(exporter, nullptr);
    auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
    auto beforeRequest = ::drogon::HttpRequest::newHttpRequest();
    beforeRequest->setPath("/metrics");
    auto [beforeResult, beforeResponse] = client->sendRequest(beforeRequest, 3);
    ASSERT_EQ(beforeResult, ::drogon::ReqResult::Ok);
    ASSERT_NE(beforeResponse, nullptr);
    ASSERT_EQ(beforeResponse->statusCode(), ::drogon::k200OK);
    ASSERT_EQ(beforeResponse->body().find("oauth2_latency_seconds"), std::string::npos);

    ::fulla::drogon::adapters::DrogonMetrics first;
    ::fulla::drogon::adapters::DrogonMetrics second;
    const ::fulla::common::ports::MetricLabels labels{
      {"operation", "login"}, {"storage", "unknown"}, {"status_class", "na"}
    };
    first.observeHistogram("oauth2_latency_seconds", labels, 0.001);
    second.observeHistogram("oauth2_latency_seconds", labels, 0.1);
    second.observeHistogram("oauth2_latency_seconds", labels, 11);
    const auto collector = exporter->getCollector("oauth2_latency_seconds");
    ASSERT_NE(collector, nullptr);
    const auto groups = collector->collect();
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups.front().samples.size(), 15u);

    Samples expected;
    const std::vector<double> buckets{
      0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10
    };
    for (const double bucket : buckets)
        expected[{"oauth2_latency_seconds_bucket", std::to_string(bucket)}] = bucket < 0.1 ? 1 : 2;
    expected[{"oauth2_latency_seconds_bucket", "+Inf"}] = 3;
    expected[{"oauth2_latency_seconds_sum", ""}] = 11.101;
    expected[{"oauth2_latency_seconds_count", ""}] = 3;
    for (const auto &sample : groups.front().samples)
    {
        const auto le = sample.exLabels.empty() ? "" : sample.exLabels.front().second;
        const auto found = expected.find({sample.name, le});
        ASSERT_NE(found, expected.end());
        EXPECT_NEAR(sample.value, found->second, 1e-9);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    bool ready = false;
    std::string lastBody;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setPath("/metrics");
        auto [result, response] = client->sendRequest(request, (std::min)(remaining, 3.0));
        ASSERT_EQ(result, ::drogon::ReqResult::Ok);
        ASSERT_NE(response, nullptr);
        ASSERT_EQ(response->statusCode(), ::drogon::k200OK);
        lastBody = std::string(response->body());
        if (matchesExpected(lastBody, expected))
        {
            ready = true;
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }
    EXPECT_TRUE(ready) << "Last /metrics response:\n" << lastBody;
    EXPECT_EQ(::trantor::Logger::logLevel(), ::trantor::Logger::kWarn);

    using ::fulla::drogon::observability::Metrics;
    const auto readSamples = [&collector] {
        Samples result;
        const auto current = collector->collect();
        if (current.size() != 1u)
            return result;
        for (const auto &sample : current.front().samples)
        {
            const auto le = sample.exLabels.empty() ? "" : sample.exLabels.front().second;
            if (!result.emplace(Key{sample.name, le}, sample.value).second)
                return Samples{};
        }
        return result;
    };
    // The legacy facade must update the same collector exactly once.
    Metrics::observeLatency("login", "unknown", 0.002);
    EXPECT_EQ(exporter->getCollector("oauth2_latency_seconds"), collector);
    for (const double bucket : buckets)
    {
        if (bucket >= 0.002)
            expected[{"oauth2_latency_seconds_bucket", std::to_string(bucket)}] += 1;
    }
    expected[{"oauth2_latency_seconds_bucket", "+Inf"}] = 4;
    expected[{"oauth2_latency_seconds_sum", ""}] = 11.103;
    expected[{"oauth2_latency_seconds_count", ""}] = 4;
    auto legacySamples = readSamples();
    ASSERT_EQ(legacySamples.size(), expected.size());
    for (const auto &sample : expected)
    {
        ASSERT_EQ(legacySamples.count(sample.first), 1u);
        EXPECT_NEAR(legacySamples.at(sample.first), sample.second, 1e-9);
    }

    Metrics::observeLatency("unregistered", "unknown", 0.002);
    Metrics::observeLatency("login", "unregistered", 0.002);
    Metrics::observeLatency("login", "unknown", -1);
    Metrics::observeLatency("login", "unknown", std::numeric_limits<double>::quiet_NaN());
    Metrics::observeLatency("login", "unknown", std::numeric_limits<double>::infinity());
    Metrics::observeLatency("login", "unknown", -std::numeric_limits<double>::infinity());
    EXPECT_EQ(readSamples(), legacySamples);

    // A rejected sample must not prevent a later valid zero observation.
    Metrics::observeLatency("login", "unknown", 0);
    for (const double bucket : buckets)
        expected[{"oauth2_latency_seconds_bucket", std::to_string(bucket)}] += 1;
    expected[{"oauth2_latency_seconds_bucket", "+Inf"}] = 5;
    expected[{"oauth2_latency_seconds_count", ""}] = 5;
    legacySamples = readSamples();
    ASSERT_EQ(legacySamples.size(), expected.size());
    for (const auto &sample : expected)
    {
        ASSERT_EQ(legacySamples.count(sample.first), 1u);
        EXPECT_NEAR(legacySamples.at(sample.first), sample.second, 1e-9);
    }

    const auto legacyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    bool legacyReady = false;
    while (std::chrono::steady_clock::now() < legacyDeadline)
    {
        const double remaining =
          std::chrono::duration<double>(legacyDeadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setPath("/metrics");
        auto [result, response] = client->sendRequest(request, (std::min)(remaining, 3.0));
        ASSERT_EQ(result, ::drogon::ReqResult::Ok);
        ASSERT_NE(response, nullptr);
        ASSERT_EQ(response->statusCode(), ::drogon::k200OK);
        lastBody = std::string(response->body());
        if (matchesExpected(lastBody, expected))
        {
            legacyReady = true;
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= legacyDeadline)
            break;
        std::this_thread::sleep_until((std::min)(legacyDeadline, now + std::chrono::milliseconds(50)));
    }
    EXPECT_TRUE(legacyReady) << "Last legacy /metrics response:\n" << lastBody;

    const auto beforeTimer = readSamples();
    {
        ::fulla::drogon::observability::OperationTimer timer("login", "unknown");
        EXPECT_EQ(readSamples(), beforeTimer);
    }
    const auto afterTimer = readSamples();
    ASSERT_EQ(afterTimer.size(), beforeTimer.size());
    EXPECT_EQ(exporter->getCollector("oauth2_latency_seconds"), collector);
    EXPECT_DOUBLE_EQ(afterTimer.at({"oauth2_latency_seconds_count", ""}), 6);
    EXPECT_DOUBLE_EQ(afterTimer.at({"oauth2_latency_seconds_bucket", "+Inf"}), 6);
    double previousBucket = 0;
    for (const double bucket : buckets)
    {
        const Key key{"oauth2_latency_seconds_bucket", std::to_string(bucket)};
        const auto value = afterTimer.at(key);
        EXPECT_GE(value, beforeTimer.at(key));
        EXPECT_LE(value, beforeTimer.at(key) + 1);
        EXPECT_GE(value, previousBucket);
        EXPECT_LE(value, 6);
        previousBucket = value;
    }
    const auto timerSum = afterTimer.at({"oauth2_latency_seconds_sum", ""});
    EXPECT_TRUE(std::isfinite(timerSum));
    EXPECT_GE(timerSum, beforeTimer.at({"oauth2_latency_seconds_sum", ""}));
    EXPECT_EQ(::trantor::Logger::logLevel(), ::trantor::Logger::kWarn);
}
TEST(ClientCounterScrape, RejectsMalformedMetadataLabelsAndNumbers)
{
    const std::string valid =
      "# TYPE oauth2_client_requests_total counter\n"
      "# TYPE oauth2_client_errors_total counter\n"
      "oauth2_client_requests_total{operation=\"introspect\"} 2\n"
      "oauth2_client_errors_total{operation=\"revoke\",error=\"other\"} 1\n";
    ClientSamples samples;
    ASSERT_TRUE(parseClientSamples(valid, samples));
    ASSERT_EQ(samples.size(), 2u);
    ASSERT_TRUE(parseClientSamples(valid +
      "# TYPE oauth2_client_requests_total_extra counter\n"
      "oauth2_client_requests_total_extra{operation=\"unrelated\"} 99\n", samples));
    ASSERT_EQ(samples.size(), 2u);
    const auto replace = [&valid](const std::string &from, const std::string &to) {
        std::string result = valid;
        result.replace(result.find(from), from.size(), to);
        return result;
    };
    for (const auto &body : {
           replace("requests_total counter", "requests_total counter_extra"),
           valid + "# TYPE oauth2_client_requests_total counter\n",
           replace("operation=\"introspect\"", "operation=\"introspect\",extra=\"x\""),
           replace("operation=\"introspect\"", "operation=\"introspect\",operation=\"revoke\""),
           replace("operation=\"introspect\"", "wrong=\"introspect\""),
           replace("error=\"other\"", "error=\"unbounded\""),
           replace("} 2\n", "} 2junk\n"),
           replace("} 2\n", "}2\n"),
           valid + "oauth2_client_requests_total{operation=\"introspect\"} 2\n"})
        EXPECT_FALSE(parseClientSamples(body, samples));
}

TEST(ClientCounterExport, PreservesRawCountersAndExportsBoundedStaticEventsWithInfoDisabled)
{
    using namespace ::fulla::drogon::adapters::detail;
    using ::fulla::drogon::observability::Metrics;
    ASSERT_EQ(::trantor::Logger::logLevel(), ::trantor::Logger::kWarn);
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    ASSERT_NE(exporter, nullptr);
    ::fulla::drogon::adapters::DrogonMetrics metrics;
    for (const auto *name : {kClientRequestsName, kClientErrorsName})
    {
        metrics.incrementCounter(name, {{"operation", "attacker"}}, 99);
        metrics.setGauge(name, {{"operation", "attacker"}}, 99);
        EXPECT_THROW(exporter->getCollector(name), std::exception);
    }
    metrics.incrementCounter("oauth2_introspect_requests_total", {{"client_id", "aggregate-fixture"}}, 1);
    metrics.incrementCounter("oauth2_introspect_errors_total",
      {{"client_id", "aggregate-fixture"}, {"error", "invalid_client"}}, 1);
    metrics.incrementCounter("oauth2_revocation_requests_total", {{"client_id", "aggregate-fixture"}}, 1);
    metrics.incrementCounter("oauth2_revocation_errors_total",
      {{"client_id", "aggregate-fixture"}, {"error", "unauthorized_client"}}, 1);
    const std::vector<std::string> rawNames{
      "oauth2_introspect_requests_total", "oauth2_introspect_errors_total",
      "oauth2_revocation_requests_total", "oauth2_revocation_errors_total"
    };
    const auto checkRaw = [&] {
        for (const auto &name : rawNames)
        {
            const auto groups = exporter->getCollector(name)->collect();
            ASSERT_EQ(groups.size(), 1u);
            ASSERT_EQ(groups.front().samples.size(), 1u);
            EXPECT_DOUBLE_EQ(groups.front().samples.front().value, 1);
        }
    };
    checkRaw();
    ClientSamples expected{
      {{kClientRequestsName, "introspect", ""}, 1},
      {{kClientRequestsName, "revoke", ""}, 1},
      {{kClientErrorsName, "introspect", "invalid_client"}, 1},
      {{kClientErrorsName, "revoke", "unauthorized_client"}, 1}
    };
    EXPECT_EQ(collectClientSamples(*exporter), expected);
    Metrics::incrementIntrospectRequests("static-client");
    Metrics::incrementIntrospectErrors("static-client", "invalid_client");
    Metrics::incrementRevocationRequests("static-client");
    Metrics::incrementRevocationErrors("static-client", "unauthorized_client");
    for (auto &sample : expected)
        sample.second += 1;
    EXPECT_EQ(collectClientSamples(*exporter), expected);
    checkRaw();
    Metrics::incrementIntrospectErrors("untrusted-client", "untrusted-error");
    expected[{kClientErrorsName, "introspect", "other"}] = 1;
    for (const auto *name : {kClientRequestsName, kClientErrorsName})
    {
        metrics.incrementCounter(name, {{"operation", "introspect"}}, 99);
        metrics.setGauge(name, {{"operation", "introspect"}}, 99);
    }
    EXPECT_EQ(collectClientSamples(*exporter), expected);
    checkRaw();

    auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    bool fresh = false;
    std::string body;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setPath("/metrics");
        auto [result, response] = client->sendRequest(request, (std::min)(remaining, 3.0));
        ASSERT_EQ(result, ::drogon::ReqResult::Ok);
        ASSERT_NE(response, nullptr);
        ASSERT_EQ(response->statusCode(), ::drogon::k200OK);
        body = std::string(response->body());
        ClientSamples actual;
        if (parseClientSamples(body, actual) && actual == expected)
        {
            fresh = true;
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }
    EXPECT_TRUE(fresh) << "Last client /metrics response:\n" << body;
    EXPECT_EQ(collectClientSamples(*exporter), expected);
    checkRaw();
    EXPECT_EQ(::trantor::Logger::logLevel(), ::trantor::Logger::kWarn);
}
}  // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    auto ready = std::make_shared<std::promise<uint16_t>>();
    auto future = ready->get_future();
    auto serverFailed = std::make_shared<std::atomic<bool>>(false);
    std::thread server;
    int result = 1;
    try
    {
        // Trantor's level is non-atomic: set it before starting any threads.
        ::drogon::app()
          .setLogLevel(::trantor::Logger::kWarn)
          .setThreadNum(1)
          .addListener("127.0.0.1", 0)
          .registerBeginningAdvice([ready] {
              ::drogon::app().getLoop()->queueInLoop([ready] {
                  const auto listeners = ::drogon::app().getListeners();
                  ready->set_value(listeners.empty() ? 0 : listeners.front().toPort());
              });
          });
        Json::Value config(Json::objectValue);
        config["path"] = "/metrics";
        ::drogon::app().addPlugin("drogon::plugin::PromExporter", {}, config);
        server = std::thread([ready, serverFailed] {
            try
            {
                ::drogon::app().run();
            }
            catch (...)
            {
                serverFailed->store(true);
                try
                {
                    ready->set_exception(std::current_exception());
                }
                catch (const std::future_error &)
                {
                }
            }
        });
        if (future.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("Metrics fixture startup deadline exceeded");
        const auto port = future.get();
        if (port == 0)
            throw std::runtime_error("Metrics fixture did not bind an ephemeral port");
        baseUrl = "http://127.0.0.1:" + std::to_string(port);
        std::string listenerError;
        if (!::fulla::drogon::test::waitForInProcessListener(baseUrl, listenerError))
            throw std::runtime_error("listener not ready: " + listenerError);
        result = RUN_ALL_TESTS();
    }
    catch (const std::exception &error)
    {
        std::cerr << "Metrics fixture failed: " << error.what() << '\n';
    }
    if (server.joinable())
    {
        ::drogon::app().getLoop()->queueInLoop([] { ::drogon::app().quit(); });
        server.join();
    }
    return serverFailed->load() ? 1 : result;
}
