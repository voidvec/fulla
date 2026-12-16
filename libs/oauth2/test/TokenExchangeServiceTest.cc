#include <fulla/oauth2/protocol/TokenCrypto.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>
#include <fulla/oauth2/protocol/TokenExchangeService.h>
#include <fulla/common/observability/AuditEvent.h>
#include <fulla/common/testing/FakeCryptoProvider.h>

#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fulla::oauth2::protocol
{
namespace
{

class FakeExchangeTokenRepo : public fulla::oauth2::repository::ITokenRepository
{
  public:
    std::unordered_map<std::string, fulla::oauth2::model::OAuth2AccessToken> accessTokens;
    bool failSaveAccessToken = false;

    void saveAccessToken(
      const fulla::oauth2::model::OAuth2AccessToken &token,
      VoidCallback &&cb
    ) override
    {
        accessTokens[token.token] = token;
        if (cb)
            cb();
    }

    void saveAccessTokenChecked(
      const fulla::oauth2::model::OAuth2AccessToken &token,
      SaveResultCallback &&cb
    ) override
    {
        if (failSaveAccessToken)
        {
            if (cb)
                cb(false);
            return;
        }
        accessTokens[token.token] = token;
        if (cb)
            cb(true);
    }

    void getAccessToken(const std::string &token, AccessTokenCallback &&cb) override
    {
        auto it = accessTokens.find(token);
        if (it == accessTokens.end())
            cb(std::nullopt);
        else
            cb(it->second);
    }

    void saveRefreshToken(const fulla::oauth2::model::OAuth2RefreshToken &, VoidCallback &&cb) override
    {
        if (cb)
            cb();
    }
    void getRefreshToken(const std::string &, RefreshTokenCallback &&cb) override { cb(std::nullopt); }
    void revokeRefreshToken(const std::string &, VoidCallback &&cb) override
    {
        if (cb)
            cb();
    }
    void atomicRevokeRefreshToken(const std::string &, RefreshTokenCallback &&cb) override
    {
        cb(std::nullopt);
    }
    void revokeTokenFamily(const std::string &, VoidCallback &&cb) override
    {
        if (cb)
            cb();
    }
    void introspectToken(const std::string &, TokenIntrospectionCallback &&cb) override
    {
        cb(std::nullopt);
    }
    void incrementIntrospectCount(const std::string &, VoidCallback &&cb) override
    {
        if (cb)
            cb();
    }
    void revokeAccessToken(const std::string &, const std::string &, VoidCallback &&cb) override
    {
        if (cb)
            cb();
    }
    void purgeExpired() override {}
    bool supportsTransactions() const override { return false; }
    bool supportsCas() const override { return false; }
};

class FakeDelegationPolicyRepo : public fulla::oauth2::repository::IDelegationPolicyRepository
{
  public:
    std::vector<fulla::oauth2::repository::DelegationPolicy> policies;
    bool failLookup = false;

    void findEnabledByActor(const std::string &actorClientId, PolicyListCallback &&cb) override
    {
        if (failLookup)
        {
            cb(std::nullopt);
            return;
        }
        std::vector<fulla::oauth2::repository::DelegationPolicy> out;
        for (const auto &p : policies)
        {
            if (p.enabled && p.actorClientId == actorClientId)
                out.push_back(p);
        }
        cb(std::move(out));
    }

    void listPolicies(const std::optional<std::string> &, PolicyListCallback &&cb) override
    {
        cb(policies);
    }
    void getPolicy(int64_t, PolicyCallback &&cb) override { cb(std::nullopt); }
    void createPolicy(
      const fulla::oauth2::repository::DelegationPolicy &p,
      PolicyCallback &&cb
    ) override
    {
        policies.push_back(p);
        cb(p);
    }
    void updatePolicy(
      const fulla::oauth2::repository::DelegationPolicy &,
      PolicyCallback &&cb
    ) override
    {
        cb(std::nullopt);
    }
    void deletePolicy(int64_t, BoolCallback &&cb) override { cb(false); }
};

TEST(TokenExchangePolicyTest, GrantOptInDcrAndTargetResolution)
{
    // P0 red-line: empty allowed_grant_types MUST NOT allow token-exchange.
    EXPECT_FALSE(clientExplicitlyAllowsTokenExchange({}));
    EXPECT_FALSE(clientExplicitlyAllowsTokenExchange({"authorization_code", "client_credentials"}));
    EXPECT_TRUE(clientExplicitlyAllowsTokenExchange({kGrantTypeTokenExchange}));

    // Decision 1A: DCR forbids token-exchange while Admin knows all 5 grants.
    EXPECT_TRUE(isKnownGrantType(kGrantTypeTokenExchange));
    EXPECT_FALSE(isDcrAllowedGrantType(kGrantTypeTokenExchange));
    EXPECT_TRUE(isDcrAllowedGrantType("authorization_code"));

    // Decision 2A: resource & audience dual support with equivalence check.
    auto r1 = resolveTargetExchangeResource("HTTPS://RS-B.EXAMPLE.COM:443", std::nullopt, false);
    EXPECT_TRUE(r1.ok);
    EXPECT_EQ(r1.target, "https://rs-b.example.com");

    auto r2 = resolveTargetExchangeResource(std::nullopt, "https://rs-b.example.com", false);
    EXPECT_TRUE(r2.ok);
    EXPECT_EQ(r2.target, "https://rs-b.example.com");

    auto r3 = resolveTargetExchangeResource(
      "https://rs-b.example.com", "HTTPS://RS-B.EXAMPLE.COM:443", false
    );
    EXPECT_TRUE(r3.ok);
    EXPECT_EQ(r3.target, "https://rs-b.example.com");

    auto rMismatch = resolveTargetExchangeResource(
      "https://rs-a.example.com", "https://rs-b.example.com", false
    );
    EXPECT_FALSE(rMismatch.ok);
    EXPECT_EQ(rMismatch.errorCode, "invalid_target");

    auto rNone = resolveTargetExchangeResource(std::nullopt, std::nullopt, false);
    EXPECT_FALSE(rNone.ok);
}

TEST(TokenExchangePolicyTest, ScopeIntersectionAndTtlMonotonicity)
{
    auto ok = computeDelegatedScopes(
      std::string("read:orders"),
      "openid read:orders write:orders offline_access",
      {"read:orders", "write:orders"},
      "read:orders offline_access"
    );
    EXPECT_TRUE(ok.ok);
    EXPECT_EQ(ok.scope, "read:orders");

    auto offlineRejected = computeDelegatedScopes(
      std::string("read:orders offline_access"),
      "read:orders offline_access",
      {"read:orders", "offline_access"},
      "read:orders offline_access"
    );
    EXPECT_FALSE(offlineRejected.ok);

    auto escalated = computeDelegatedScopes(
      std::string("admin:all"), "read:orders", {"read:orders", "admin:all"}, "read:orders admin:all"
    );
    EXPECT_FALSE(escalated.ok);

    // Omitted scope strips offline_access and intersects cleanly.
    auto omitted = computeDelegatedScopes(
      std::nullopt, "openid read:orders offline_access", {"read:orders"}, "read:orders"
    );
    EXPECT_TRUE(omitted.ok);
    EXPECT_EQ(omitted.scope, "read:orders");

    EXPECT_EQ(computeExchangedTtl(1200, 1000, 300, 300, 3600), 200);
    EXPECT_EQ(computeExchangedTtl(2000, 1000, 180, 300, 3600), 180);
    EXPECT_EQ(computeExchangedTtl(1000, 1000, 300, 300, 3600), 0);
}

TEST(TokenExchangeServiceTest, EndToEndEnforcesAllSixSecurityRedLines)
{
    auto tokens = std::make_shared<FakeExchangeTokenRepo>();
    auto policies = std::make_shared<FakeDelegationPolicyRepo>();
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    auto svc = std::make_shared<TokenExchangeService>(
      tokens,
      policies,
      crypto,
      nullptr,
      /*accessTokenTtlSeconds=*/3600,
      /*exchangeMaxTtlSeconds=*/300,
      "https://auth.example.com",
      /*allowInsecureResourceUri=*/false,
      /*emitActorClaim=*/true
    );

    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch()
    )
                          .count();

    const std::string rawSubjectToken = "subject-at-raw-1234567890";
    const std::string subjectHash = hashToken(*crypto, rawSubjectToken);
    fulla::oauth2::model::OAuth2AccessToken subjectAt;
    subjectAt.token = subjectHash;
    subjectAt.clientId = "frontend-app";
    subjectAt.userId = "user-uuid-alice";
    subjectAt.scope = "openid read:orders write:orders offline_access";
    subjectAt.issuedAt = now - 60;
    subjectAt.notBefore = now - 60;
    subjectAt.expiresAt = now + 240;  // 240s remaining < 300s cap
    subjectAt.audience = "https://bff.example.com";
    subjectAt.orgId = 42;
    tokens->accessTokens[subjectHash] = subjectAt;

    fulla::oauth2::model::OAuth2Client actor;
    actor.clientId = "bff-service";
    actor.clientType = fulla::oauth2::model::ClientType::CONFIDENTIAL;
    actor.allowedGrantTypes = {kGrantTypeTokenExchange};
    actor.allowedScopes = {"read:orders", "write:orders"};
    actor.allowedResources = {"https://rs-orders.example.com"};

    fulla::oauth2::repository::DelegationPolicy pol;
    pol.id = 1;
    pol.actorClientId = "bff-service";
    pol.allowedSubjectAudiences = {"https://bff.example.com"};
    pol.allowedTargetResources = {"https://rs-orders.example.com"};
    pol.allowedScopes = "read:orders";
    pol.maxTtlSeconds = 300;
    pol.orgId = 42;
    pol.enabled = true;
    policies->policies.push_back(pol);

    auto run = [&](const TokenExchangeRequest &req) {
        Json::Value outBody;
        int outStatus = 0;
        svc->exchange(req, [&](const Json::Value &b, int s) {
            outBody = b;
            outStatus = s;
        });
        return std::make_pair(outStatus, outBody);
    };

    // 1. Happy path -> 200 OK, TTL <= 240, preserved sub & org_id, non-consuming.
    {
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        auto [status, body] = run(req);
        ASSERT_EQ(status, 200);
        EXPECT_EQ(body["issued_token_type"].asString(), kTokenTypeAccessToken);
        EXPECT_EQ(body["token_type"].asString(), "Bearer");
        EXPECT_EQ(body["scope"].asString(), "read:orders");
        EXPECT_LE(body["expires_in"].asInt64(), 240);
        EXPECT_GT(body["expires_in"].asInt64(), 0);
        EXPECT_FALSE(body.isMember("refresh_token"));
        EXPECT_FALSE(body.isMember("id_token"));

        const std::string newHash = hashToken(*crypto, body["access_token"].asString());
        ASSERT_EQ(tokens->accessTokens.count(newHash), 1u);
        const auto &issued = tokens->accessTokens[newHash];
        EXPECT_EQ(issued.userId, "user-uuid-alice");  // subject never replaced by actor
        EXPECT_EQ(issued.clientId, "bff-service");
        EXPECT_EQ(issued.audience, "https://rs-orders.example.com");
        ASSERT_TRUE(issued.orgId.has_value());
        EXPECT_EQ(*issued.orgId, 42);
        ASSERT_TRUE(issued.exchangedFromTokenHash.has_value());
        EXPECT_EQ(*issued.exchangedFromTokenHash, subjectHash);
        // Original subject token remains active (non-consuming).
        EXPECT_FALSE(tokens->accessTokens[subjectHash].revoked);
    }

    // 2. Empty allowedGrantTypes -> 400 unauthorized_client.
    {
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.actorClient.allowedGrantTypes.clear();
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        auto [status, body] = run(req);
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "unauthorized_client");
    }

    // 3. actor_token supplied -> 400 invalid_request.
    {
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.actorToken = "forged-actor";
        auto [status, body] = run(req);
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "invalid_request");
    }

    // 4. Scope escalation (write:orders not in policy) -> 400 invalid_scope.
    {
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "write:orders";
        auto [status, body] = run(req);
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "invalid_scope");
    }

    // 5. Cross-tenant mismatch -> 400 invalid_request (RFC 8693 §2.2.2).
    {
        tokens->accessTokens[subjectHash].orgId = 99;
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        auto [status, body] = run(req);
        tokens->accessTokens[subjectHash].orgId = 42;
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "invalid_request");
    }

    // 6. Chained exchange (exchangedFromTokenHash set even without actorClaim) -> 400 invalid_request.
    {
        tokens->accessTokens[subjectHash].exchangedFromTokenHash = "sha256:prev-hop";
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        auto [status, body] = run(req);
        tokens->accessTokens[subjectHash].exchangedFromTokenHash.reset();
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "invalid_request");
    }

    // 6b. Fail-closed when emitActorClaim=false in delegation mode -> 400 invalid_request.
    {
        auto disabledActSvc = std::make_shared<TokenExchangeService>(
          tokens, policies, crypto, nullptr, 3600, 300, "https://auth.example.com", false, false
        );
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        int status = 0;
        Json::Value body;
        disabledActSvc->exchange(req, [&](const Json::Value &r, int s) {
            body = r;
            status = s;
        });
        EXPECT_EQ(status, 400);
        EXPECT_EQ(body["error"].asString(), "invalid_request");
    }

    // 7. Policy lookup failure -> 500 server_error.
    {
        policies->failLookup = true;
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        auto [status, body] = run(req);
        policies->failLookup = false;
        EXPECT_EQ(status, 500);
        EXPECT_EQ(body["error"].asString(), "server_error");
    }

    // 8. saveAccessTokenChecked failure -> 500 server_error (fail-visible).
    {
        tokens->failSaveAccessToken = true;
        TokenExchangeRequest req;
        req.actorClient = actor;
        req.subjectToken = rawSubjectToken;
        req.subjectTokenType = kTokenTypeAccessToken;
        req.resource = "https://rs-orders.example.com";
        req.scope = "read:orders";
        auto [status, body] = run(req);
        tokens->failSaveAccessToken = false;
        EXPECT_EQ(status, 500);
        EXPECT_EQ(body["error"].asString(), "server_error");
    }
}

