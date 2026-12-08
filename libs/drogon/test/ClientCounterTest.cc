#include "../src/adapters/ClientCounter.h"
#include "../src/adapters/CacheCounter.h"

#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <fulla/drogon/observability/Metrics.h>

#include <drogon/utils/monitoring/Gauge.h>
#include <gtest/gtest.h>

#include <atomic>
#include <limits>
#include <thread>
#include <vector>

namespace
{
using namespace ::fulla::drogon::adapters::detail;
using Exporter = ::drogon::plugin::PromExporter;
using CounterCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;
using GaugeCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Gauge>;
using Labels = ::fulla::common::ports::MetricLabels;

TEST(ClientCounterPolicy, MapsOnlyFourSourcesToLiteralBoundedMetadata)
{
    for (const auto *prefix : {"introspect", "revocation"})
    {
        const std::string request = std::string("oauth2_") + prefix + "_requests_total";
        const std::string failure = std::string("oauth2_") + prefix + "_errors_total";
        const std::string operation = std::string(prefix) == "introspect" ? "introspect" : "revoke";
        for (const double value : {0.0, 1.0, 1.5})
        {
            const auto sample = selectClientAggregate(request, "ignored", value);
            ASSERT_TRUE(sample.has_value());
            EXPECT_EQ(sample->name, kClientRequestsName);
            EXPECT_EQ(sample->operation, operation);
            EXPECT_TRUE(sample->error.empty());
        }
        for (const auto *error : {"invalid_client", "unauthorized_client", "", "INVALID_CLIENT", "x-invalid_client"})
        {
            const auto sample = selectClientAggregate(failure, error, 1);
            ASSERT_TRUE(sample.has_value());
            EXPECT_EQ(sample->name, kClientErrorsName);
            EXPECT_EQ(sample->operation, operation);
            const std::string expected = std::string(error) == "invalid_client" ? "invalid_client" :
              std::string(error) == "unauthorized_client" ? "unauthorized_client" : "other";
            EXPECT_EQ(sample->error, expected);
        }
        for (const double value : {-1.0, std::numeric_limits<double>::quiet_NaN(),
                                   std::numeric_limits<double>::infinity(),
                                   -std::numeric_limits<double>::infinity()})
            EXPECT_FALSE(selectClientAggregate(request, "", value).has_value());
    }
    for (const auto *name : {"", "oauth2_requests_total", kClientRequestsName, kClientErrorsName})
        EXPECT_FALSE(selectClientAggregate(name, "invalid_client", 1).has_value());
    EXPECT_TRUE(isClientAggregateFamily(kClientRequestsName));
    EXPECT_TRUE(isClientAggregateFamily(kClientErrorsName));
    EXPECT_FALSE(isClientAggregateFamily("oauth2_client_requests_total_extra"));
    EXPECT_FALSE(isClientAggregateFamily("x_oauth2_client_errors_total"));
    auto sample = selectClientAggregate("oauth2_introspect_errors_total", std::string(4096, 'x'), 1);
    ASSERT_TRUE(sample.has_value());
    EXPECT_EQ(sample->error, "other");
}

TEST(ClientCounter, BoundsAllEightSeriesAndAccumulatesWithoutClientIdentity)
{
    Exporter exporter;
    for (const auto *prefix : {"introspect", "revocation"})
    {
        const std::string request = std::string("oauth2_") + prefix + "_requests_total";
        const std::string failure = std::string("oauth2_") + prefix + "_errors_total";
        for (int i = 0; i < 1000; ++i)
        {
            const std::string client = "arbitrary-" + std::to_string(i);
            ASSERT_TRUE(incrementClientAggregate(&exporter, request, {{"client_id", client}}, 1));
            for (const auto &error : {std::string("invalid_client"), std::string("unauthorized_client"), client})
                ASSERT_TRUE(incrementClientAggregate(
                  &exporter, failure, {{"client_id", client}, {"error", error}}, 1));
        }
    }
    const auto requests = exporter.getCollector(kClientRequestsName)->collect();
    const auto errors = exporter.getCollector(kClientErrorsName)->collect();
    ASSERT_EQ(requests.size(), 2u);
    ASSERT_EQ(errors.size(), 6u);
    for (const auto &group : requests)
    {
        ASSERT_EQ(group.samples.size(), 1u);
        EXPECT_DOUBLE_EQ(group.samples.front().value, 1000);
        ASSERT_EQ(group.metric->labels().size(), 1u);
        EXPECT_EQ(group.metric->labels().front().first, "operation");
    }
    for (const auto &group : errors)
    {
        ASSERT_EQ(group.samples.size(), 1u);
        EXPECT_DOUBLE_EQ(group.samples.front().value, 1000);
        ASSERT_EQ(group.metric->labels().size(), 2u);
        for (const auto &label : group.metric->labels())
            EXPECT_NE(label.first, "client_id");
    }
}

TEST(ClientCounter, RejectsMalformedInputsWithoutMutationAndRecovers)
{
    Exporter exporter;
    const std::string source = "oauth2_introspect_requests_total";
    const Labels valid{{"client_id", ""}};
    ASSERT_TRUE(incrementClientAggregate(&exporter, source, valid, 1));
    for (const auto &labels : {Labels{}, Labels{{"wrong", "x"}},
                              Labels{{"client_id", "x"}, {"extra", "y"}}})
        EXPECT_FALSE(incrementClientAggregate(&exporter, source, labels, 99));
    EXPECT_FALSE(incrementClientAggregate(&exporter, "oauth2_introspect_errors_total", valid, 99));
    EXPECT_FALSE(incrementClientAggregate(&exporter, "unknown", valid, 99));
    EXPECT_FALSE(incrementClientAggregate(nullptr, source, valid, 99));
    for (const double value : {-1.0, std::numeric_limits<double>::quiet_NaN(),
                               std::numeric_limits<double>::infinity(),
                               -std::numeric_limits<double>::infinity()})
        EXPECT_FALSE(incrementClientAggregate(&exporter, source, valid, value));
    auto collector = exporter.getCollector(kClientRequestsName);
    ASSERT_EQ(collector->collect().size(), 1u);
    EXPECT_DOUBLE_EQ(collector->collect().front().samples.front().value, 1);
    ASSERT_TRUE(incrementClientAggregate(&exporter, source, valid, 0));
    ASSERT_TRUE(incrementClientAggregate(&exporter, source, valid, 1.5));
    EXPECT_DOUBLE_EQ(collector->collect().front().samples.front().value, 2.5);
}

TEST(ClientCounter, PreservesForeignTypesAndMalformedRegisteredSchemas)
{
    Exporter exporter;
    auto gauge = std::make_shared<GaugeCollector>(kClientRequestsName, "Foreign", std::vector<std::string>{"operation"});
    exporter.registerCollector(gauge);
    EXPECT_FALSE(incrementClientAggregate(
      &exporter, "oauth2_introspect_requests_total", {{"client_id", "x"}}, 1));
    EXPECT_TRUE(gauge->collect().empty());
    for (const auto &names : {std::vector<std::string>{"wrong", "error"},
                              std::vector<std::string>{"error", "operation"},
                              std::vector<std::string>{"operation", "operation"}})
    {
        Exporter other;
        auto counter = std::make_shared<CounterCollector>(kClientErrorsName, "Foreign", names);
        other.registerCollector(counter);
        EXPECT_FALSE(incrementClientAggregate(
          &other, "oauth2_introspect_errors_total", {{"client_id", "x"}, {"error", "invalid_client"}}, 1));
        EXPECT_TRUE(counter->collect().empty());
        EXPECT_EQ(other.getCollector(kClientErrorsName), counter);
    }
}

TEST(ClientCounter, ConcurrentRegistrationAndIncrementsUseOnlyTheWinner)
{
    Exporter exporter;
    std::atomic<int> failed{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&exporter, &failed] {
            for (int j = 0; j < 100; ++j)
            {
                if (!incrementClientAggregate(
                      &exporter, "oauth2_introspect_requests_total", {{"client_id", "x"}}, 1))
                    ++failed;
                if (!incrementClientAggregate(
                      &exporter, "oauth2_revocation_errors_total", {{"client_id", "y"}, {"error", "unknown"}}, 1))
                    ++failed;
            }
        });
    for (auto &thread : threads)
        thread.join();
    EXPECT_EQ(failed.load(), 0);
    for (const auto *name : {kClientRequestsName, kClientErrorsName})
    {
        const auto groups = exporter.getCollector(name)->collect();
        ASSERT_EQ(groups.size(), 1u);
        EXPECT_DOUBLE_EQ(groups.front().samples.front().value, 800);
    }
}

