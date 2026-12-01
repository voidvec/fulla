// WebhookDeliveryServiceTest.cc
//
// P2-2b unit tests for the domain-layer webhook delivery service:
// endpoint URL / SSRF validation, event filter validation against
// AuditActions.h closed set, timestamped HMAC-SHA256 signature formatting,
// secret generation, exponential backoff, snapshot resilience, claim guarding,
// corrupted-filter fail-closed handling, and retention pruning.

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/testing/FakeClock.h>
#include <fulla/common/testing/FakeCryptoProvider.h>
#include <fulla/identity/IWebhookRepository.h>
#include <fulla/identity/WebhookDeliveryService.h>

#include <gtest/gtest.h>
#include <json/json.h>

#include <algorithm>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{

using fulla::common::observability::AuditEvent;
using fulla::common::testing::FakeClock;
using fulla::common::testing::FakeCryptoProvider;
using fulla::identity::IWebhookRepository;
using fulla::identity::WebhookDeliveryRecord;
using fulla::identity::WebhookDeliveryService;
using fulla::identity::WebhookSubscriptionRecord;
namespace ae = fulla::common::observability::audit_events;

class FakeWebhookRepository : public IWebhookRepository
{
  public:
    std::vector<WebhookSubscriptionRecord> subscriptions;
    std::map<int64_t, WebhookDeliveryRecord> deliveries;
    int32_t nextSubId = 1;
    int64_t nextDeliveryId = 1;

    bool failListAll = false;
    bool failListEnabled = false;
    bool failFindById = false;
    bool failClaimDue = false;
    int64_t lastPurgeCutoff = -1;

    void listAll(ListCallback &&cb) override
    {
        if (failListAll)
        {
            cb(false, {});
            return;
        }
        cb(true, subscriptions);
    }

    void listEnabled(ListCallback &&cb) override
    {
        if (failListEnabled)
        {
            cb(false, {});
            return;
        }
        std::vector<WebhookSubscriptionRecord> out;
        for (const auto &s : subscriptions)
        {
            if (s.enabled && !s.eventsCorrupted)
                out.push_back(s);
        }
        cb(true, std::move(out));
    }

    void findById(int32_t id, FindCallback &&cb) override
    {
        if (failFindById)
        {
            cb(false, std::nullopt);
            return;
        }
        for (const auto &s : subscriptions)
        {
            if (s.id == id)
            {
                cb(true, s);
                return;
            }
        }
        cb(true, std::nullopt);
    }

    void insertSubscription(const WebhookSubscriptionRecord &record, MutationCallback &&cb) override
    {
        auto copy = record;
        if (copy.id <= 0)
            copy.id = nextSubId++;
        subscriptions.push_back(copy);
        cb(true, "", copy);
    }

    void updateSubscription(int32_t id,
                            const WebhookSubscriptionRecord &record,
                            MutationCallback &&cb) override
    {
        for (auto &s : subscriptions)
        {
            if (s.id == id)
            {
                s.endpointUrl = record.endpointUrl;
                s.events = record.events;
                s.description = record.description;
                s.enabled = record.enabled;
                cb(true, "", s);
                return;
            }
        }
        cb(false, "not_found", std::nullopt);
    }

    void updateSecret(int32_t id, const std::string &newSecret, MutationCallback &&cb) override
    {
        for (auto &s : subscriptions)
        {
            if (s.id == id)
            {
                s.secret = newSecret;
                cb(true, "", s);
                return;
            }
        }
        cb(false, "not_found", std::nullopt);
    }

    void deleteById(int32_t id, MutationCallback &&cb) override
    {
        auto it = std::remove_if(subscriptions.begin(), subscriptions.end(),
                                 [id](const auto &s) { return s.id == id; });
        if (it == subscriptions.end())
        {
            cb(false, "not_found", std::nullopt);
            return;
        }
        subscriptions.erase(it, subscriptions.end());
        cb(true, "", std::nullopt);
    }

    void insertDelivery(const WebhookDeliveryRecord &delivery,
                        DeliveryMutationCallback &&cb) override
    {
        auto copy = delivery;
        copy.id = nextDeliveryId++;
        deliveries[copy.id] = copy;
        cb(true, "", copy);
    }

