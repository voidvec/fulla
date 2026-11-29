// WebhookDeliveryServiceTest.cc
//
// P2-2b unit tests for the domain-layer webhook delivery service:
// endpoint URL validation, event filter validation against AuditActions.h
// closed set, HMAC-SHA256 signature formatting, secret generation, retry
// exponential backoff schedule, and asynchronous dispatch/retry flows.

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

    void listAll(ListCallback &&cb) override
    {
        cb(subscriptions);
    }

    void listEnabled(ListCallback &&cb) override
    {
        std::vector<WebhookSubscriptionRecord> out;
        for (const auto &s : subscriptions)
        {
            if (s.enabled)
                out.push_back(s);
        }
        cb(std::move(out));
    }

    void findById(int32_t id, FindCallback &&cb) override
    {
        for (const auto &s : subscriptions)
        {
            if (s.id == id)
            {
                cb(s);
                return;
            }
        }
        cb(std::nullopt);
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
        cb(std::move(out));
    }
};

struct CapturedRequest
{
    std::string url;
    std::string body;
    std::map<std::string, std::string> headers;
};

}  // namespace

TEST(WebhookDeliveryServiceTest, ValidatesHttpsEndpointUrls)
{
    std::string detail;
    EXPECT_TRUE(WebhookDeliveryService::validateEndpointUrl("https://hooks.example.com/events", detail));
    EXPECT_TRUE(WebhookDeliveryService::validateEndpointUrl("https://127.0.0.1:8443/hook", detail));

    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("http://hooks.example.com/events", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https:///path", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl("https://hooks.example.com/a b", detail));
    EXPECT_FALSE(WebhookDeliveryService::validateEndpointUrl(
      "https://example.com/" + std::string(1024, 'a'), detail));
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

TEST(WebhookDeliveryServiceTest, MatchesWildcardSpecificAndDisabledSubscriptions)
{
    WebhookSubscriptionRecord wildcard;
    wildcard.enabled = true;
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(wildcard, ae::kLoginSuccess));
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(wildcard, ae::kTokenIssued));

    WebhookSubscriptionRecord filtered;
    filtered.enabled = true;
    filtered.events = {ae::kLoginSuccess, ae::kUserCreate};
    EXPECT_TRUE(WebhookDeliveryService::matchesSubscription(filtered, ae::kLoginSuccess));
    EXPECT_FALSE(WebhookDeliveryService::matchesSubscription(filtered, ae::kTokenIssued));

    filtered.enabled = false;
    EXPECT_FALSE(WebhookDeliveryService::matchesSubscription(filtered, ae::kLoginSuccess));
}

TEST(WebhookDeliveryServiceTest, ComputesRfc4231HmacSha256SignatureAndSecretFormat)
{
    FakeCryptoProvider crypto(42);

    // RFC 4231 Test Case 2: key = "Jefe", data = "what do ya want for nothing?"
    const std::string header = WebhookDeliveryService::computeSignatureHeader(
      crypto, "Jefe", "what do ya want for nothing?");
    EXPECT_EQ(header, "sha256=5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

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

TEST(WebhookDeliveryServiceTest, DispatchesSignedJsonToMatchingSubscriptionsOnly)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://a.example.invalid/hook", "sec_a", {ae::kLoginSuccess}, "login only", true, "", ""});
    repo->subscriptions.push_back(
      {2, "https://b.example.invalid/hook", "sec_b", {}, "wildcard", true, "", ""});
    repo->subscriptions.push_back(
      {3, "https://c.example.invalid/hook", "sec_c", {ae::kUserCreate}, "other event", true, "", ""});
    repo->subscriptions.push_back(
      {4, "https://d.example.invalid/hook", "sec_d", {}, "disabled", false, "", ""});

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
    EXPECT_EQ(requests[0].headers["X-Fulla-Signature"],
              WebhookDeliveryService::computeSignatureHeader(*crypto, "sec_a", requests[0].body));
    EXPECT_EQ(requests[1].headers["X-Fulla-Signature"],
              WebhookDeliveryService::computeSignatureHeader(*crypto, "sec_b", requests[1].body));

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

TEST(WebhookDeliveryServiceTest, WalksExponentialBackoffAndMarksDeadAfterThreeRetries)
{
    auto repo = std::make_shared<FakeWebhookRepository>();
    repo->subscriptions.push_back(
      {1, "https://retry.example.invalid/hook", "sec_retry", {}, "", true, "", ""});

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