class CapturingAuditSink : public fulla::common::ports::IAuditSink
{
  public:
    std::vector<fulla::common::observability::AuditEvent> events;

    void record(const fulla::common::observability::AuditEvent &event) override
    {
        events.push_back(event);
    }
};

TEST(TokenExchangeServiceTest, D2SingleHopActorClaimChainedGuardAndStructuredAudit)
{
    auto tokens = std::make_shared<FakeExchangeTokenRepo>();
    auto policies = std::make_shared<FakeDelegationPolicyRepo>();
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    auto audit = std::make_shared<CapturingAuditSink>();

    // D2: enable single-hop actor claim emission.
    auto svc = std::make_shared<TokenExchangeService>(
      tokens,
      policies,
      crypto,
      audit,
      /*accessTokenTtlSeconds=*/3600,
      /*exchangeMaxTtlSeconds=*/300,
      "https://auth.example.com",
      /*allowInsecureResourceUri=*/false,
      /*emitActorClaim=*/true
    );

    const std::string rawSubjectToken = "raw-wave3-subject-at-secret";
    const std::string subjectHash = hashToken(*crypto, rawSubjectToken);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();

    fulla::oauth2::model::OAuth2AccessToken subjectAt;
    subjectAt.token = subjectHash;
    subjectAt.clientId = "fe-app";
    subjectAt.userId = "user-wave3-alice";
    subjectAt.scope = "openid read:orders write:orders";
    subjectAt.issuedAt = now;
    subjectAt.notBefore = now;
    subjectAt.expiresAt = now + 1800;
    subjectAt.audience = "https://mcp.example.com";
    subjectAt.orgId = 77;
    tokens->accessTokens[subjectHash] = subjectAt;

    fulla::oauth2::repository::DelegationPolicy pol1;
    pol1.id = 1;
    pol1.actorClientId = "mcp-agent-1";
    pol1.allowedSubjectAudiences = {"https://mcp.example.com"};
    pol1.allowedTargetResources = {"https://rs-orders.example.com"};
    pol1.allowedScopes = "read:orders";
    pol1.maxTtlSeconds = 180;
    pol1.orgId = 77;
    pol1.enabled = true;
    policies->policies.push_back(pol1);

    // Even if a second policy would otherwise permit rs-orders -> rs-billing,
    // single-hop guard must reject exchanging a token that already carries actorClaim.
    fulla::oauth2::repository::DelegationPolicy pol2;
    pol2.id = 2;
    pol2.actorClientId = "mcp-agent-1";
    pol2.allowedSubjectAudiences = {"https://rs-orders.example.com"};
    pol2.allowedTargetResources = {"https://rs-billing.example.com"};
    pol2.allowedScopes = "read:orders";
    pol2.maxTtlSeconds = 120;
    pol2.orgId = 77;
    pol2.enabled = true;
    policies->policies.push_back(pol2);

    fulla::oauth2::model::OAuth2Client actor;
    actor.clientId = "mcp-agent-1";
    actor.clientType = fulla::oauth2::model::ClientType::CONFIDENTIAL;
    actor.allowedGrantTypes = {std::string(kGrantTypeTokenExchange)};
    actor.allowedScopes = {"read:orders", "write:orders"};
    actor.allowedResources = {"https://rs-orders.example.com", "https://rs-billing.example.com"};

    auto run = [&](const TokenExchangeRequest &req) {
        int status = 0;
        Json::Value body;
        svc->exchange(req, [&](const Json::Value &b, int s) {
            body = b;
            status = s;
        });
        return std::make_pair(status, body);
    };

    // 1. First hop succeeds and persists single-hop actorClaim + provenance hash.
    TokenExchangeRequest hop1;
    hop1.actorClient = actor;
    hop1.subjectToken = rawSubjectToken;
    hop1.subjectTokenType = kTokenTypeAccessToken;
    hop1.resource = "https://rs-orders.example.com";
    hop1.scope = "read:orders";
    auto [s1, b1] = run(hop1);
    ASSERT_EQ(s1, 200);
    const std::string exchangedRaw = b1["access_token"].asString();
    ASSERT_FALSE(exchangedRaw.empty());

    const std::string exchangedHash = hashToken(*crypto, exchangedRaw);
    ASSERT_EQ(tokens->accessTokens.count(exchangedHash), 1u);
    const auto &minted = tokens->accessTokens.at(exchangedHash);
    ASSERT_TRUE(minted.actorClaim.has_value());
    EXPECT_EQ(*minted.actorClaim, "{\"sub\":\"mcp-agent-1\"}");
    ASSERT_TRUE(minted.exchangedFromTokenHash.has_value());
    EXPECT_EQ(*minted.exchangedFromTokenHash, subjectHash);
    EXPECT_EQ(minted.userId, "user-wave3-alice");
    EXPECT_EQ(minted.clientId, "mcp-agent-1");
    EXPECT_EQ(minted.orgId, std::optional<int>(77));

    // Verify TokenIntrospection::toJson() emits RFC 8693 §4.1 act object only when set.
    fulla::oauth2::model::TokenIntrospection intro;
    intro.active = true;
    intro.sub = minted.userId;
    intro.clientId = minted.clientId;
    intro.actorClaim = minted.actorClaim;
    const Json::Value introJson = intro.toJson();
    ASSERT_TRUE(introJson.isMember("act"));
    EXPECT_EQ(introJson["act"]["sub"].asString(), "mcp-agent-1");

    fulla::oauth2::model::TokenIntrospection plainIntro;
    plainIntro.active = true;
    plainIntro.sub = "user-wave3-alice";
    EXPECT_FALSE(plainIntro.toJson().isMember("act"));

    // Verify structured audit event for token_exchanged and zero plaintext token leakage.
    ASSERT_FALSE(audit->events.empty());
    const auto &okEv = audit->events.back();
    EXPECT_EQ(okEv.action, "token_exchanged");
    EXPECT_EQ(okEv.outcome, "success");
    EXPECT_EQ(okEv.details["actor_client_id"].asString(), "mcp-agent-1");
    EXPECT_EQ(okEv.details["subject_user_id"].asString(), "user-wave3-alice");
    EXPECT_EQ(okEv.details["subject_aud"].asString(), "https://mcp.example.com");
    EXPECT_EQ(okEv.details["target_aud"].asString(), "https://rs-orders.example.com");
    EXPECT_EQ(okEv.details["effective_scope"].asString(), "read:orders");
    EXPECT_EQ(okEv.details["org_id"].asInt64(), 77);
    EXPECT_EQ(okEv.details["exchanged_from_hash"].asString(), subjectHash);
    EXPECT_TRUE(okEv.details["actor_claim_emitted"].asBool());
    Json::StreamWriterBuilder sw;
    sw["indentation"] = "";
    const std::string okDetailsStr = Json::writeString(sw, okEv.details);
    EXPECT_EQ(okDetailsStr.find(rawSubjectToken), std::string::npos);
    EXPECT_EQ(okDetailsStr.find(exchangedRaw), std::string::npos);

    // 2. Second hop (using the exchanged token as subject_token) MUST be rejected.
    TokenExchangeRequest hop2;
    hop2.actorClient = actor;
    hop2.subjectToken = exchangedRaw;
    hop2.subjectTokenType = kTokenTypeAccessToken;
    hop2.resource = "https://rs-billing.example.com";
    hop2.scope = "read:orders";
    auto [s2, b2] = run(hop2);
    EXPECT_EQ(s2, 400);
    EXPECT_EQ(b2["error"].asString(), "invalid_request");
    ASSERT_GE(audit->events.size(), 2u);
    const auto &denyEv = audit->events.back();
    EXPECT_EQ(denyEv.action, "token_exchange_denied");
    EXPECT_EQ(denyEv.outcome, "failure");
    EXPECT_EQ(denyEv.details["reason"].asString(), "chained_exchange_rejected");
    EXPECT_EQ(denyEv.details["exchanged_from_hash"].asString(), exchangedHash);
}

}  // namespace
}  // namespace fulla::oauth2::protocol