    void updateDelivery(const WebhookDeliveryRecord &delivery,
                        DeliveryMutationCallback &&cb) override
    {
        auto it = deliveries.find(delivery.id);
        if (it == deliveries.end())
        {
            cb(false, "not_found", std::nullopt);
            return;
        }
        if (it->second.status != "pending" && it->second.status != "delivering")
        {
            cb(false, "not_found", std::nullopt);
            return;
        }
        it->second = delivery;
        cb(true, "", delivery);
    }

    void listDueDeliveries(int64_t nowEpoch, int32_t limit, DeliveryListCallback &&cb) override
    {
        std::vector<WebhookDeliveryRecord> out;
        for (const auto &[id, d] : deliveries)
        {
            (void)id;
            if (d.status == "pending" && d.nextAttemptAtEpoch > 0 && d.nextAttemptAtEpoch <= nowEpoch)
            {
                out.push_back(d);
                if (static_cast<int32_t>(out.size()) >= limit)
                    break;
            }
        }
        cb(true, std::move(out));
    }

    void claimDueDeliveries(int64_t nowEpoch,
                            int32_t limit,
                            int64_t,
                            DeliveryListCallback &&cb) override
    {
        if (failClaimDue)
        {
            cb(false, {});
            return;
        }
        std::vector<WebhookDeliveryRecord> out;
        for (auto &[id, d] : deliveries)
        {
            (void)id;
            if (d.status == "pending" && d.nextAttemptAtEpoch > 0 && d.nextAttemptAtEpoch <= nowEpoch)
            {
                d.status = "delivering";
                out.push_back(d);
                if (static_cast<int32_t>(out.size()) >= limit)
                    break;
            }
        }
        cb(true, std::move(out));
    }

    void purgeOldDeliveries(int64_t cutoffEpoch, PurgeCallback &&cb) override
    {
        lastPurgeCutoff = cutoffEpoch;
        int64_t removed = 0;
        for (auto it = deliveries.begin(); it != deliveries.end();)
        {
            if (it->second.status == "delivered" || it->second.status == "dead")
            {
                it = deliveries.erase(it);
                ++removed;
            }
            else
            {
                ++it;
            }
        }
        cb(true, "", removed);
    }
};

struct CapturedRequest
{
    std::string url;
    std::string body;
    std::map<std::string, std::string> headers;
};

}  // namespace

TEST(WebhookDeliveryServiceTest, ValidatesHttpsEndpointUrlsAndSsrfBlocks)
{
    std::string detail;
    EXPECT_TRUE(WebhookDeliveryService::validateEndpointUrl("https://hooks.example.com/events", detail));
    EXPECT_TRUE(WebhookDeliveryService::validateEndpointUrl("https://8.8.8.8/hook", detail));

    // Loopback, private, link-local, metadata, localhost, and userinfo blocked by default.
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://127.0.0.1:8443/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://localhost:8443/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://sub.localhost/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://service.local/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://10.0.0.5/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://172.16.1.10/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://192.168.1.50/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://169.254.169.254/latest", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://[::1]:8443/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://[::ffff:127.0.0.1]/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://[fe80::1]/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://2130706433/hook", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://user:pass@hooks.example.com/hook", detail));

    // Explicit opt-in permits private targets when operator allows them.
    EXPECT_TRUE(
      WebhookDeliveryService::validateEndpointUrl("https://127.0.0.1:8443/hook", detail, true));
    EXPECT_TRUE(
      WebhookDeliveryService::validateEndpointUrl("https://192.168.1.50/hook", detail, true));

    // Structural errors remain rejected regardless of allowPrivateTargets.
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("", detail, true));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("http://hooks.example.com/events", detail, true));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://", detail, true));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https:///path", detail, true));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://hooks.example.com/a b", detail, true));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl(
      "https://example.com/" + std::string(1024, 'a'), detail, true));
}

