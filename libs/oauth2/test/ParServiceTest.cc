#include <fulla/oauth2/protocol/ParService.h>
#include <fulla/common/testing/FakeCryptoProvider.h>

#include <gtest/gtest.h>

#include <memory>
#include <string>

using namespace fulla::oauth2::protocol;
using namespace fulla::oauth2::model;

namespace
{

OAuth2Client makeTestClient()
{
    OAuth2Client c;
    c.clientId = "par-client";
    c.clientType = ClientType::CONFIDENTIAL;
    c.redirectUris = {"https://app.example.com/cb"};
    c.allowedScopes = {"openid", "profile"};
    return c;
}

ParRequest makeValidParRequest()
{
    ParRequest r;
    r.clientId = "par-client";
    r.responseType = "code";
    r.redirectUri = "https://app.example.com/cb";
    r.scope = "openid profile";
    r.state = "state-12345678";
    r.codeChallenge = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
    r.codeChallengeMethod = "S256";
    r.nonce = "nonce-abc";
    return r;
}

}  // namespace

TEST(ParServiceTest, CreateConsumeSingleUseAndClientBinding)
{
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    ParService service(crypto, nullptr, 60);
    auto client = makeTestClient();
    const int64_t now = 1700000000;

    auto created = service.createRequest(makeValidParRequest(), client, true, now);
    ASSERT_TRUE(created.ok);
    EXPECT_EQ(created.expiresIn, 60);
    EXPECT_EQ(created.requestUri.rfind(kParRequestUriPrefix, 0), 0u);

    // Wrong client cannot consume it (nor burn it for the real owner)
    auto wrongClient = service.consumeRequest(created.requestUri, "other-client", now + 5);
    EXPECT_EQ(wrongClient.status, ParConsumeStatus::ClientMismatch);

    // Legitimate client consumes it once
    auto ok = service.consumeRequest(created.requestUri, "par-client", now + 10);
    ASSERT_EQ(ok.status, ParConsumeStatus::Ok);
    ASSERT_TRUE(ok.request.has_value());
    EXPECT_EQ(ok.request->redirectUri, "https://app.example.com/cb");
    EXPECT_EQ(ok.request->state, "state-12345678");
    EXPECT_EQ(ok.request->nonce, "nonce-abc");

    // Replay rejected
    auto replay = service.consumeRequest(created.requestUri, "par-client", now + 11);
    EXPECT_EQ(replay.status, ParConsumeStatus::AlreadyConsumed);
}

TEST(ParServiceTest, RejectsExpiredAndMalformedRequests)
{
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    ParService service(crypto, nullptr, 60);
    auto client = makeTestClient();
    const int64_t now = 1700000000;

    // Expiry check
    auto created = service.createRequest(makeValidParRequest(), client, true, now);
    ASSERT_TRUE(created.ok);
    auto expired = service.consumeRequest(created.requestUri, "par-client", now + 61);
    EXPECT_EQ(expired.status, ParConsumeStatus::Expired);

    // Unregistered redirect_uri
    auto badRedirect = makeValidParRequest();
    badRedirect.redirectUri = "https://evil.example.com/cb";
    auto r1 = service.createRequest(badRedirect, client, false, now);
    EXPECT_FALSE(r1.ok);
    EXPECT_EQ(r1.error, "invalid_redirect_uri");

    // Unsupported response_type
    auto badRespType = makeValidParRequest();
    badRespType.responseType = "token";
    auto r2 = service.createRequest(badRespType, client, false, now);
    EXPECT_FALSE(r2.ok);
    EXPECT_EQ(r2.error, "unsupported_response_type");

    // Short state
    auto shortState = makeValidParRequest();
    shortState.state = "123";
    auto r3 = service.createRequest(shortState, client, false, now);
    EXPECT_FALSE(r3.ok);
    EXPECT_EQ(r3.error, "invalid_request");

    // PKCE required when requirePkce=true
    auto noPkce = makeValidParRequest();
    noPkce.codeChallenge.clear();
    noPkce.codeChallengeMethod.clear();
    auto r4 = service.createRequest(noPkce, client, true, now);
    EXPECT_FALSE(r4.ok);
    EXPECT_EQ(r4.error, "invalid_request");

    // PKCE plain rejected
    auto plainPkce = makeValidParRequest();
    plainPkce.codeChallengeMethod = "plain";
    auto r5 = service.createRequest(plainPkce, client, true, now);
    EXPECT_FALSE(r5.ok);
    EXPECT_EQ(r5.error, "invalid_request");
}

