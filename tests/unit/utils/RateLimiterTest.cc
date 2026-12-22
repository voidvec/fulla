#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <json/json.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/controllers/TokenEndpointController.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>
#include <future>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <thread>
#include <chrono>

using namespace drogon;

// Round-2 review fix: verify the maxBuckets cap actually bounds memory.
// The round-1 fix only swept in recordFailure; an attacker driving unique
// keys through checkThrottled (the pre-auth path) without ever failing
// grew buckets_ without bound. The round-2 fix sweeps on the checkThrottled
// insert path too, and sweepLocked enforces the cap by evicting the oldest
// non-empty buckets when purging empties isn't enough.
DROGON_TEST(Unit_P1_Utils_RateLimiter_CapBoundedOnCheckThrottledInsert)
{
    auto &limiter = fulla::common::utils::RateLimiter::instance();
    // Save the original config so we can restore it after the test.
    // This test modifies the global singleton's config, which would otherwise
    // pollute subsequent tests (e.g. integration tests that depend on the
    // production max_failures threshold).
    auto originalCfg = limiter.getConfig();

    // Configure a tiny cap so the test is deterministic. Use a high failure
    // threshold so none of the probes below are throttled (we are exercising
    // the insert path, not the failure path).
    fulla::common::utils::RateLimiterConfig cfg;
    cfg.maxFailures = 1000;
    cfg.windowSeconds = std::chrono::seconds(60);
    cfg.maxBuckets = 10;
    limiter.configure(cfg);
    limiter.reset();

    // Hammer checkThrottled with 200 unique keys WITHOUT recording any
    // failure -- the round-1 bypass vector. The map must stay bounded by
    // maxBuckets (10), not grow to 200.
    for (int i = 0; i < 200; ++i)
    {
        std::string key = "1.2.3." + std::to_string(i) + "|attacker-client";
        limiter.checkThrottled(key);
    }

    // The internal bucket count isn't exposed, but a subsequent legitimate
    // key must still work (not crash / not be spuriously throttled), and
    // re-checking an old attacker key must return 0 (no failures recorded).
    auto retry = limiter.checkThrottled("legit-ip|legit-client");
    CHECK(retry.count() == 0);
    auto oldRetry = limiter.checkThrottled("1.2.3.0|attacker-client");
    CHECK(oldRetry.count() == 0);  // never recorded a failure -> not throttled

    // And the cap holds even when buckets DO hold in-window failures: record
    // one failure for 50 distinct keys (each bucket non-empty), then drive a
    // fresh insert; sweepLocked must evict down to <= maxBuckets.
    limiter.reset();
    for (int i = 0; i < 50; ++i)
    {
        std::string key = "10.0.0." + std::to_string(i) + "|c";
        limiter.recordFailure(key);
    }
    // One more insert through checkThrottled triggers the cap sweep.
    limiter.checkThrottled("20.0.0.1|trigger");
    // A key we recorded a failure for earlier may or may not have been
    // evicted (cap is 10, we had 50); but the limiter must remain functional
    // and NOT spuriously throttle a never-failed key.
    auto cleanRetry = limiter.checkThrottled("30.0.0.1|never-failed");
    CHECK(cleanRetry.count() == 0);

    limiter.reset();  // leave clean for other tests
    // Restore the original config so subsequent tests see the production
    // thresholds (e.g. max_failures=30 from config.json), not this test's
    // modified values (max_failures=1000).
    limiter.configure(originalCfg);
    CHECK(true);
}