TEST(ClientCounter, GaugeHelperRejectsReservedNamesInEveryCollectorState)
{
    for (const auto *name : {kClientRequestsName, kClientErrorsName})
    {
        const std::vector<std::string> names = std::string(name) == kClientRequestsName ?
          std::vector<std::string>{"operation"} : std::vector<std::string>{"operation", "error"};
        const Labels labels = std::string(name) == kClientRequestsName ?
          Labels{{"operation", "introspect"}} : Labels{{"operation", "introspect"}, {"error", "other"}};
        const std::vector<std::string> values = std::string(name) == kClientRequestsName ?
          std::vector<std::string>{"introspect"} : std::vector<std::string>{"introspect", "other"};
        Exporter missing;
        EXPECT_FALSE(setGaugeSample(&missing, name, labels, 99));
        EXPECT_THROW(missing.getCollector(name), std::exception);
        Exporter counterExporter;
        auto counter = std::make_shared<CounterCollector>(name, "Reserved", names);
        counterExporter.registerCollector(counter);
        counter->metric(values)->increment(3);
        EXPECT_FALSE(setGaugeSample(&counterExporter, name, labels, 99));
        EXPECT_DOUBLE_EQ(counter->collect().front().samples.front().value, 3);
        Exporter gaugeExporter;
        auto gauge = std::make_shared<GaugeCollector>(name, "Foreign", names);
        gaugeExporter.registerCollector(gauge);
        gauge->metric(values)->set(7);
        EXPECT_FALSE(setGaugeSample(&gaugeExporter, name, labels, 99));
        EXPECT_DOUBLE_EQ(gauge->collect().front().samples.front().value, 7);
    }
}