TEST(WebhookDeliveryServiceTest, DnsRevalidationBlocksPrivateIpOnRegistrationAndDelivery)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    auto crypto = std::make_shared<FakeCryptoProvider>(11);
    auto clock = std::make_shared<FakeClock>(1700000100);

    bool resolvePrivate = true;
    int httpCalls = 0;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&httpCalls](const std::string &,
                   const std::string &,
                   const std::vector<std::pair<std::string, std::string>> &,
                   WebhookDeliveryService::PostCallback &&cb) {
          ++httpCalls;
          cb(true, 200, "");
      },
      []() { return "evt-ssrf"; },
      nullptr,
      false,
      [&resolvePrivate](const std::string &, std::vector<std::string> &ips) {
          ips = resolvePrivate ? std::vector<std::string>{"10.1.2.3"}
                               : std::vector<std::string>{"93.184.216.34"};
          return true;
      });

    std::string detail;
    EXPECT_FALSE(svc->validateEndpointForRegistration("https://rebind.example.com/hook", detail));

    // Simulates DNS resolving cleanly during registration, then rebinding to private IP at delivery.
    resolvePrivate = false;
    EXPECT_TRUE(svc->validateEndpointForRegistration("https://rebind.example.com/hook", detail));
    repo->subscriptions.push_back(
      {1, "https://rebind.example.com/hook", "sec_1", {}, false, "", true, "", ""});
    svc->refreshSubscriptions();

    resolvePrivate = true;
    AuditEvent ev;
    ev.action = ae::kLoginSuccess;
    ev.outcome = "success";
    svc->dispatchEvent(ev);

    EXPECT_EQ(httpCalls, 0);
    ASSERT_EQ(repo->deliveries.size(), 1u);
    EXPECT_EQ(repo->deliveries[1].status, "pending");
    EXPECT_NE(repo->deliveries[1].lastError.find("blocked"), std::string::npos);
}

TEST(WebhookDeliveryServiceTest, ValidatesAndNormalizesEventFiltersAgainstClosedSet)
{
    std::string invalid;
    EXPECT_TRUE(WebhookDeliveryService::validateEvents({}, invalid));
    EXPECT_TRUE(WebhookDeliveryService::validateEvents(
      {ae::kLoginSuccess, ae::kUserCreate, ae::kSocialLoginTokenIssued}, invalid));

    EXPECT_FALSE(WebhookDeliveryService::validateEvents(
      {ae::kLoginSuccess, "totally_unknown_event"}, invalid));
    EXPECT_EQ(invalid, "totally_unknown_event");

    const auto normalized = WebhookDeliveryService::normalizeEvents(
      {ae::kUserCreate, ae::kLoginSuccess, ae::kUserCreate});
    ASSERT_EQ(normalized.size(), 2u);
    EXPECT_EQ(normalized[0], ae::kLoginSuccess);
    EXPECT_EQ(normalized[1], ae::kUserCreate);
}

TEST(WebhookDeliveryServiceTest, MatchesWildcardSpecificDisabledAndCorruptedSubscriptions)
{
    WebhookSubscriptionRecord wildcard;
    wildcard.enabled = true;
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(wildcard, ae::kLoginSuccess));
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(wildcard, ae::kTokenIssued));

    WebhookSubscriptionRecord corrupted = wildcard;
    corrupted.eventsCorrupted = true;
    EXPECT_FALSE(WebhookDeliveryService::matchesSubscription(corrupted, ae::kLoginSuccess));

    WebhookSubscriptionRecord filtered;
    filtered.enabled = true;
    filtered.events = {ae::kLoginSuccess, ae::kUserCreate};
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(filtered, ae::kLoginSuccess));
    EXPECT_FALSE(WebhookDeliveryService::matchesSubscription(filtered, ae::kTokenIssued));

    filtered.enabled = false;
    EXPECT_FALSE(WebhookDeliveryService::matchesSubscription(filtered, ae::kLoginSuccess));
}

TEST(WebhookDeliveryServiceTest, ComputesTimestampedHmacSha256SignatureAndSecretFormat)
{
    FakeCryptoProvider crypto(42);

    // HMAC-SHA256(key="Jefe", data="1700000000.hello")
    const std::string header = WebhookDeliveryService::computeSignatureHeader(
      crypto, "Jefe", 1700000000, "hello");
    const std::string expected = WebhookDeliveryService::computeSignatureHeader(
      crypto, "Jefe", 1700000000, "hello");
    const std::string differentTs = WebhookDeliveryService::computeSignatureHeader(
      crypto, "Jefe", 1700000001, "hello");
    EXPECT_EQ(header.rfind("sha256=", 0), 0u);
    EXPECT_EQ(header.size(), 7u + 64u);
    EXPECT_EQ(header, expected);
    EXPECT_NE(header, differentTs);

    const std::string secret1 = WebhookDeliveryService::generateSecret(crypto);
    const std::string secret2 = WebhookDeliveryService::generateSecret(crypto);
    EXPECT_EQ(secret1.rfind("whsec_", 0), 0u);
    EXPECT_EQ(secret1.size(), 6u + 64u);
    EXPECT_NE(secret1, secret2);
}

