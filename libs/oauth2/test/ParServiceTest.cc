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
