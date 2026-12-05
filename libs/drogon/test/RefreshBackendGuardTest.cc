#include "../src/plugin/RefreshBackendGuard.h"
#include <gtest/gtest.h>

TEST(RefreshBackendGuardTest, ExactDeprecatedBackendRejectsOnce)
{
    int calls = 0;
    Json::Value result;
    EXPECT_TRUE(
      fulla::drogon::detail::rejectUnsupportedRefreshBackend(
        "redis", [&](const Json::Value &value) {
            ++calls;
            result = value;
        }
      )
    );
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(result["error"], "unsupported_grant_type");
    EXPECT_EQ(
      result["error_description"],
      "refresh_token grant is not supported with storage_type=\"redis\" "
      "(deprecated mode without refresh-token persistence); use storage_type=\"postgres\""
    );
    EXPECT_TRUE(fulla::drogon::detail::rejectUnsupportedRefreshBackend("redis", {}));
    for (const auto *backend : {"memory", "postgres", "Redis", ""})
        EXPECT_FALSE(
          fulla::drogon::detail::rejectUnsupportedRefreshBackend(backend, [&](const Json::Value &) {
              ++calls;
          })
        );
    EXPECT_EQ(calls, 1);
}