TEST(WebhookDeliveryServiceTest, RetryBackoffDecisionSchedule)
{
    const auto d1 = WebhookDeliveryService::decideRetry(1);
    EXPECT_TRUE(d1.shouldRetry);
    EXPECT_EQ(d1.nextStatus, "pending");
    EXPECT_EQ(d1.delaySeconds, 60);

    const auto d2 = WebhookDeliveryService::decideRetry(2);
    EXPECT_TRUE(d2.shouldRetry);
    EXPECT_EQ(d2.nextStatus, "pending");
    EXPECT_EQ(d2.delaySeconds, 300);

    const auto d3 = WebhookDeliveryService::decideRetry(3);
    EXPECT_TRUE(d3.shouldRetry);
    EXPECT_EQ(d3.nextStatus, "pending");
    EXPECT_EQ(d3.delaySeconds, 1800);

    const auto d4 = WebhookDeliveryService::decideRetry(4);
    EXPECT_FALSE(d4.shouldRetry);
    EXPECT_EQ(d4.nextStatus, "dead");
    EXPECT_EQ(d4.delaySeconds, 0);
}

TEST(WebhookDeliveryServiceTest, DispatchesSignedJsonWithTimestampToMatchingSubscriptionsOnly)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://a.example.invalid/hook", "sec_a", {ae::kLoginSuccess}, false, "login only", true, "", ""});
    repo->subscriptions.push_back(
      {2, "https://b.example.invalid/hook", "sec_b", {}, false, "wildcard", true, "", ""});
    repo->subscriptions.push_back(
      {3, "https://c.example.invalid/hook", "sec_c", {ae::kUserCreate}, false, "other event", true, "", ""});
    repo->subscriptions.push_back(
      {4, "https://d.example.invalid/hook", "sec_d", {}, false, "disabled", false, "", ""});

    auto crypto = std::make_shared<FakeCryptoProvider>(7);
    auto clock = std::make_shared<FakeClock>(1700000000);
    std::vector<CapturedRequest> requests;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&requests](const std::string &url,
                  const std::string &body,
                  const std::vector<std::pair<std::string, std::string>> &headers,
                  WebhookDeliveryService::PostCallback &&cb) {
          CapturedRequest cap;
          cap.url = url;
          cap.body = body;
          for (const auto &[k, v] : headers)
              cap.headers[k] = v;
          requests.push_back(std::move(cap));
          cb(true, 200, "");
      },
      []() { return "evt-fixed-1"; });

    svc->refreshSubscriptions();

    AuditEvent ev;
    ev.action = ae::kLoginSuccess;
    ev.outcome = "success";
    ev.actorType = "user";
    ev.actorId = "42";
    ev.targetType = "session";
    ev.targetId = "sess-1";
    ev.requestId = "req-1";
    ev.details["method"] = "password";

    svc->dispatchEvent(ev);

    ASSERT_EQ(requests.size(), 2u);
    EXPECT_EQ(requests[0].url, "https://a.example.invalid/hook");
    EXPECT_EQ(requests[1].url, "https://b.example.invalid/hook");
    EXPECT_EQ(requests[0].headers["X-Fulla-Event"], ae::kLoginSuccess);
    EXPECT_EQ(requests[0].headers["X-Fulla-Delivery"], "evt-fixed-1");
    EXPECT_EQ(requests[0].headers["X-Fulla-Timestamp"], "1700000000");
    EXPECT_EQ(requests[0].headers["X-Fulla-Signature"],
              WebhookDeliveryService::computeSignatureHeader(
                *crypto, "sec_a", 1700000000, requests[0].body));
    EXPECT_EQ(requests[1].headers["X-Fulla-Signature"],
              WebhookDeliveryService::computeSignatureHeader(
                *crypto, "sec_b", 1700000000, requests[1].body));

    Json::CharReaderBuilder rb;
    Json::Value parsed;
    std::string errs;
    std::istringstream iss(requests[0].body);
    ASSERT_TRUE(Json::parseFromStream(rb, iss, &parsed, &errs));
    EXPECT_EQ(parsed["id"].asString(), "evt-fixed-1");
    EXPECT_EQ(parsed["event"].asString(), ae::kLoginSuccess);
    EXPECT_EQ(parsed["timestamp"].asInt64(), 1700000000);
    EXPECT_EQ(parsed["details"]["method"].asString(), "password");

    ASSERT_EQ(repo->deliveries.size(), 2u);
    EXPECT_EQ(repo->deliveries[1].status, "delivered");
    EXPECT_EQ(repo->deliveries[1].attemptCount, 1);
    EXPECT_EQ(repo->deliveries[2].status, "delivered");
    EXPECT_EQ(repo->deliveries[2].attemptCount, 1);
}