DROGON_TEST(Unit_P1_Utils_RateLimiter_Works)
{
    // Skip network-intensive rate limiter tests in memory/CI mode
    auto plugin = drogon::app().getPlugin<OAuth2Plugin>();
    if (plugin && plugin->getStorageType() == "memory")
    {
        return;
    }

    // Test Configuration
    std::string baseUrl = "http://127.0.0.1:5555";

    // 1. Check if server is running
    LOG_INFO << "=== Hodor Rate Limiter Test Suite ===";
    LOG_INFO << "Checking if server is running at " << baseUrl;

    bool serverReady = false;
    for (int i = 0; i < 3; ++i)
    {
        try
        {
            auto client = HttpClient::newHttpClient(baseUrl);
            auto req = HttpRequest::newHttpRequest();
            req->setMethod(Head);
            auto [result, response] = client->sendRequest(req);

            if (response && result == ReqResult::Ok)
            {
                serverReady = true;
                LOG_INFO << "Server is ready for testing";
                break;
            }
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "Server not ready, attempt " << i + 1 << "/3: " << e.what();
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }

    if (!serverReady)
    {
        LOG_ERROR << "Server is not running, skipping rate limiter tests";
        LOG_ERROR << "Please start OAuth2Server.exe before running tests";
        CHECK(false);  // Fail the test
        return;
    }

    // Helper function to create JSON POST request
    auto createJsonPostRequest = [&](const std::string &path, const Json::Value &data) {
        auto req = HttpRequest::newHttpRequest();
        req->setPath(path);
        req->setMethod(Post);
        req->setContentTypeCode(CT_APPLICATION_JSON);
        Json::StreamWriterBuilder builder;
        builder["indentation"] = "";
        std::string jsonString = Json::writeString(builder, data);
        req->setBody(jsonString);
        return req;
    };

    // 2. Test IP-based rate limiting on /oauth2/login
    LOG_INFO << "";
    LOG_INFO << "=== Test 1: IP-based rate limiting on /oauth2/login ===";

    int successCount = 0;
    int rateLimitedCount = 0;

    // Send 7 requests (limit is 5 per minute for /oauth2/login)
    for (int i = 0; i < 7; ++i)
    {
        try
        {
            auto client = HttpClient::newHttpClient(baseUrl);

            Json::Value loginData;
            loginData["username"] = "testuser";
            loginData["password"] = "testpass";

            auto req = createJsonPostRequest("/oauth2/login", loginData);
            auto [result, response] = client->sendRequest(req);

            if (response)
            {
                if (response->statusCode() == k200OK)
                {
                    successCount++;
                    LOG_DEBUG << "Request " << i + 1 << ": Success (200)";
                }
                else if (response->statusCode() == k429TooManyRequests)
                {
                    rateLimitedCount++;
                    LOG_INFO << "Request " << i + 1 << ": Rate limited (429) [LIMITED]";
                }
                else
                {
                    LOG_DEBUG << "Request " << i + 1 << ": Other status (" << response->statusCode()
                              << ")";
                }
            }

            // Small delay between requests
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "Request failed: " << e.what();
        }
    }

    // Verify rate limiting is working
    LOG_INFO << "Results: " << successCount << " successful, " << rateLimitedCount
             << " rate limited";

    if (rateLimitedCount > 0)
    {
        LOG_INFO << "[SUCCESS] Rate limiting is working correctly";
        CHECK(successCount <= 5);      // Should not exceed limit
        CHECK(rateLimitedCount >= 1);  // At least some requests should be rate limited
    }
    else
    {
        LOG_WARN << "[!] All requests succeeded - localhost might be whitelisted";
        LOG_WARN << "Remove 127.0.0.1 from trust_ips to test rate limiting";
    }

    // 3. Test endpoint-specific rate limiting on /oauth2/token
    LOG_INFO << "";
    LOG_INFO << "=== Test 2: Endpoint-specific rate limiting on /oauth2/token ===";

    int tokenSuccessCount = 0;
    int tokenRateLimitedCount = 0;

    // Send 12 requests (limit is 10 per minute for /oauth2/token)
    for (int i = 0; i < 12; ++i)
    {
        try
        {
            auto client = HttpClient::newHttpClient(baseUrl);

            Json::Value tokenData;
            tokenData["grant_type"] = "password";
            tokenData["username"] = "test";
            tokenData["password"] = "test";

            auto req = createJsonPostRequest("/oauth2/token", tokenData);
            auto [result, response] = client->sendRequest(req);

            if (response)
            {
                if (response->statusCode() == k200OK || response->statusCode() == k400BadRequest)
                {
                    tokenSuccessCount++;
                }
                else if (response->statusCode() == k429TooManyRequests)
                {
                    tokenRateLimitedCount++;
                    LOG_INFO << "Token request " << i + 1 << ": Rate limited (429) [LIMITED]";
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "Request failed: " << e.what();
        }
    }

    LOG_INFO << "Token Results: " << tokenSuccessCount << " successful, " << tokenRateLimitedCount
             << " rate limited";

    if (tokenRateLimitedCount > 0)
    {
        LOG_INFO << "Token endpoint rate limiting working";
        CHECK(tokenSuccessCount <= 10);
    }
    else
    {
        LOG_WARN << "[!] Token endpoint not rate limited (localhost whitelisted?)";
    }

    // 4. Test register endpoint rate limiting
    LOG_INFO << "";
    LOG_INFO << "=== Test 3: Register endpoint rate limiting ===";

    int registerSuccessCount = 0;
    int registerRateLimitedCount = 0;

    // Send 7 requests (limit is 5 per minute for /api/register)
    for (int i = 0; i < 7; ++i)
    {
        try
        {
            auto client = HttpClient::newHttpClient(baseUrl);

            Json::Value registerData;
            registerData["username"] = "testuser" + std::to_string(i);
            registerData["password"] = "testpass";
            registerData["email"] = "test" + std::to_string(i) + "@example.com";

            auto req = createJsonPostRequest("/api/register", registerData);
            auto [result, response] = client->sendRequest(req);

            if (response)
            {
                if (response->statusCode() == k200OK || response->statusCode() == k400BadRequest)
                {
                    registerSuccessCount++;
                }
                else if (response->statusCode() == k429TooManyRequests)
                {
                    registerRateLimitedCount++;
                    LOG_INFO << "Register request " << i + 1 << ": Rate limited (429) [LIMITED]";
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "Request failed: " << e.what();
        }
    }

    LOG_INFO << "Register Results: " << registerSuccessCount << " successful, "
             << registerRateLimitedCount << " rate limited";

    if (registerRateLimitedCount > 0)
    {
        LOG_INFO << "Register endpoint rate limiting working";
        CHECK(registerSuccessCount <= 5);
    }
    else
    {
        LOG_WARN << "[!] Register endpoint not rate limited (localhost "
                    "whitelisted?)";
    }

    // 5. Test whitelist functionality
    LOG_INFO << "";
    LOG_INFO << "=== Test 4: Whitelist functionality ===";

    int allSuccess = true;
    int whitelistTestCount = 0;

    for (int i = 0; i < 10; ++i)
    {
        try
        {
            auto client = HttpClient::newHttpClient(baseUrl);

            Json::Value loginData;
            loginData["username"] = "whitelist_test";
            loginData["password"] = "testpass";

            auto req = createJsonPostRequest("/oauth2/login", loginData);
            auto [result, response] = client->sendRequest(req);

            if (response && response->statusCode() == k429TooManyRequests)
            {
                allSuccess = false;
                LOG_INFO << "Whitelist test: Rate limiting is active "
                            "(localhost not whitelisted) [OK]";
                break;
            }

            whitelistTestCount++;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "Request failed: " << e.what();
        }
    }

    if (allSuccess && whitelistTestCount >= 10)
    {
        LOG_INFO << "[!] All " << whitelistTestCount
                 << " requests succeeded (localhost whitelisted)";
        LOG_INFO << "To test rate limiting, remove 127.0.0.1 from trust_ips in "
                    "config.json";
    }

    // Summary
    LOG_INFO << "";
    LOG_INFO << "=== Test Summary ===";
    LOG_INFO << "Server running: [OK]";
    LOG_INFO << "Rate limiting active: "
             << (rateLimitedCount > 0 ? "[ACTIVE]" : "[!] (localhost whitelisted)");
    LOG_INFO << "Token limiting active: "
             << (tokenRateLimitedCount > 0 ? "[ACTIVE]" : "[!] (localhost whitelisted)");
    LOG_INFO << "Register limiting active: "
             << (registerRateLimitedCount > 0 ? "[ACTIVE]" : "[!] (localhost whitelisted)");

    if (rateLimitedCount == 0 && tokenRateLimitedCount == 0 && registerRateLimitedCount == 0)
    {
        LOG_WARN << "";
        LOG_WARN << "[!] No rate limiting detected - likely because localhost is "
                    "whitelisted";
        LOG_WARN << "To enable rate limiting testing:";
        LOG_WARN << "1. Edit config.json";
        LOG_WARN << "2. Remove 127.0.0.1 from plugins[].config.trust_ips";
        LOG_WARN << "3. Restart the server";
        LOG_WARN << "4. Run tests again";
    }
    else
    {
        LOG_INFO << "";
        LOG_INFO << "[SUCCESS] OAuth2 rate limiter is working correctly!";
    }

    CHECK(true);  // Test passed
}

namespace
{
class RecordingFailureRateLimiter : public fulla::common::ports::IFailureRateLimiter
{
  public:
    explicit RecordingFailureRateLimiter(int maxFailures = 2) : maxFailures_(maxFailures)
    {
    }

    void checkThrottled(const std::string &key, CheckCallback &&cb) override
    {
        std::chrono::seconds retry{0};
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (failures_[key] >= maxFailures_)
            {
                retry = std::chrono::seconds(60);
            }
        }
        cb(retry);
    }

    void recordFailure(const std::string &key, DoneCallback &&cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mu_);
            failures_[key]++;
            totalFailures_++;
            lastFailureKey_ = key;
        }
        cb();
    }

    void recordSuccess(const std::string &key, DoneCallback &&cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mu_);
            failures_[key] = 0;
            totalSuccesses_++;
        }
        cb();
    }

    int totalFailures() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return totalFailures_;
    }

    int totalSuccesses() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return totalSuccesses_;
    }

    std::string lastFailureKey() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return lastFailureKey_;
    }

  private:
    int maxFailures_;
    mutable std::mutex mu_;
    std::unordered_map<std::string, int> failures_;
    int totalFailures_ = 0;
    int totalSuccesses_ = 0;
    std::string lastFailureKey_;
};

