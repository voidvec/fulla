#include <drogon/drogon_test.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <fulla/common/utils/MemoryFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>
#include <fulla/drogon/controllers/MfaController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/validation/RuleSet.h>

#include <memory>
#include <string>
#include <vector>

DROGON_TEST(Integration_P0_BackchannelLogoutUri_SsrfHardeningRejectsBypassForms)
{
    using fulla::drogon::validation::RuleSet;

    const std::vector<std::string> blockedUris = {
      "https://[::FFFF:127.0.0.1]/logout",
      "https://[0:0:0:0:0:ffff:127.0.0.1]/logout",
      "https://[::ffff:7f00:1]/logout",
      "https://2130706433/logout",
      "https://0x7f000001/logout",
      "https://100.64.0.1/logout",
      "https://sub.localhost/logout",
      "https://metadata.local/logout",
      "https://[fe80::1%25eth0]/logout",
      "https://[ff02::1]/logout",
      "https://169.254.169.254/latest/meta-data/"
    };

    for (const auto &uri : blockedUris)
    {
        auto err = RuleSet::validateBackchannelLogoutUri(uri);
        CHECK(err.has_value());
    }

    auto ok = RuleSet::validateBackchannelLogoutUri("https://rp.example.com/backchannel-logout");
    CHECK(!ok.has_value());
}

DROGON_TEST(Integration_P0_MfaVerifyLogin_RateLimiterBlocksBruteForce)
{
    auto &rl = fulla::common::utils::RateLimiter::instance();
    const auto savedCfg = rl.getConfig();

    fulla::common::utils::RateLimiterConfig strictCfg;
    strictCfg.maxFailures = 2;
    strictCfg.windowSeconds = std::chrono::seconds{60};
    rl.configure(strictCfg);

    // Pre-seed failures for this synthetic (peer_ip, mfa_token) key and verify
    // MfaController::verifyLogin short-circuits with 429 + Retry-After before
    // touching the DB or TOTP verifier.
    const std::string token = "rate-limit-test-mfa-token";
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Post);
    req->setParameter("mfa_token", token);
    req->setParameter("code", "000000");
    req->setParameter("client_id", "test-client");
    req->setParameter("redirect_uri", "https://app.example.com/cb");

    const std::string key = "mfa_verify:" + req->peerAddr().toIp() + ":" + token;
    rl.recordFailure(key);
    rl.recordFailure(key);

    fulla::drogon::controllers::MfaController ctrl;
    drogon::HttpResponsePtr captured;
    ctrl.verifyLogin(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });

    rl.recordSuccess(key);
    rl.configure(savedCfg);

    REQUIRE(captured != nullptr);
    CHECK(captured->getStatusCode() == drogon::k429TooManyRequests);
    CHECK(!captured->getHeader("Retry-After").empty());
    auto json = captured->getJsonObject();
    REQUIRE(json != nullptr);
    CHECK((*json)["error"].asString() == "rate_limited");
}

DROGON_TEST(Integration_P0_MfaVerifyLogin_P24aAsyncFailureRateLimiterBlocksBruteForce)
{
    fulla::common::utils::RateLimiterConfig strictCfg;
    strictCfg.maxFailures = 2;
    strictCfg.windowSeconds = std::chrono::seconds{60};
    auto asyncLimiter = std::make_shared<fulla::common::utils::MemoryFailureRateLimiter>(strictCfg);

    const std::string token = "p24a-async-rl-test-mfa-token";
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Post);
    req->setParameter("mfa_token", token);
    req->setParameter("code", "000000");
    req->setParameter("client_id", "test-client");
    req->setParameter("redirect_uri", "https://app.example.com/cb");

    const std::string key = "mfa_verify:" + req->peerAddr().toIp() + ":" + token;
    asyncLimiter->recordFailure(key, []() {});
    asyncLimiter->recordFailure(key, []() {});

    fulla::drogon::controllers::MfaController ctrl;
    ctrl.setFailureRateLimiter(asyncLimiter);

    drogon::HttpResponsePtr captured;
    ctrl.verifyLogin(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });

    REQUIRE(captured != nullptr);
    CHECK(captured->getStatusCode() == drogon::k429TooManyRequests);
    CHECK(!captured->getHeader("Retry-After").empty());
    auto json = captured->getJsonObject();
    REQUIRE(json != nullptr);
    CHECK((*json)["error"].asString() == "rate_limited");
}