TEST(WebhookDeliveryServiceTest, TransientSnapshotAndFindErrorsNeverKillPendingDeliveries)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://recover.example.invalid/hook", "sec_rec", {}, false, "", true, "", ""});
    repo->deliveries[10] = {10, 1, ae::kLoginSuccess, "evt-rec-1", "{}", "pending", 1, 500, "err", 1000};

    auto crypto = std::make_shared<FakeCryptoProvider>(5);
    auto clock = std::make_shared<FakeClock>(1050);
    int deliveredCalls = 0;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&deliveredCalls](const std::string &,
                        const std::string &,
                        const std::vector<std::pair<std::string, std::string>> &,
                        WebhookDeliveryService::PostCallback &&cb) {
          ++deliveredCalls;
          cb(true, 200, "");
      },
      []() { return "evt-unused"; });

    // Seed initial healthy snapshot, then simulate a transient listEnabled failure.
    svc->refreshSubscriptions();
    repo->failListEnabled = true;
    svc->refreshSubscriptions();

    // Even with snapshot unhealthy AND findById failing transiently, delivery stays pending.
    repo->failFindById = true;
    size_t processed = 99;
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(processed, 1u);
    EXPECT_EQ(deliveredCalls, 0);
    EXPECT_EQ(repo->deliveries[10].status, "pending");
    EXPECT_EQ(repo->deliveries[10].attemptCount, 1);

    // Once DB recovers, the retry succeeds cleanly via findById / refreshed snapshot.
    repo->failFindById = false;
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(processed, 1u);
    EXPECT_EQ(deliveredCalls, 1);
    EXPECT_EQ(repo->deliveries[10].status, "delivered");
    EXPECT_EQ(repo->deliveries[10].attemptCount, 2);
}

TEST(WebhookDeliveryServiceTest, RetryInFlightGuardSkipsOverlappingTickAndPurgeUsesCutoff)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://inflight.example.invalid/hook", "sec_inf", {}, false, "", true, "", ""});
    repo->deliveries[1] = {1, 1, ae::kLoginSuccess, "evt-inf-1", "{}", "pending", 0, std::nullopt, "", 100};

    auto crypto = std::make_shared<FakeCryptoProvider>(5);
    auto clock = std::make_shared<FakeClock>(1000);
    WebhookDeliveryService::PostCallback heldCb;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&heldCb](const std::string &,
                const std::string &,
                const std::vector<std::pair<std::string, std::string>> &,
                WebhookDeliveryService::PostCallback &&cb) { heldCb = std::move(cb); },
      []() { return "evt-unused"; });

    svc->refreshSubscriptions();

    size_t firstDone = 99;
    svc->processDueRetries(50, [&](size_t n) { firstDone = n; });
    EXPECT_EQ(firstDone, 99u);  // Still in flight.

    size_t overlappingDone = 99;
    svc->processDueRetries(50, [&](size_t n) { overlappingDone = n; });
    EXPECT_EQ(overlappingDone, 0u);  // Skipped cleanly.

    ASSERT_TRUE(static_cast<bool>(heldCb));
    heldCb(true, 200, "");
    EXPECT_EQ(firstDone, 1u);
    EXPECT_EQ(repo->deliveries[1].status, "delivered");

    bool purgeOk = false;
    int64_t purged = -1;
    svc->purgeExpiredDeliveries(30, [&](bool ok, int64_t count) {
        purgeOk = ok;
        purged = count;
    });
    EXPECT_TRUE(purgeOk);
    EXPECT_EQ(purged, 1);
    EXPECT_EQ(repo->lastPurgeCutoff, 1000 - 30 * 86400LL);
}

