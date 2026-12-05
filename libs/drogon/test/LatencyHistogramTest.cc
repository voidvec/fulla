#include "../src/adapters/LatencyHistogram.h"
#include "../src/adapters/CacheCounter.h"

#include <drogon/utils/monitoring/Counter.h>
#include <drogon/utils/monitoring/Gauge.h>
#include <gtest/gtest.h>
#include <drogon/HttpAppFramework.h>

#include <atomic>
#include <limits>
#include <thread>
#include <vector>

namespace
{
using namespace ::fulla::drogon::adapters::detail;
using Exporter = ::drogon::plugin::PromExporter;
using Collector = ::drogon::monitoring::Collector<LatencyHistogram>;
using CounterCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;
using GaugeCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Gauge>;
using Labels = ::fulla::common::ports::MetricLabels;
const Labels kLabels{{"operation", "token"}, {"storage", "memory"}};

bool hasCollector(Exporter &exporter, const std::string &name)
{
    try
    {
        return exporter.getCollector(name) != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

TEST(LatencyHistogram, ExportsExactCumulativeBucketsAndSecondSum)
{
    auto *loop = ::drogon::app().getLoop();
    Exporter exporter;
    for (const double value : {0.0, 0.001, 0.01, 0.1, 11.0})
        ASSERT_TRUE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, kLabels, value));
    const auto collector = exporter.getCollector<LatencyHistogram>(kLatencyHistogramName);
    ASSERT_NE(collector, nullptr);
    const auto groups = collector->collect();
    ASSERT_EQ(groups.size(), 1u);
    const auto &samples = groups.front().samples;
    ASSERT_EQ(samples.size(), 15u);
    const std::vector<double> expected{2, 2, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 5};
    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        EXPECT_EQ(samples[i].name, "oauth2_latency_seconds_bucket");
        EXPECT_DOUBLE_EQ(samples[i].value, expected[i]);
        ASSERT_EQ(samples[i].exLabels.size(), 1u);
        EXPECT_EQ(samples[i].exLabels[0].first, "le");
        EXPECT_EQ(samples[i].exLabels[0].second,
          i == kLatencyBuckets.size() ? "+Inf" : std::to_string(kLatencyBuckets[i]));
    }
    EXPECT_EQ(samples[13].name, "oauth2_latency_seconds_sum");
    EXPECT_NEAR(samples[13].value, 11.111, 1e-12);
    EXPECT_EQ(samples[14].name, "oauth2_latency_seconds_count");
    EXPECT_DOUBLE_EQ(samples[14].value, 5);
    // maxAge=0 requires neither a running loop nor a rotation timer.
    EXPECT_EQ(collector->collect().front().samples.back().value, 5);
}

TEST(LatencyHistogram, ConcurrentFirstRegistrationDoesNotLoseObservations)
{
    auto *loop = ::drogon::app().getLoop();
    Exporter exporter;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int i = 0; i != 8; ++i)
        workers.emplace_back([&]() {
            for (int n = 0; n != 100; ++n)
                if (!observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, kLabels, 0.25))
                    ++failures;
        });
    for (auto &worker : workers)
        worker.join();
    EXPECT_EQ(failures.load(), 0);
    const auto collector = exporter.getCollector<LatencyHistogram>(kLatencyHistogramName);
    ASSERT_NE(collector, nullptr);
    const auto groups = collector->collect();
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_DOUBLE_EQ(groups.front().samples.at(13).value, 200);
    EXPECT_DOUBLE_EQ(groups.front().samples.at(14).value, 800);
}

