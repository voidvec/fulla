#include "../src/controllers/ResourceIndicatorRequest.h"

#include <gtest/gtest.h>

namespace fulla::drogon::controllers::detail
{
namespace
{

TEST(ResourceIndicatorRequestTest, AuthorizeQuery_ParsesMultipleDeduplicatesAndSorts)
{
    const auto parsed = parseAuthorizeResourceIndicators(
      "client_id=c1&resource=https%3A%2F%2Frs-b.example.com%2Fapi"
      "&resource=HTTPS%3A%2F%2FRS-A.EXAMPLE.COM%3A443%2Fapi"
      "&resource=https%3A%2F%2Frs-b.example.com%2Fapi"
    );
    EXPECT_FALSE(parsed.invalidRequest);
    EXPECT_FALSE(parsed.invalidTarget);
    EXPECT_TRUE(parsed.present);
    ASSERT_EQ(parsed.resources.size(), 2U);
    EXPECT_EQ(parsed.resources[0], "https://rs-a.example.com/api");
    EXPECT_EQ(parsed.resources[1], "https://rs-b.example.com/api");
}

TEST(ResourceIndicatorRequestTest, AuthorizeQuery_AbsentResourceIsNotPresent)
{
    const auto parsed = parseAuthorizeResourceIndicators("client_id=c1&scope=openid");
    EXPECT_FALSE(parsed.invalidRequest);
    EXPECT_FALSE(parsed.invalidTarget);
    EXPECT_FALSE(parsed.present);
    EXPECT_TRUE(parsed.resources.empty());
}

TEST(ResourceIndicatorRequestTest, AuthorizeQuery_RejectsEmptyAndOverflowAndMalformed)
{
    {
        const auto parsed = parseAuthorizeResourceIndicators("client_id=c1&resource=");
        EXPECT_FALSE(parsed.invalidRequest);
        EXPECT_TRUE(parsed.invalidTarget);
    }
    {
        const auto parsed = parseAuthorizeResourceIndicators("resource=https%ZZexample.com");
        EXPECT_TRUE(parsed.invalidRequest);
    }
    {
        std::string nine;
        for (int i = 0; i < 9; ++i)
        {
            if (i > 0)
                nine += "&";
            nine += "resource=https%3A%2F%2Frs.example.com%2F" + std::to_string(i);
        }
        const auto parsed = parseAuthorizeResourceIndicators(nine);
        EXPECT_TRUE(parsed.invalidTarget);
    }
    {
        const std::string tooLong =
          "resource=https%3A%2F%2Frs.example.com%2F" + std::string(240, 'x');
        const auto parsed = parseAuthorizeResourceIndicators(tooLong);
        EXPECT_TRUE(parsed.invalidTarget);
    }
}

TEST(ResourceIndicatorRequestTest, FormPost_Decision1A_RejectsQueryResourceAndAcceptsBody)
{
    // Decision 1A: POST protocol endpoints reject any resource key in URL query.
    {
        const auto parsed = parseFormResourceIndicators(
          "resource=https%3A%2F%2Frs-a.example.com",
          "grant_type=authorization_code&code=abc",
          "application/x-www-form-urlencoded"
        );
        EXPECT_TRUE(parsed.invalidRequest);
        EXPECT_FALSE(parsed.invalidTarget);
    }
    // Even an empty query resource key on POST is rejected.
    {
        const auto parsed = parseFormResourceIndicators(
          "resource=",
          "grant_type=client_credentials",
          "application/x-www-form-urlencoded"
        );
        EXPECT_TRUE(parsed.invalidRequest);
    }
    // Non-form content type with non-empty body rejected.
    {
        const auto parsed = parseFormResourceIndicators(
          "",
          "{\"resource\":\"https://rs-a.example.com\"}",
          "application/json"
        );
        EXPECT_TRUE(parsed.invalidRequest);
    }
    // Valid form body with repeated resource indicators succeeds.
    {
        const auto parsed = parseFormResourceIndicators(
          "",
          "grant_type=authorization_code"
          "&resource=https%3A%2F%2Frs-b.example.com"
          "&resource=https%3A%2F%2Frs-a.example.com",
          "application/x-www-form-urlencoded; charset=utf-8"
        );
        EXPECT_FALSE(parsed.invalidRequest);
        EXPECT_FALSE(parsed.invalidTarget);
        EXPECT_TRUE(parsed.present);
        ASSERT_EQ(parsed.resources.size(), 2U);
        EXPECT_EQ(parsed.resources[0], "https://rs-a.example.com");
        EXPECT_EQ(parsed.resources[1], "https://rs-b.example.com");
    }
}

TEST(ResourceIndicatorRequestTest, QueryHasResourceParameter_DetectsEncodedAndEmptyKeys)
{
    EXPECT_TRUE(queryHasResourceParameter("client_id=c1&resource=https%3A%2F%2Fa.example.com"));
    EXPECT_TRUE(queryHasResourceParameter("client_id=c1&resource="));
    EXPECT_TRUE(queryHasResourceParameter("res%6Furce=https%3A%2F%2Fa.example.com"));
    EXPECT_FALSE(queryHasResourceParameter("client_id=c1&request_uri=urn:ietf:params:oauth:request_uri:abc"));
}

}  // namespace
}  // namespace fulla::drogon::controllers::detail
