#include "../src/plugin/ClientMetricExportConfig.h"

#include <drogon/HttpAppFramework.h>
#include <gtest/gtest.h>
#include <json/json.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using ::fulla::drogon::adapters::DrogonMetrics;
using Mode = DrogonMetrics::ClientCounterExportMode;
using ::fulla::drogon::plugin::detail::createConfiguredMetrics;
using ::fulla::drogon::plugin::detail::parseClientCounterExportMode;

TEST(ClientMetricExportConfigTest, MissingOrDefaultFieldsSelectLegacyAndExactStringsParse)
{
    EXPECT_EQ(parseClientCounterExportMode(Json::Value(Json::objectValue)), Mode::Legacy);
    Json::Value emptyMetrics(Json::objectValue);
    emptyMetrics["metrics"] = Json::Value(Json::objectValue);
    EXPECT_EQ(parseClientCounterExportMode(emptyMetrics), Mode::Legacy);

    Json::Value unrelated(Json::objectValue);
    unrelated["metrics"]["other_flag"] = true;
    unrelated["metrics"]["client_counter_exports"] = "bounded";  // typo stays legacy
    EXPECT_EQ(parseClientCounterExportMode(unrelated), Mode::Legacy);

    Json::Value legacy(Json::objectValue);
    legacy["metrics"]["client_counter_export"] = "legacy";
    legacy["metrics"]["extra"] = 42;
    EXPECT_EQ(parseClientCounterExportMode(legacy), Mode::Legacy);

    Json::Value bounded(Json::objectValue);
    bounded["metrics"]["client_counter_export"] = "bounded";
    bounded["metrics"]["extra"] = "ignored";
    EXPECT_EQ(parseClientCounterExportMode(bounded), Mode::Bounded);
}

TEST(ClientMetricExportConfigTest, RejectsInvalidMetricsTypesAndValuesWithSafeDiagnostics)
{
    for (const auto &badMetrics : std::vector<Json::Value>{
           Json::Value(Json::nullValue),
           Json::Value("bounded"),
           Json::Value(1),
           Json::Value(true),
           Json::Value(Json::arrayValue)})
    {
        Json::Value cfg(Json::objectValue);
        cfg["metrics"] = badMetrics;
        cfg["client_secret"] = "top-secret-should-never-appear";
        try
        {
            (void)parseClientCounterExportMode(cfg);
            FAIL() << "Expected std::invalid_argument for non-object metrics";
        }
        catch (const std::invalid_argument &ex)
        {
            const std::string msg = ex.what();
            EXPECT_NE(msg.find("OAuth2Plugin.config.metrics"), std::string::npos);
            EXPECT_EQ(msg.find("top-secret-should-never-appear"), std::string::npos);
        }
    }

    for (const auto &badField : std::vector<Json::Value>{
           Json::Value(Json::nullValue),
           Json::Value(1),
           Json::Value(false),
           Json::Value(Json::objectValue),
           Json::Value(Json::arrayValue),
           Json::Value(""),
           Json::Value("Legacy"),
           Json::Value("BOUNDED"),
           Json::Value(" bounded"),
           Json::Value("bounded "),
           Json::Value("raw"),
           Json::Value("off")})
    {
        Json::Value cfg(Json::objectValue);
        cfg["metrics"]["client_counter_export"] = badField;
        try
        {
            (void)parseClientCounterExportMode(cfg);
            FAIL() << "Expected std::invalid_argument for invalid client_counter_export";
        }
        catch (const std::invalid_argument &ex)
        {
            const std::string msg = ex.what();
            EXPECT_NE(
              msg.find("OAuth2Plugin.config.metrics.client_counter_export"), std::string::npos
            );
        }
    }
}

TEST(ClientMetricExportConfigTest, ConstructorRejectsUnknownEnumAndOwnsNoConfigMemory)
{
    ASSERT_FALSE(::drogon::app().isRunning());
    EXPECT_THROW(
      DrogonMetrics(static_cast<Mode>(99)),
      std::invalid_argument
    );

    std::shared_ptr<DrogonMetrics> metrics;
    {
        Json::Value temporary(Json::objectValue);
        temporary["metrics"]["client_counter_export"] = "bounded";
        metrics = createConfiguredMetrics(temporary);
    }
    ASSERT_NE(metrics, nullptr);
    EXPECT_NO_THROW(
      metrics->incrementCounter("oauth2_introspect_requests_total", {{"client_id", "c1"}}, 1)
    );
    EXPECT_NO_THROW(
      metrics->setGauge("oauth2_introspect_requests_total", {{"client_id", "c1"}}, 1)
    );
    EXPECT_NO_THROW(
      metrics->observeHistogram(
        "oauth2_latency_seconds",
        {{"operation", "token"}, {"storage", "memory"}, {"status_class", "2xx"}},
        0.01
      )
    );
    EXPECT_FALSE(::drogon::app().isRunning());
}

TEST(ClientMetricExportConfigTest, OfficialProfilesKeepDefaultLegacyMode)
{
    std::filesystem::path dir = std::filesystem::current_path();
    std::filesystem::path configDir;
    for (int depth = 0; depth < 8; ++depth)
    {
        const auto candidate = dir / "apps" / "server" / "config";
        if (std::filesystem::exists(candidate / "config.json"))
        {
            configDir = candidate;
            break;
        }
        if (!dir.has_parent_path() || dir.parent_path() == dir)
            break;
        dir = dir.parent_path();
    }
    ASSERT_FALSE(configDir.empty()) << "Unable to locate apps/server/config from "
                                    << std::filesystem::current_path().string();

    for (const auto *file : {"config.json", "config.dev.json", "config.ci.json", "config.prod.json"})
    {
        std::ifstream input(configDir / file);
        ASSERT_TRUE(input.is_open()) << file;
        Json::CharReaderBuilder reader;
        reader["allowComments"] = true;
        Json::Value root;
        std::string errs;
        ASSERT_TRUE(Json::parseFromStream(reader, input, &root, &errs)) << file << ": " << errs;
        bool foundOAuth2Plugin = false;
        for (const auto &plugin : root["plugins"])
        {
            if (plugin.isObject() && plugin["name"].asString() == "OAuth2Plugin")
            {
                foundOAuth2Plugin = true;
                const Mode expected =
                  (std::string(file) == "config.prod.json") ? Mode::Bounded : Mode::Legacy;
                EXPECT_EQ(parseClientCounterExportMode(plugin["config"]), expected) << file;
            }
        }
        EXPECT_TRUE(foundOAuth2Plugin) << file;
    }
}
}  // namespace