TEST(LatencyHistogram, RejectsInvalidSamplesAndBoundsSeries)
{
    auto *loop = ::drogon::app().getLoop();
    Exporter exporter;
    for (const Labels &labels : std::vector<Labels>{
           {}, {{"operation", "token"}},
           {{"operation", "user-123"}, {"storage", "memory"}},
           {{"operation", "token"}, {"storage", "tenant-123"}},
           {{"operation", "token"}, {"storage", "memory"}, {"client_id", "secret"}},
           {{"other", "token"}, {"storage", "memory"}}})
        EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, labels, 1));
    for (const double value : {-1.0, std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity(),
                              std::numeric_limits<double>::quiet_NaN()})
        EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, kLabels, value));
    EXPECT_FALSE(observeLatencyHistogram(nullptr, loop, kLatencyHistogramName, kLabels, 1));
    EXPECT_FALSE(observeLatencyHistogram(&exporter, nullptr, kLatencyHistogramName, kLabels, 1));
    EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, "fulla_cache_total", kLabels, 1));
    EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, "other_latency", kLabels, 1));
    EXPECT_FALSE(hasCollector(exporter, kLatencyHistogramName));
    for (const auto operation : kLatencyOperations)
        for (const auto storage : kLatencyStorages)
            ASSERT_TRUE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName,
              {{"operation", std::string(operation)}, {"storage", std::string(storage)}}, 0));
    const auto collector = exporter.getCollector<LatencyHistogram>(kLatencyHistogramName);
    for (int i = 0; i != 1000; ++i)
        EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName,
          {{"operation", "user-" + std::to_string(i)}, {"storage", "memory"}}, 1));
    const auto groups = collector->collect();
    EXPECT_EQ(groups.size(), 20u);
    std::size_t samples = 0;
    for (const auto &group : groups)
    {
        samples += group.samples.size();
        EXPECT_DOUBLE_EQ(group.samples.at(13).value, 0);
        EXPECT_DOUBLE_EQ(group.samples.at(14).value, 1);
    }
    EXPECT_EQ(samples, 300u);
}

TEST(LatencyHistogram, RejectsForeignBaseCollectorsAndWrongLabelLayout)
{
    auto *loop = ::drogon::app().getLoop();
    const std::vector<std::string> names{"operation", "storage"};
    for (int kind = 0; kind != 4; ++kind)
    {
        Exporter exporter;
        std::shared_ptr<::drogon::monitoring::CollectorBase> foreign;
        if (kind == 0)
            foreign = std::make_shared<CounterCollector>(kLatencyHistogramName, "foreign", names);
        else if (kind == 1)
            foreign = std::make_shared<GaugeCollector>(kLatencyHistogramName, "foreign", names);
        else if (kind == 2)
            foreign = std::make_shared<::drogon::monitoring::Collector<::drogon::monitoring::Histogram>>(
              kLatencyHistogramName, "foreign", names);
        else
            foreign = std::make_shared<Collector>(kLatencyHistogramName, "foreign",
              std::vector<std::string>{"storage", "operation"});
        exporter.registerCollector(foreign);
        EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, kLabels, 1));
        EXPECT_EQ(exporter.getCollector(kLatencyHistogramName), foreign);
        EXPECT_TRUE(foreign->collect().empty());
    }
}

TEST(LatencyHistogram, RejectsEveryForeignSuffixAndPreservesGaugeIsolation)
{
    auto *loop = ::drogon::app().getLoop();
    for (const auto *suffix : {"_bucket", "_sum", "_count"})
    {
        for (const bool gauge : {false, true})
        {
            Exporter exporter;
            const std::string name = std::string(kLatencyHistogramName) + suffix;
            const std::vector<std::string> names{"operation", "storage"};
            std::shared_ptr<::drogon::monitoring::CollectorBase> foreign;
            if (gauge)
            {
                auto typed = std::make_shared<GaugeCollector>(name, "foreign", names);
                typed->metric({"token", "memory"})->set(7);
                foreign = typed;
            }
            else
            {
                auto typed = std::make_shared<CounterCollector>(name, "foreign", names);
                typed->metric({"token", "memory"})->increment(7);
                foreign = typed;
            }
            exporter.registerCollector(foreign);
            EXPECT_FALSE(observeLatencyHistogram(&exporter, loop, kLatencyHistogramName, kLabels, 1));
            EXPECT_FALSE(hasCollector(exporter, kLatencyHistogramName));
            EXPECT_FALSE(setGaugeSample(&exporter, name, kLabels, 99));
            EXPECT_EQ(exporter.getCollector(name), foreign);
            EXPECT_DOUBLE_EQ(foreign->collect().front().samples.front().value, 7);
        }
    }
    Exporter exporter;
    for (const auto *name : {"oauth2_latency_seconds", "oauth2_latency_seconds_bucket",
                             "oauth2_latency_seconds_sum", "oauth2_latency_seconds_count"})
    {
        EXPECT_FALSE(setGaugeSample(&exporter, name, kLabels, 1));
        EXPECT_FALSE(hasCollector(exporter, name));
    }
}
}  // namespace
