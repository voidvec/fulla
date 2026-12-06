#include <fulla/drogon/observability/Metrics.h>
#include <drogon/HttpAppFramework.h>
#include <gtest/gtest.h>

#include <limits>

namespace
{
TEST(LegacyLatency, BeforeStartupDoesNotRequireAnExporter)
{
    ASSERT_FALSE(::drogon::app().isRunning());
    using ::fulla::drogon::observability::Metrics;
    EXPECT_NO_THROW(Metrics::observeLatency("token", "memory", 0.001));
    EXPECT_NO_THROW(Metrics::observeLatency("unregistered", "memory", 0.001));
    EXPECT_NO_THROW(Metrics::observeLatency("token", "unregistered", 0.001));
    EXPECT_NO_THROW(Metrics::observeLatency("token", "memory", -1));
    EXPECT_NO_THROW(Metrics::observeLatency(
      "token", "memory", std::numeric_limits<double>::quiet_NaN()));
    EXPECT_NO_THROW(Metrics::observeLatency(
      "token", "memory", std::numeric_limits<double>::infinity()));
    EXPECT_NO_THROW(Metrics::observeLatency(
      "token", "memory", -std::numeric_limits<double>::infinity()));
    EXPECT_NO_THROW({ ::fulla::drogon::observability::OperationTimer timer("token", "memory"); });
    EXPECT_FALSE(::drogon::app().isRunning());
}
}  // namespace