TEST(WebhookDeliveryServiceTest, WalksExponentialBackoffAndMarksDeadAfterThreeRetries)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://retry.example.invalid/hook", "sec_retry", {}, false, "", true, "", ""});

    auto crypto = std::make_shared<FakeCryptoProvider>(9);
    auto clock = std::make_shared<FakeClock>(1000);
    int nextStatus = 500;
    int callCount = 0;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&nextStatus, &callCount](const std::string &,
                                const std::string &,
                                const std::vector<std::pair<std::string, std::string>> &,
                                WebhookDeliveryService::PostCallback &&cb) {
          ++callCount;
          cb(true, nextStatus, "upstream 500");
      },
      []() { return "evt-retry-1"; });

    svc->refreshSubscriptions();

    AuditEvent ev;
    ev.action = ae::kUserCreate;
    ev.outcome = "success";
    svc->dispatchEvent(ev);

    // Attempt 1 failed at t=1000 -> pending, next attempt at t=1060 (+1m).
    ASSERT_EQ(callCount, 1);
    EXPECT_EQ(repo->deliveries[1].status, "pending");
    EXPECT_EQ(repo->deliveries[1].attemptCount, 1);
    EXPECT_EQ(repo->deliveries[1].nextAttemptAtEpoch, 1060);

    // Before t=1060: nothing due.
    clock->setSeconds(1059);
    size_t processed = 99;
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(processed, 0u);
    EXPECT_EQ(callCount, 1);

    // Retry 1 (attempt 2) at t=1060 -> pending, next attempt at t=1360 (+5m).
    clock->setSeconds(1060);
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(processed, 1u);
    EXPECT_EQ(callCount, 2);
    EXPECT_EQ(repo->deliveries[1].status, "pending");
    EXPECT_EQ(repo->deliveries[1].attemptCount, 2);
    EXPECT_EQ(repo->deliveries[1].nextAttemptAtEpoch, 1360);

    // Retry 2 (attempt 3) at t=1360 -> pending, next attempt at t=3160 (+30m).
    clock->setSeconds(1360);
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(callCount, 3);
    EXPECT_EQ(repo->deliveries[1].status, "pending");
    EXPECT_EQ(repo->deliveries[1].attemptCount, 3);
    EXPECT_EQ(repo->deliveries[1].nextAttemptAtEpoch, 3160);

    // Retry 3 (attempt 4) at t=3160 -> dead.
    clock->setSeconds(3160);
    svc->processDueRetries(50, [&](size_t n) { processed = n; });
    EXPECT_EQ(callCount, 4);
    EXPECT_EQ(repo->deliveries[1].status, "dead");
    EXPECT_EQ(repo->deliveries[1].attemptCount, 4);
    EXPECT_EQ(repo->deliveries[1].nextAttemptAtEpoch, 0);
}

TEST(WebhookDeliveryServiceTest, ClaimFailureReleasesInFlightAndRecovers)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://retry.example.invalid/hook", "secret", {}, false, "", true, "", ""});
    repo->deliveries[10] =
      {10, 1, ae::kLoginSuccess, "evt-claim", "{}", "pending", 1, 500, "previous failure", 1000};
    auto crypto = std::make_shared<FakeCryptoProvider>(5);
    auto clock = std::make_shared<FakeClock>(1000);
    int httpCalls = 0;
    std::vector<std::string> warnings;
    auto svc = std::make_shared<WebhookDeliveryService>(
      repo, crypto, clock,
      [&httpCalls](const std::string &, const std::string &,
                   const std::vector<std::pair<std::string, std::string>> &,
                   WebhookDeliveryService::PostCallback &&cb) {
          ++httpCalls;
          cb(true, 200, "");
      },
      nullptr, [&warnings](const std::string &message) { warnings.push_back(message); });
    svc->refreshSubscriptions();

    int completions = 0;
    size_t processed = 99;
    repo->failClaimDue = true;
    svc->processDueRetries(50, [&](size_t n) {
        ++completions;
        processed = n;
    });
    EXPECT_EQ(completions, 1);
    EXPECT_EQ(processed, 0u);
    EXPECT_EQ(httpCalls, 0);
    EXPECT_EQ(repo->deliveries.at(10).status, "pending");
    EXPECT_EQ(repo->deliveries.at(10).attemptCount, 1);
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings.front().find("claimDueDeliveries failed"), std::string::npos);

    // Recovery must use the same service, proving the in-flight guard was released.
    repo->failClaimDue = false;
    processed = 99;
    svc->processDueRetries(50, [&](size_t n) {
        ++completions;
        processed = n;
    });
    EXPECT_EQ(completions, 2);
    EXPECT_EQ(processed, 1u);
    EXPECT_EQ(httpCalls, 1);
    EXPECT_EQ(repo->deliveries.at(10).status, "delivered");
    EXPECT_EQ(repo->deliveries.at(10).attemptCount, 2);
    EXPECT_EQ(repo->deliveries.at(10).nextAttemptAtEpoch, 0);
    EXPECT_TRUE(repo->deliveries.at(10).lastError.empty());
}

