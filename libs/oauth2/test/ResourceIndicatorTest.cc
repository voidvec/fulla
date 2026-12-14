#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>

#include <gtest/gtest.h>

namespace fulla::oauth2::protocol
{
namespace
{

TEST(ResourceIndicatorTest, ValidateAndNormalize_ValidUris)
{
    {
        auto r = validateAndNormalizeResourceIndicator("HTTPS://API.Example.COM:443/v1/mcp");
        ASSERT_TRUE(r.ok) << r.error;
        EXPECT_EQ(r.normalized, "https://api.example.com/v1/mcp");
    }
    {
        auto r = validateAndNormalizeResourceIndicator("https://api.example.com:8443/v1?x=1");
        ASSERT_TRUE(r.ok) << r.error;
        EXPECT_EQ(r.normalized, "https://api.example.com:8443/v1?x=1");
    }
    {
        auto r = validateAndNormalizeResourceIndicator("URN:ietf:params:oauth:resource:alpha");
        ASSERT_TRUE(r.ok) << r.error;
        EXPECT_EQ(r.normalized, "urn:ietf:params:oauth:resource:alpha");
    }
    {
        // Loopback http is exempted even when allowInsecureHttp == false.
        auto r1 = validateAndNormalizeResourceIndicator("http://127.0.0.1:8080/api");
        ASSERT_TRUE(r1.ok) << r1.error;
        EXPECT_EQ(r1.normalized, "http://127.0.0.1:8080/api");

        auto r2 = validateAndNormalizeResourceIndicator("HTTP://LOCALHOST:80/api");
        ASSERT_TRUE(r2.ok) << r2.error;
        EXPECT_EQ(r2.normalized, "http://localhost/api");

        auto r3 = validateAndNormalizeResourceIndicator("http://[::1]:9000/api");
        ASSERT_TRUE(r3.ok) << r3.error;
        EXPECT_EQ(r3.normalized, "http://[::1]:9000/api");
    }
}

TEST(ResourceIndicatorTest, ValidateAndNormalize_RejectsInvalidUris)
{
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("not-a-uri").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https:").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https:///only-path").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://user:pass@api.example.com").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/mcp#frag").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/a b").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/a\x01""b").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/a\x7f""b").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/a/../b").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/a/./b").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/.").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com/..").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com:0/a").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("https://api.example.com:70000/a").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("javascript:alert(1)").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("data:text/plain;base64,QQ==").ok);
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("file:///etc/passwd").ok);

    // Plain http non-loopback rejected by default, allowed only with explicit opt-in.
    EXPECT_FALSE(validateAndNormalizeResourceIndicator("http://api.example.com/v1", false).ok);
    auto allowed = validateAndNormalizeResourceIndicator("http://api.example.com/v1", true);
    ASSERT_TRUE(allowed.ok);
    EXPECT_EQ(allowed.normalized, "http://api.example.com/v1");

    // Exceeds 255 characters.
    const std::string tooLong = "https://api.example.com/" + std::string(240, 'a');
    EXPECT_FALSE(validateAndNormalizeResourceIndicator(tooLong).ok);
}

TEST(ResourceIndicatorTest, Canonicalize_DeduplicatesSortsAndEnforcesCap)
{
    auto res = canonicalizeResourceIndicators({
      "https://rs-b.example.com/api",
      "HTTPS://RS-A.EXAMPLE.COM:443/api",
      "https://rs-b.example.com/api"
    });
    ASSERT_TRUE(res.ok) << res.error;
    ASSERT_EQ(res.resources.size(), 2U);
    EXPECT_EQ(res.resources[0], "https://rs-a.example.com/api");
    EXPECT_EQ(res.resources[1], "https://rs-b.example.com/api");

    // 9 raw entries (even if identical) exceed kMaxResourceIndicatorCount before dedup.
    std::vector<std::string> nine(9, "https://rs-a.example.com/api");
    EXPECT_FALSE(canonicalizeResourceIndicators(nine).ok);
}

