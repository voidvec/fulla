#include "../src/controllers/RefreshScopeRequest.h"
#include <gtest/gtest.h>

using fulla::drogon::controllers::detail::parseRefreshScopeRequest;

namespace
{
constexpr auto form = "application/x-www-form-urlencoded";
}

TEST(RefreshScopeRequestTest, OmittedAndExactlyOneDecode)
{
    for (const auto *body : {"", "scope", "scope=", "Scope=admin", "%2573cope=admin", "bad%xx=x"})
    {
        const auto parsed = parseRefreshScopeRequest("", body, form);
        EXPECT_FALSE(parsed.invalidRequest);
        EXPECT_TRUE(parsed.scope.value.empty());
        EXPECT_FALSE(parsed.scope.exceedsSizeLimit);
    }
    EXPECT_EQ(
      parseRefreshScopeRequest("", "%73cope=read+write%20email", form).scope.value,
      "read write email"
    );
    EXPECT_EQ(parseRefreshScopeRequest("scope=email", "", "").scope.value, "email");
    EXPECT_EQ(parseRefreshScopeRequest("", "scope=%2520", form).scope.value, "%20");
    EXPECT_EQ(parseRefreshScopeRequest("", "scope=%00", form).scope.value, std::string(1, '\0'));
    EXPECT_FALSE(parseRefreshScopeRequest(
                   "", "scope=read", " Application/X-WWW-Form-Urlencoded ; charset=UTF-8"
    )
                   .invalidRequest);
}

TEST(RefreshScopeRequestTest, RejectsDuplicateMalformedAndNonForm)
{
    for (const auto *body :
         {"scope=read&scope=read",
          "scope&scope=read",
          "scope=&%73cope=",
          "scope=%",
          "scope=%0",
          "scope=%gg"})
        EXPECT_TRUE(parseRefreshScopeRequest("", body, form).invalidRequest) << body;
    EXPECT_TRUE(parseRefreshScopeRequest("scope=read", "scope=write", form).invalidRequest);
    EXPECT_TRUE(parseRefreshScopeRequest("scope=read", "{}", "application/json").invalidRequest);
    EXPECT_TRUE(parseRefreshScopeRequest("", "scope=read", "").invalidRequest);
    EXPECT_FALSE(parseRefreshScopeRequest("", "unknown=%bad&scope=read", form).invalidRequest);
}

TEST(RefreshScopeRequestTest, BoundedOverflowStillScansForStructuralErrors)
{
    const auto exact = parseRefreshScopeRequest("", "scope=" + std::string(256, 'a'), form);
    EXPECT_EQ(exact.scope.value.size(), 256U);
    EXPECT_FALSE(exact.scope.exceedsSizeLimit);
    const auto overflow = parseRefreshScopeRequest("", "scope=" + std::string(257, 'a'), form);
    EXPECT_EQ(overflow.scope.value.size(), 256U);
    EXPECT_TRUE(overflow.scope.exceedsSizeLimit);
    EXPECT_FALSE(overflow.invalidRequest);
    EXPECT_TRUE(
      parseRefreshScopeRequest("", "scope=" + std::string(300, 'a') + "%xx", form).invalidRequest
    );
    EXPECT_TRUE(parseRefreshScopeRequest("", "scope=" + std::string(300, 'a') + "&scope=", form)
                  .invalidRequest);
    const auto unknown =
      parseRefreshScopeRequest("", std::string(100000, 'x') + "=%xx&scope=read", form);
    EXPECT_FALSE(unknown.invalidRequest);
    EXPECT_EQ(unknown.scope.value, "read");
}