TEST(ClientCounter, BeforeStartupDoesNotRequirePluginLookup)
{
    ASSERT_FALSE(::drogon::app().isRunning());
    using ::fulla::drogon::observability::Metrics;
    EXPECT_NO_THROW(Metrics::incrementIntrospectRequests("x"));
    EXPECT_NO_THROW(Metrics::incrementIntrospectErrors("x", "invalid_client"));
    EXPECT_NO_THROW(Metrics::incrementRevocationRequests("x"));
    EXPECT_NO_THROW(Metrics::incrementRevocationErrors("x", "unknown"));
    ::fulla::drogon::adapters::DrogonMetrics metrics;
    EXPECT_NO_THROW(metrics.incrementCounter("oauth2_introspect_requests_total", {{"client_id", "x"}}, 1));
    EXPECT_NO_THROW(metrics.incrementCounter(
      "oauth2_revocation_errors_total", {{"client_id", "x"}, {"error", "unknown"}}, 1));
    EXPECT_FALSE(::drogon::app().isRunning());
}

TEST(ClientCounter, ResolvedAggregateCollectorCacheObservesWithoutRequeryingExporter)
{
    Exporter exporter;
    auto reqCollector = resolveClientAggregateCollector(&exporter, kClientRequestsName, false);
    ASSERT_NE(reqCollector, nullptr);
    EXPECT_EQ(resolveClientAggregateCollector(&exporter, kClientRequestsName, false), reqCollector);
    const auto sample = validateClientAggregateInput(
      "oauth2_introspect_requests_total", {{"client_id", "cached-client"}}, 2.5
    );
    ASSERT_TRUE(sample.has_value());
    ASSERT_TRUE(incrementClientAggregateWithCollector(reqCollector, *sample, 2.5));
    ASSERT_EQ(reqCollector->collect().size(), 1u);
    EXPECT_DOUBLE_EQ(reqCollector->collect().front().samples.front().value, 2.5);
}

TEST(ClientCounter, GaugeHelperSuppressesFourRawLegacyNamesWhenExportRawDisabled)
{
    for (const auto *name : {"oauth2_introspect_requests_total",
                             "oauth2_introspect_errors_total",
                             "oauth2_revocation_requests_total",
                             "oauth2_revocation_errors_total"})
    {
        const Labels labels{{"client_id", "c1"}};
        Exporter missing;
        EXPECT_FALSE(setGaugeSample(&missing, name, labels, 10, false));
        EXPECT_THROW(missing.getCollector(name), std::exception);

        Exporter withCounter;
        auto counter = std::make_shared<CounterCollector>(name, "Raw", std::vector<std::string>{"client_id"});
        counter->metric({"c1"})->increment(10);
        withCounter.registerCollector(counter);
        EXPECT_FALSE(setGaugeSample(&withCounter, name, labels, 99, false));
        EXPECT_DOUBLE_EQ(counter->collect().front().samples.front().value, 10);

        Exporter withGauge;
        auto gauge = std::make_shared<GaugeCollector>(name, "RawGauge", std::vector<std::string>{"client_id"});
        gauge->metric({"c1"})->set(10);
        withGauge.registerCollector(gauge);
        EXPECT_FALSE(setGaugeSample(&withGauge, name, labels, 99, false));
        EXPECT_DOUBLE_EQ(gauge->collect().front().samples.front().value, 10);
    }

    Exporter unrelated;
    EXPECT_TRUE(setGaugeSample(&unrelated, "custom_gauge_metric", {{"k", "v"}}, 5, false));
    EXPECT_DOUBLE_EQ(
      unrelated.getCollector("custom_gauge_metric")->collect().front().samples.front().value, 5
    );
}

TEST(ClientCounter, MismatchedRawSchemaRejectedByC0StillAllowsC1b1Aggregate)
{
    Exporter exporter;
    auto mismatchedRaw = std::make_shared<CounterCollector>(
      "oauth2_introspect_requests_total", "ForeignRaw", std::vector<std::string>{"wrong_label"}
    );
    exporter.registerCollector(mismatchedRaw);
    const Labels labels{{"client_id", "c1"}};
    // C0 schema check rejects the mismatched raw collector while C1b-1 aggregate succeeds independently.
    EXPECT_FALSE(metricLabelSchemaMatches(mismatchedRaw->labelsNames(), labelNames(labels)));
    EXPECT_TRUE(incrementClientAggregate(&exporter, "oauth2_introspect_requests_total", labels, 1));
    EXPECT_TRUE(mismatchedRaw->collect().empty());
    const auto agg = exporter.getCollector(kClientRequestsName)->collect();
    ASSERT_EQ(agg.size(), 1u);
    EXPECT_DOUBLE_EQ(agg.front().samples.front().value, 1);
}
}  // namespace