TEST(ResourceIndicatorTest, ThreeStateAudienceResolutionMatrix)
{
    const std::string clientId = "client-1";
    const std::string rsA = "https://rs-a.example.com";
    const std::string rsB = "https://rs-b.example.com";
    const std::string rsC = "https://rs-c.example.com";

    // State A: Legacy NULL (nullopt)
    {
        auto omitted = resolveIssuedAccessTokenAudience(clientId, std::nullopt, {}, std::nullopt);
        ASSERT_TRUE(omitted.ok);
        EXPECT_EQ(omitted.audience, clientId);

        // Decision 2: strict default (false) rejects inventing a new resource on NULL grant.
        auto strictReject =
          resolveIssuedAccessTokenAudience(clientId, std::nullopt, {}, rsA, false);
        EXPECT_FALSE(strictReject.ok);

        // Explicit opt-in transition flag allows legacy rebind subject to allowlist.
        auto optInAllow =
          resolveIssuedAccessTokenAudience(clientId, std::nullopt, {rsA}, rsA, true);
        ASSERT_TRUE(optInAllow.ok);
        EXPECT_EQ(optInAllow.audience, rsA);

        auto optInDeniedByAllowlist =
          resolveIssuedAccessTokenAudience(clientId, std::nullopt, {rsA}, rsB, true);
        EXPECT_FALSE(optInDeniedByAllowlist.ok);
    }

    // State B: Post-R2 no-resource grant ('[]')
    {
        const std::optional<std::vector<std::string>> emptyApproved = std::vector<std::string>{};
        auto omitted = resolveIssuedAccessTokenAudience(clientId, emptyApproved, {}, std::nullopt);
        ASSERT_TRUE(omitted.ok);
        EXPECT_EQ(omitted.audience, clientId);

        // Even with legacy opt-in enabled, post-R2 '[]' MUST reject inventing a resource.
        auto invented = resolveIssuedAccessTokenAudience(clientId, emptyApproved, {}, rsA, true);
        EXPECT_FALSE(invented.ok);
    }

    // State C (single approved resource): omitted inherits target, never falls back to clientId.
    {
        const std::optional<std::vector<std::string>> single = std::vector<std::string>{rsA};
        auto omitted = resolveIssuedAccessTokenAudience(clientId, single, {}, std::nullopt);
        ASSERT_TRUE(omitted.ok);
        EXPECT_EQ(omitted.audience, rsA);

        auto exact = resolveIssuedAccessTokenAudience(clientId, single, {}, rsA);
        ASSERT_TRUE(exact.ok);
        EXPECT_EQ(exact.audience, rsA);

        auto wrong = resolveIssuedAccessTokenAudience(clientId, single, {}, rsB);
        EXPECT_FALSE(wrong.ok);

        // Admin removed rsA from client allowlist -> rejected on next refresh even if omitted.
        auto revokedByAllowlist =
          resolveIssuedAccessTokenAudience(clientId, single, {rsB}, std::nullopt);
        EXPECT_FALSE(revokedByAllowlist.ok);
    }

    // State C (multiple approved resources): omitted MUST reject ambiguity; explicit subset succeeds.
    {
        const std::optional<std::vector<std::string>> multi = std::vector<std::string>{rsA, rsB};
        auto omitted = resolveIssuedAccessTokenAudience(clientId, multi, {}, std::nullopt);
        EXPECT_FALSE(omitted.ok);

        auto pickB = resolveIssuedAccessTokenAudience(clientId, multi, {}, rsB);
        ASSERT_TRUE(pickB.ok);
        EXPECT_EQ(pickB.audience, rsB);

        auto pickC = resolveIssuedAccessTokenAudience(clientId, multi, {}, rsC);
        EXPECT_FALSE(pickC.ok);
    }
}