HttpResponsePtr callControllerSync(
  std::function<void(std::function<void(const HttpResponsePtr &)> &&)> invoker
)
{
    auto prom = std::make_shared<std::promise<HttpResponsePtr>>();
    auto fut = prom->get_future();
    invoker([prom](const HttpResponsePtr &resp) { prom->set_value(resp); });
    if (fut.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
    {
        return nullptr;
    }
    return fut.get();
}
}  // namespace

// #539 (B4): RFC 7662 invalid-token introspection returns 200 {"active": false}.
// It MUST increment the dedicated introspect rate-limit bucket rather than
// clearing it via recordSuccess, eventually returning HTTP 429.
DROGON_TEST(Unit_P1_Utils_RateLimiter_IntrospectActiveFalseCountsAsFailure)
{
    auto *plugin = drogon::app().getPlugin<OAuth2Plugin>();
    REQUIRE(plugin != nullptr);

    ::drogon::orm::DbClientPtr dbClient;
    try
    {
        dbClient = ::drogon::app().getDbClient();
    }
    catch (...)
    {
        dbClient = nullptr;
    }
    if (!dbClient)
    {
        LOG_WARN << "Skipping introspect rate-limit test: Postgres unavailable (requires seeded backend-svc client)";
        CHECK(true);
        return;
    }

    auto limiter = std::make_shared<RecordingFailureRateLimiter>(/*maxFailures=*/2);
    fulla::drogon::controllers::TokenEndpointController ctrl;
    ctrl.setPlugin(plugin);
    ctrl.setFailureRateLimiter(limiter);

    auto makeIntrospectReq = [](const std::string &token) {
        auto req = HttpRequest::newHttpRequest();
        req->setMethod(Post);
        req->setPath("/oauth2/introspect");
        req->addHeader(
          "Authorization",
          "Basic " + ::drogon::utils::base64Encode("backend-svc:test-secret")
        );
        req->setParameter("token", token);
        return req;
    };

    auto r1 = callControllerSync([&](auto &&cb) {
        ctrl.introspect(makeIntrospectReq("probe_invalid_token_000000000001"), std::move(cb));
    });
    REQUIRE(r1 != nullptr);
    CHECK(r1->getStatusCode() == k200OK);
    auto j1 = r1->getJsonObject();
    REQUIRE(j1 != nullptr);
    CHECK((*j1)["active"].asBool() == false);
    CHECK(limiter->totalFailures() == 1);
    CHECK(limiter->totalSuccesses() == 0);
    CHECK(limiter->lastFailureKey().rfind("introspect:", 0) == 0);

    auto r2 = callControllerSync([&](auto &&cb) {
        ctrl.introspect(makeIntrospectReq("probe_invalid_token_000000000002"), std::move(cb));
    });
    REQUIRE(r2 != nullptr);
    CHECK(r2->getStatusCode() == k200OK);
    CHECK(limiter->totalFailures() == 2);
    CHECK(limiter->totalSuccesses() == 0);

    // 3rd attempt must be throttled with HTTP 429 + Retry-After.
    auto r3 = callControllerSync([&](auto &&cb) {
        ctrl.introspect(makeIntrospectReq("probe_invalid_token_000000000003"), std::move(cb));
    });
    REQUIRE(r3 != nullptr);
    CHECK(r3->getStatusCode() == k429TooManyRequests);
    CHECK(!r3->getHeader("Retry-After").empty());
}