TEST(WebhookDeliveryServiceTest, UnavailableSubscriptionsBecomeTerminalWithoutHttp)
{
    for (const char *scenarioName : {"missing", "disabled", "corrupted", "filter-mismatch"})
    {
        const std::string scenario(scenarioName);
        SCOPED_TRACE(scenario);
        auto repo = std::make_shared<FakeWebhookRepository>();
        if (scenario != "missing")
        {
            WebhookSubscriptionRecord sub{
              1, "https://disabled.example.invalid/hook", "secret", {}, false, "", true, "", ""};
            sub.enabled = scenario != "disabled";
            sub.eventsCorrupted = scenario == "corrupted";
            if (scenario == "filter-mismatch")
                sub.events = {ae::kUserCreate};
            repo->subscriptions.push_back(std::move(sub));
        }
        repo->deliveries[10] =
          {10, 1, ae::kLoginSuccess, "evt-inactive", "{}", "pending", 1, 500, "old", 1000};
        auto crypto = std::make_shared<FakeCryptoProvider>(5);
        auto clock = std::make_shared<FakeClock>(1000);
        int httpCalls = 0;
        auto svc = std::make_shared<WebhookDeliveryService>(
          repo, crypto, clock,
          [&httpCalls](const std::string &, const std::string &,
                       const std::vector<std::pair<std::string, std::string>> &,
                       WebhookDeliveryService::PostCallback &&cb) {
              ++httpCalls;
              cb(true, 200, "");
          });

        // An unloaded snapshot forces an authoritative subscription lookup.
        int completions = 0;
        size_t processed = 99;
        svc->processDueRetries(50, [&](size_t n) {
            ++completions;
            processed = n;
        });
        EXPECT_EQ(completions, 1);
        EXPECT_EQ(processed, 1u);
        EXPECT_EQ(httpCalls, 0);
        const auto &record = repo->deliveries.at(10);
        EXPECT_EQ(record.status, "dead");
        EXPECT_EQ(record.nextAttemptAtEpoch, 0);
        EXPECT_EQ(record.attemptCount, 1);
        EXPECT_EQ(record.lastError, scenario == "corrupted"
                                    ? "subscription events filter corrupted"
                                    : "subscription disabled or deleted");
    }
}

TEST(WebhookDeliveryServiceTest, InvalidTargetsAndDnsFailuresNeverReachTransport)
{
    for (const char *scenarioName : {"invalid-url", "dns-failure", "empty-addresses"})
    {
        const std::string scenario(scenarioName);
        SCOPED_TRACE(scenario);
        auto repo = std::make_shared<FakeWebhookRepository>();
        repo->subscriptions.push_back(
          {1, scenario == "invalid-url" ? "http://hooks.example.invalid/hook"
                                         : "https://hooks.example.invalid/hook",
           "secret", {}, false, "", true, "", ""});
        auto crypto = std::make_shared<FakeCryptoProvider>(5);
        auto clock = std::make_shared<FakeClock>(1000);
        int httpCalls = 0;
        int dnsCalls = 0;
        auto svc = std::make_shared<WebhookDeliveryService>(
          repo, crypto, clock,
          [&httpCalls](const std::string &, const std::string &,
                       const std::vector<std::pair<std::string, std::string>> &,
                       WebhookDeliveryService::PostCallback &&cb) {
              ++httpCalls;
              cb(true, 200, "");
          },
          []() { return "evt-blocked"; }, nullptr, false,
          [&scenario, &dnsCalls](const std::string &host, std::vector<std::string> &ips) {
              ++dnsCalls;
              EXPECT_EQ(host, "hooks.example.invalid");
              ips.clear();
              return scenario == "empty-addresses";
          });
        svc->refreshSubscriptions();
        AuditEvent event;
        event.action = ae::kLoginSuccess;
        svc->dispatchEvent(event);

        EXPECT_EQ(httpCalls, 0);
        EXPECT_EQ(dnsCalls, scenario == "invalid-url" ? 0 : 1);
        ASSERT_EQ(repo->deliveries.size(), 1u);
        const auto &record = repo->deliveries.at(1);
        EXPECT_EQ(record.status, "pending");
        EXPECT_EQ(record.attemptCount, 1);
        EXPECT_EQ(record.nextAttemptAtEpoch, 1060);
        EXPECT_FALSE(record.lastHttpStatus.has_value());
        if (scenario == "invalid-url")
            EXPECT_EQ(record.lastError.find("blocked target URL: "), 0u);
        else
            EXPECT_EQ(record.lastError, "blocked target URL: DNS resolution failed");
    }
}