TEST(ParServiceTest, CoversValidationEdgeCasesAndStoreFailures)
{
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    auto client = makeTestClient();
    const int64_t now = 1700000000;

    // Uninitialized crypto provider
    ParService uninitService(nullptr, nullptr, 0);
    auto rUninit = uninitService.createRequest(makeValidParRequest(), client, false, now);
    EXPECT_FALSE(rUninit.ok);
    EXPECT_EQ(rUninit.error, "server_error");

    ParService service(crypto, nullptr, 60);

    // Client ID mismatch
    auto badClient = makeValidParRequest();
    badClient.clientId = "wrong-client";
    auto rClient = service.createRequest(badClient, client, false, now);
    EXPECT_FALSE(rClient.ok);
    EXPECT_EQ(rClient.error, "invalid_client");

    // Oversized nonce (> 512 chars)
    auto longNonce = makeValidParRequest();
    longNonce.nonce = std::string(513, 'x');
    auto rNonce = service.createRequest(longNonce, client, false, now);
    EXPECT_FALSE(rNonce.ok);
    EXPECT_EQ(rNonce.error, "invalid_request");

    // Prompt combinations: valid multi-value accepted, prompt=none + login rejected
    auto validPrompt = makeValidParRequest();
    validPrompt.prompt = "login consent";
    auto rPromptOk = service.createRequest(validPrompt, client, true, now);
    EXPECT_TRUE(rPromptOk.ok);

    auto badPrompt = makeValidParRequest();
    badPrompt.prompt = "none consent";
    auto rPromptBad = service.createRequest(badPrompt, client, true, now);
    EXPECT_FALSE(rPromptBad.ok);
    EXPECT_EQ(rPromptBad.error, "invalid_request");

    // Invalid code_challenge format
    auto badChallenge = makeValidParRequest();
    badChallenge.codeChallenge = "not-valid-b64url!!!";
    auto rChallenge = service.createRequest(badChallenge, client, true, now);
    EXPECT_FALSE(rChallenge.ok);
    EXPECT_EQ(rChallenge.error, "invalid_request");

    // Scope exceeds client allowed scopes
    auto badScope = makeValidParRequest();
    badScope.scope = "openid admin:all";
    auto rScope = service.createRequest(badScope, client, true, now);
    EXPECT_FALSE(rScope.ok);
    EXPECT_EQ(rScope.error, "invalid_scope");

    // Invalid request_uri prefix and missing record on consume
    auto rInvalidUri = service.consumeRequest("https://evil.example/uri", "par-client", now);
    EXPECT_EQ(rInvalidUri.status, ParConsumeStatus::InvalidRequestUri);

    auto rNotFound = service.consumeRequest(
      std::string(kParRequestUriPrefix) + "nonexistent-handle", "par-client", now
    );
    EXPECT_EQ(rNotFound.status, ParConsumeStatus::NotFound);

    // Subsequent create triggers purgeExpired for previously expired records
    auto rFresh = service.createRequest(makeValidParRequest(), client, true, now + 120);
    EXPECT_TRUE(rFresh.ok);
    auto rPurged = service.consumeRequest(rPromptOk.requestUri, "par-client", now + 121);
    EXPECT_EQ(rPurged.status, ParConsumeStatus::NotFound);

    // Store save failure returns server_error
    class FailingParStore : public IParStore
    {
    public:
        bool save(const ParRecord &) override { return false; }
        ParConsumeResult consume(const std::string &, const std::string &, int64_t) override
        {
            return {ParConsumeStatus::NotFound, std::nullopt};
        }
        void purgeExpired(int64_t) override {}
    };
    ParService failingService(crypto, std::make_shared<FailingParStore>(), 60);
    auto rSaveFail = failingService.createRequest(makeValidParRequest(), client, true, now);
    EXPECT_FALSE(rSaveFail.ok);
    EXPECT_EQ(rSaveFail.error, "server_error");
}

TEST(ParServiceTest, Rfc8707ResourceValidationCanonicalizationAndAllowlist)
{
    auto crypto = std::make_shared<fulla::common::testing::FakeCryptoProvider>();
    ParService service(crypto, nullptr, 60);
    auto client = makeTestClient();
    client.allowedResources = {"https://api-a.example.test", "https://api-b.example.test:443"};
    const int64_t now = 1700000000;

    // Valid multi-resource request: canonicalized, deduplicated, sorted, fromPar stamped.
    auto reqOk = makeValidParRequest();
    reqOk.resources = {
      "HTTPS://API-B.EXAMPLE.TEST:443",
      "https://api-a.example.test",
      "https://api-b.example.test",
    };
    auto created = service.createRequest(reqOk, client, true, now);
    ASSERT_TRUE(created.ok) << created.error << ": " << created.errorDescription;
    auto consumed = service.consumeRequest(created.requestUri, client.clientId, now + 1);
    ASSERT_EQ(consumed.status, ParConsumeStatus::Ok);
    ASSERT_TRUE(consumed.request.has_value());
    EXPECT_TRUE(consumed.request->fromPar);
    ASSERT_EQ(consumed.request->resources.size(), 2u);
    EXPECT_EQ(consumed.request->resources[0], "https://api-a.example.test");
    EXPECT_EQ(consumed.request->resources[1], "https://api-b.example.test");

    // Disallowed resource against client.allowedResources -> invalid_target.
    auto reqDisallowed = makeValidParRequest();
    reqDisallowed.resources = {"https://api-c.example.test"};
    auto resDisallowed = service.createRequest(reqDisallowed, client, true, now);
    EXPECT_FALSE(resDisallowed.ok);
    EXPECT_EQ(resDisallowed.error, "invalid_target");

    // Fragment / malformed URI -> invalid_target.
    auto reqFrag = makeValidParRequest();
    reqFrag.resources = {"https://api-a.example.test#frag"};
    auto resFrag = service.createRequest(reqFrag, client, true, now);
    EXPECT_FALSE(resFrag.ok);
    EXPECT_EQ(resFrag.error, "invalid_target");

    // Plain http non-loopback rejected by default, accepted when allowInsecureResourceUri=true.
    auto clientUnrestricted = makeTestClient();
    auto reqHttp = makeValidParRequest();
    reqHttp.resources = {"http://api-a.example.test"};
    auto resHttpBlocked = service.createRequest(reqHttp, clientUnrestricted, true, now);
    EXPECT_FALSE(resHttpBlocked.ok);
    EXPECT_EQ(resHttpBlocked.error, "invalid_target");

    service.setAllowInsecureResourceUri(true);
    auto resHttpAllowed = service.createRequest(reqHttp, clientUnrestricted, true, now);
    EXPECT_TRUE(resHttpAllowed.ok);
}