TEST(ResourceIndicatorTest, ClientCredentialsAudienceResolution)
{
    const std::string clientId = "m2m-client";
    const std::string rsA = "https://rs-a.example.com";
    const std::string rsB = "https://rs-b.example.com";

    // No allowlist: omitted -> clientId; explicit -> explicit.
    auto r1 = resolveClientCredentialsAudience(clientId, {}, std::nullopt);
    ASSERT_TRUE(r1.ok);
    EXPECT_EQ(r1.audience, clientId);

    auto r2 = resolveClientCredentialsAudience(clientId, {}, rsA);
    ASSERT_TRUE(r2.ok);
    EXPECT_EQ(r2.audience, rsA);

    // Single allowlist entry: omitted auto-binds unique allowed resource.
    auto r3 = resolveClientCredentialsAudience(clientId, {rsA}, std::nullopt);
    ASSERT_TRUE(r3.ok);
    EXPECT_EQ(r3.audience, rsA);

    // Multiple allowlist entries: omitted rejected; explicit allowed succeeds; unallowed rejected.
    EXPECT_FALSE(resolveClientCredentialsAudience(clientId, {rsA, rsB}, std::nullopt).ok);
    auto r4 = resolveClientCredentialsAudience(clientId, {rsA, rsB}, rsB);
    ASSERT_TRUE(r4.ok);
    EXPECT_EQ(r4.audience, rsB);
    EXPECT_FALSE(resolveClientCredentialsAudience(clientId, {rsA}, rsB).ok);
}

TEST(ResourceIndicatorTest, RefreshAudienceRepositoryInvariantAndJsonRoundTrip)
{
    const std::string clientId = "c1";
    const std::string rsA = "https://rs-a.example.com";
    const std::string rsB = "https://rs-b.example.com";

    EXPECT_TRUE(isRefreshAccessAudienceAllowed("", clientId, std::nullopt));
    EXPECT_TRUE(isRefreshAccessAudienceAllowed(clientId, clientId, std::nullopt));
    EXPECT_TRUE(isRefreshAccessAudienceAllowed("", clientId, std::vector<std::string>{}));
    EXPECT_TRUE(isRefreshAccessAudienceAllowed(clientId, clientId, std::vector<std::string>{}));
    EXPECT_FALSE(isRefreshAccessAudienceAllowed(rsA, clientId, std::vector<std::string>{}));
    EXPECT_FALSE(isRefreshAccessAudienceAllowed("", clientId, std::vector<std::string>{rsA}));
    EXPECT_TRUE(isRefreshAccessAudienceAllowed(rsA, clientId, std::vector<std::string>{rsA, rsB}));
    EXPECT_FALSE(isRefreshAccessAudienceAllowed(clientId, clientId, std::vector<std::string>{rsA}));

    const std::string emptyJson = serializeResourceListJson({});
    EXPECT_EQ(emptyJson, "[]");
    auto parsedEmpty = parseResourceListJson(emptyJson);
    ASSERT_TRUE(parsedEmpty.has_value());
    EXPECT_TRUE(parsedEmpty->empty());

    const std::string listJson = serializeResourceListJson({rsA, rsB});
    auto parsedList = parseResourceListJson(listJson);
    ASSERT_TRUE(parsedList.has_value());
    ASSERT_EQ(parsedList->size(), 2U);
    EXPECT_EQ((*parsedList)[0], rsA);
    EXPECT_EQ((*parsedList)[1], rsB);

    EXPECT_FALSE(parseResourceListJson("not-json").has_value());
    EXPECT_FALSE(parseResourceListJson("[123]").has_value());
}

TEST(OfflineAccessPolicyTest, StrictRequiresExplicitConsentAndFailsClosedOnNullopt)
{
    const std::vector<std::string> withRefresh = {"authorization_code", "refresh_token"};
    const std::vector<std::string> withoutRefresh = {"authorization_code"};

    EXPECT_TRUE(shouldIssueRefreshToken("legacy", "openid", std::nullopt, withoutRefresh));
    EXPECT_TRUE(shouldIssueRefreshToken("strict", "openid offline_access", true, withRefresh));
    EXPECT_FALSE(shouldIssueRefreshToken("strict", "openid offline_access", false, withRefresh));
    EXPECT_FALSE(
      shouldIssueRefreshToken("strict", "openid offline_access", std::nullopt, withRefresh)
    );
    EXPECT_FALSE(shouldIssueRefreshToken("strict", "openid", true, withRefresh));
    EXPECT_FALSE(shouldIssueRefreshToken("strict", "openid offline_access", true, withoutRefresh));
}

}  // namespace
}  // namespace fulla::oauth2::protocol