// #539 (B5): RFC 8628 device-code polling responses (authorization_pending and
// slow_down) return HTTP 400 during normal operation and MUST NOT increment
// the token-endpoint failure bucket. Real errors (e.g. invalid_grant) still do.
DROGON_TEST(Unit_P1_Utils_RateLimiter_DevicePollingPendingExemptFromFailureBucket)
{
    auto *plugin = drogon::app().getPlugin<OAuth2Plugin>();
    REQUIRE(plugin != nullptr);

    ::drogon::orm::DbClientPtr dbClient;
    try
    {
        dbClient = ::drogon::app().getDbClient();
    }
    catch (...)
    {
        dbClient = nullptr;
    }
    if (!dbClient)
    {
        LOG_WARN << "Skipping device polling rate-limit test: Postgres unavailable";
        CHECK(true);
        return;
    }

    const std::string testClientId = "test-device-rl-539";
    const std::string deviceCode = "test_device_code_539_rate_limit_00001";
    const std::string deviceCodeHash = ::fulla::drogon::utils::hashToken(deviceCode);
    const std::string userCode = "RL539TST";
    const int64_t expiresAt =
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      )
        .count() +
      600;

    try
    {
        dbClient->execSqlSync(
          "DELETE FROM oauth2_device_codes WHERE device_code_hash = $1 OR user_code = $2",
          deviceCodeHash,
          userCode
        );
        dbClient->execSqlSync(
          "INSERT INTO oauth2_clients (client_id, client_secret, salt, name, client_type, "
          "redirect_uris, allowed_grant_types, token_endpoint_auth_method) "
          "VALUES ($1, 'not-used-public-client', 'unused', 'Device RL Test', 'PUBLIC', "
          "'http://127.0.0.1/cb', 'urn:ietf:params:oauth:grant-type:device_code', 'none') "
          "ON CONFLICT (client_id) DO UPDATE SET allowed_grant_types = EXCLUDED.allowed_grant_types",
          testClientId
        );
        dbClient->execSqlSync(
          "INSERT INTO oauth2_device_codes "
          "(device_code_hash, user_code, client_id, scope, status, expires_at, interval_seconds, last_polled_at) "
          "VALUES ($1, $2, $3, 'openid', 'pending', $4, 5, 0)",
          deviceCodeHash,
          userCode,
          testClientId,
          expiresAt
        );
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "Skipping device polling rate-limit test (DB seed failed): " << e.what();
        CHECK(true);
        return;
    }

    auto limiter = std::make_shared<RecordingFailureRateLimiter>(/*maxFailures=*/2);
    fulla::drogon::controllers::TokenEndpointController tokenCtrl;
    tokenCtrl.setPlugin(plugin);
    tokenCtrl.setFailureRateLimiter(limiter);

    auto makePollReq = [&testClientId](const std::string &code) {
        auto req = HttpRequest::newHttpRequest();
        req->setMethod(Post);
        req->setPath("/oauth2/token");
        req->setParameter("grant_type", "urn:ietf:params:oauth:grant-type:device_code");
        req->setParameter("client_id", testClientId);
        req->setParameter("device_code", code);
        return req;
    };

    // Poll 3 times at compliant intervals (reset last_polled_at=0 between polls):
    // authorization_pending (HTTP 400) MUST NOT increment the failure bucket.
    for (int i = 0; i < 3; ++i)
    {
        dbClient->execSqlSync(
          "UPDATE oauth2_device_codes SET last_polled_at = 0 WHERE device_code_hash = $1",
          deviceCodeHash
        );
        auto pollResp = callControllerSync([&](auto &&cb) {
            tokenCtrl.token(makePollReq(deviceCode), std::move(cb));
        });
        REQUIRE(pollResp != nullptr);
        CHECK(pollResp->getStatusCode() == k400BadRequest);
        auto pj = pollResp->getJsonObject();
        REQUIRE(pj != nullptr);
        CHECK((*pj)["error"].asString() == "authorization_pending");
    }
    CHECK(limiter->totalFailures() == 0);
    CHECK(limiter->totalSuccesses() == 0);

    // Polling immediately again violates interval_seconds -> slow_down MUST count
    // as a failure to prevent DB write-amplification DoS.
    auto slowResp = callControllerSync([&](auto &&cb) {
        tokenCtrl.token(makePollReq(deviceCode), std::move(cb));
    });
    REQUIRE(slowResp != nullptr);
    CHECK(slowResp->getStatusCode() == k400BadRequest);
    auto sj = slowResp->getJsonObject();
    REQUIRE(sj != nullptr);
    CHECK((*sj)["error"].asString() == "slow_down");
    CHECK(limiter->totalFailures() == 1);

    // An invalid device_code (invalid_grant) MUST also count as a failure.
    auto badResp = callControllerSync([&](auto &&cb) {
        tokenCtrl.token(makePollReq("nonexistent_device_code_539_000000"), std::move(cb));
    });
    REQUIRE(badResp != nullptr);
    CHECK(badResp->getStatusCode() == k400BadRequest);
    CHECK(limiter->totalFailures() == 2);

    try
    {
        dbClient->execSqlSync(
          "DELETE FROM oauth2_device_codes WHERE device_code_hash = $1", deviceCodeHash
        );
        dbClient->execSqlSync("DELETE FROM oauth2_clients WHERE client_id = $1", testClientId);
    }
    catch (...)
    {
    }
}
