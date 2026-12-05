#include <fulla/oauth2/protocol/RefreshScope.h>
#include <gtest/gtest.h>

#include <random>
#include <set>
#include <sstream>
#include <vector>

using fulla::oauth2::protocol::canonicalizeRefreshScope;
using fulla::oauth2::protocol::isRefreshAccessScopeAllowed;

TEST(RefreshScopeTest, CanonicalizationAndBoundaries)
{
    EXPECT_EQ(canonicalizeRefreshScope("write read write"), "read write");
    EXPECT_EQ(canonicalizeRefreshScope(std::string(256, 'a')), std::string(256, 'a'));
    for (const auto &invalid : std::vector<std::string>{
           "",
           " ",
           " read",
           "read ",
           "read  write",
           "read\twrite",
           "read\n",
           "read\r",
           "\"",
           "\\",
           std::string("read\0admin", 10),
           std::string(1, static_cast<char>(0x80)),
           std::string(257, 'a')
         })
        EXPECT_FALSE(canonicalizeRefreshScope(invalid)) << invalid.size();
    for (int ch = 0; ch <= 255; ++ch)
    {
        const bool allowed = ch == 0x21 || (ch >= 0x23 && ch <= 0x5b) || (ch >= 0x5d && ch <= 0x7e);
        EXPECT_EQ(
          canonicalizeRefreshScope(std::string(1, static_cast<char>(ch))).has_value(), allowed
        ) << ch;
    }
    std::string maximum;
    for (int i = 0; i < 128; ++i)
        maximum += i ? " a" : "a";
    EXPECT_EQ(maximum.size(), 255U);
    EXPECT_EQ(canonicalizeRefreshScope(maximum), "a");
}

TEST(RefreshScopeTest, WholeTokensAndLegacyEquality)
{
    static_assert(noexcept(isRefreshAccessScopeAllowed(std::string_view{}, std::string_view{})));
    EXPECT_TRUE(isRefreshAccessScopeAllowed("", ""));
    EXPECT_TRUE(isRefreshAccessScopeAllowed(" legacy\t ", " legacy\t "));
    EXPECT_TRUE(isRefreshAccessScopeAllowed(std::string(300, 'a'), std::string(300, 'a')));
    EXPECT_TRUE(isRefreshAccessScopeAllowed("read write read", "write  read"));
    EXPECT_TRUE(isRefreshAccessScopeAllowed("read", std::string(10000, 'x') + " read"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("", "read"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read", "bread"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read", "Read"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read", "read\tadmin"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read", std::string("read\0admin", 10)));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read admin", "read"));
    EXPECT_FALSE(isRefreshAccessScopeAllowed("read  write", "read write"));
}

TEST(RefreshScopeTest, IndependentSetOracle)
{
    std::mt19937 random(451);
    const std::vector<std::string> vocabulary{"a", "A", "abc", "ab", "read", "read:all", "~", "!"};
    for (int trial = 0; trial < 2000; ++trial)
    {
        std::set<std::string> grantSet;
        std::set<std::string> requestSet;
        std::string grant;
        std::string request;
        for (int i = 0; i < 12; ++i)
        {
            const auto &word = vocabulary[random() % vocabulary.size()];
            if (random() % 2)
            {
                grant += (grant.empty() ? "" : " ") + word;
                grantSet.insert(word);
            }
            else
            {
                request += (request.empty() ? "" : " ") + word;
                requestSet.insert(word);
            }
        }
        bool expected = !request.empty();
        for (const auto &word : requestSet)
            expected = expected && grantSet.count(word) != 0;
        if (request == grant)
            expected = true;
        EXPECT_EQ(isRefreshAccessScopeAllowed(request, grant), expected);
    }
}
