#include "../src/adapters/MetricLabelSchema.h"

#include <gtest/gtest.h>

namespace
{
using ::fulla::drogon::adapters::detail::metricLabelSchemaMatches;

TEST(MetricLabelSchema, MatchesAnEmptyOrIdenticalSchema)
{
    EXPECT_TRUE(metricLabelSchemaMatches({}, {}));
    EXPECT_TRUE(metricLabelSchemaMatches({"first"}, {"first"}));
    EXPECT_TRUE(metricLabelSchemaMatches({"first", "second"}, {"first", "second"}));
}

TEST(MetricLabelSchema, AcceptsEveryRegisteredOrderOfTheSameKeys)
{
    EXPECT_TRUE(metricLabelSchemaMatches({"second", "first"}, {"first", "second"}));
    EXPECT_TRUE(metricLabelSchemaMatches({"c", "a", "b"}, {"a", "b", "c"}));
    EXPECT_TRUE(metricLabelSchemaMatches({"b", "c", "a"}, {"a", "b", "c"}));
}

TEST(MetricLabelSchema, RejectsDifferentKeysAndMissingOrExtraKeys)
{
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "second"}, {"other", "second"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first"}, {"First"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "second"}, {"first"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first"}, {"first", "second"}));
    EXPECT_FALSE(metricLabelSchemaMatches({}, {"first"}));
}

TEST(MetricLabelSchema, RejectsDuplicateOrUnsortedCallerKeys)
{
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "first"}, {"first", "second"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "first"}, {"first", "first"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "second"}, {"first", "first"}));
    EXPECT_FALSE(metricLabelSchemaMatches({"first", "second"}, {"second", "first"}));
}
}  // namespace