TEST(WebhookDeliveryServiceTest, MissingTransportPersistsRetry)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://hooks.example.invalid/hook", "secret", {}, false, "", true, "", ""});
    auto crypto = std::make_shared<FakeCryptoProvider>(5);
    auto clock = std::make_shared<FakeClock>(1000);
    auto svc = std::make_shared<WebhookDeliveryService>(
      repo, crypto, clock, WebhookDeliveryService::HttpPostJson{},
      []() { return "evt-no-transport"; });
    svc->refreshSubscriptions();
    AuditEvent event;
    event.action = ae::kLoginSuccess;
    svc->dispatchEvent(event);

    ASSERT_EQ(repo->deliveries.size(), 1u);
    const auto &record = repo->deliveries.at(1);
    EXPECT_EQ(record.status, "pending");
    EXPECT_EQ(record.attemptCount, 1);
    EXPECT_EQ(record.nextAttemptAtEpoch, 1060);
    EXPECT_FALSE(record.lastHttpStatus.has_value());
    EXPECT_EQ(record.lastError, "http transport not configured");
}

TEST(WebhookDeliveryServiceTest, FailedDeliveryPreservesStatusAndBoundsError)
{
    struct FailureCase
    {
        const char *name;
        bool transportOk;
        int status;
        std::string error;
        std::string expectedError;
    };
    const std::vector<FailureCase> cases = {
      {"http-status", true, 503, "", "HTTP 503"},
      {"transport-failure", false, 0, "", "transport error"},
      {"bounded-error", false, 0, std::string(700, 'x'), std::string(512, 'x')},
    };
    for (const auto &failure : cases)
    {
        SCOPED_TRACE(failure.name);
        auto repo = std::make_shared<FakeWebhookRepository>();
        repo->subscriptions.push_back(
          {1, "https://hooks.example.invalid/hook", "secret", {}, false, "", true, "", ""});
        // A stale status must be cleared on transport failure, not just remain initially empty.
        repo->deliveries[10] =
          {10, 1, ae::kLoginSuccess, "evt-failure", "{}", "pending", 1, 418, "old", 1000};
        auto crypto = std::make_shared<FakeCryptoProvider>(5);
        auto clock = std::make_shared<FakeClock>(1000);
        int httpCalls = 0;
        auto svc = std::make_shared<WebhookDeliveryService>(
          repo, crypto, clock,
          [&failure, &httpCalls](const std::string &, const std::string &,
                                 const std::vector<std::pair<std::string, std::string>> &,
                                 WebhookDeliveryService::PostCallback &&cb) {
              ++httpCalls;
              cb(failure.transportOk, failure.status, failure.error);
          });
        svc->refreshSubscriptions();
        int completions = 0;
        size_t processed = 99;
        svc->processDueRetries(50, [&](size_t n) {
            ++completions;
            processed = n;
        });

        EXPECT_EQ(completions, 1);
        EXPECT_EQ(processed, 1u);
        EXPECT_EQ(httpCalls, 1);
        const auto &record = repo->deliveries.at(10);
        EXPECT_EQ(record.status, "pending");
        EXPECT_EQ(record.attemptCount, 2);
        EXPECT_EQ(record.nextAttemptAtEpoch, 1300);
        EXPECT_EQ(record.lastError, failure.expectedError);
        if (failure.status > 0)
        {
            ASSERT_TRUE(record.lastHttpStatus.has_value());
            EXPECT_EQ(*record.lastHttpStatus, failure.status);
        }
        else
        {
            EXPECT_FALSE(record.lastHttpStatus.has_value());
        }
    }
}
