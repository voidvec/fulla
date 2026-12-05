#include "../src/adapters/LatencyHistogramPolicy.h"

#include <gtest/gtest.h>

#include <limits>
#include <string_view>

namespace
{
using namespace ::fulla::drogon::adapters::detail;

TEST(LatencyHistogramPolicy, AcceptsExactlyTheFiniteDictionary)
{
    std::size_t combinations = 0;
    for (const auto operation : kLatencyOperations)
    {
        for (const auto storage : kLatencyStorages)
        {
            EXPECT_TRUE(isValidLatencySample(kLatencyHistogramName, operation, storage, 0));
            EXPECT_TRUE(isValidLatencySample(kLatencyHistogramName, operation, storage, 11));
            ++combinations;
        }
    }
    EXPECT_EQ(combinations, 20u);
    for (const auto invalid : {"", "Token", "token ", " token", "/oauth2/token", "user-123"})
        EXPECT_FALSE(isValidLatencySample(kLatencyHistogramName, invalid, "memory", 1));
    for (const auto invalid : {"", "Memory", "memory ", " memory", "postgresql", "tenant-123"})
        EXPECT_FALSE(isValidLatencySample(kLatencyHistogramName, "token", invalid, 1));
    EXPECT_FALSE(isValidLatencySample("other_latency", "token", "memory", 1));
    EXPECT_FALSE(isValidLatencySample("oauth2_latency_seconds_count", "token", "memory", 1));
}

TEST(LatencyHistogramPolicy, RejectsInvalidNumbersAndFixesIncreasingSecondBuckets)
{
    for (const double value : {-1.0,
                              std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity(),
                              std::numeric_limits<double>::quiet_NaN()})
        EXPECT_FALSE(isValidLatencySample(kLatencyHistogramName, "token", "memory", value));
    EXPECT_EQ(kLatencyBuckets.size(), 12u);
    double previous = 0;
    for (const double bucket : kLatencyBuckets)
    {
        EXPECT_GT(bucket, previous);
        previous = bucket;
    }
    EXPECT_DOUBLE_EQ(kLatencyBuckets.front(), 0.001);
    EXPECT_DOUBLE_EQ(kLatencyBuckets.back(), 10);
}

TEST(LatencyHistogramPolicy, ReservesOnlyTheBaseAndThreeEmittedNames)
{
    for (const auto name : {"oauth2_latency_seconds", "oauth2_latency_seconds_bucket",
                            "oauth2_latency_seconds_sum", "oauth2_latency_seconds_count"})
        EXPECT_TRUE(isReservedLatencyFamily(name));
    for (const auto name : {"", "fulla_cache_total", "oauth2_latency_seconds_extra",
                            "oauth2_latency_seconds_counts", "prefix_oauth2_latency_seconds"})
        EXPECT_FALSE(isReservedLatencyFamily(name));
    static_assert(isReservedLatencyFamily("oauth2_latency_seconds"));
    static_assert(noexcept(isReservedLatencyFamily(std::string_view{})));
    static_assert(noexcept(isValidLatencySample(
      std::string_view{}, std::string_view{}, std::string_view{}, 0
    )));
}
}  // namespace
