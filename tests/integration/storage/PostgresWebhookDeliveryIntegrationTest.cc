// PostgresWebhookDeliveryIntegrationTest.cc
//
// P2-2b integration tests exercising webhook_deliveries persistence, retry
// scheduling (1m/5m/30m -> dead), listDueDeliveries / claimDueDeliveries
// boundaries, 200 delivery completion, and purgeOldDeliveries against Postgres.

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/testing/FakeClock.h>
#include <fulla/drogon/adapters/OpenSslCryptoProvider.h>
#include <fulla/identity/WebhookDeliveryService.h>
#include <fulla/storage/postgres/PostgresWebhookRepository.h>

#include "contract/ContractFixtures.h"

#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using fulla::common::observability::AuditEvent;
using fulla::common::testing::FakeClock;
using fulla::drogon::adapters::OpenSslCryptoProvider;
using fulla::identity::WebhookDeliveryRecord;
using fulla::identity::WebhookDeliveryService;
using fulla::identity::WebhookSubscriptionRecord;
using fulla::storage::postgres::PostgresWebhookRepository;
using fulla::test::contract::getPostgresClientOrNull;
using fulla::test::contract::uniqueSuffix;
using fulla::test::contract::waitForVoid;
namespace ae = fulla::common::observability::audit_events;

DROGON_TEST(Integration_P2_Webhooks_PostgresDeliveryAndRetrySchedule)
{
    auto db = getPostgresClientOrNull();
    if (!db)
    {
        return;
    }

    auto repo = std::make_shared<PostgresWebhookRepository>(db);
    auto crypto = std::make_shared<OpenSslCryptoProvider>();
    // The server's real-clock retry timer shares this repository. Keep the
    // fixture beyond that timer's horizon while exercising the fake-clock bounds.
    const int64_t t0 = ::trantor::Date::now().secondsSinceEpoch() + 120;
    auto clock = std::make_shared<FakeClock>(t0);

    int nextHttpStatus = 500;
    std::string lastSignature;
    std::string lastTimestamp;
    std::string lastBody;

    auto svc = std::make_shared<WebhookDeliveryService>(
      repo,
      crypto,
      clock,
      [&](const std::string &,
          const std::string &body,
          const std::vector<std::pair<std::string, std::string>> &headers,
          WebhookDeliveryService::PostCallback &&cb) {
          lastBody = body;
          for (const auto &[k, v] : headers)
          {
              if (k == "X-Fulla-Signature")
                  lastSignature = v;
              if (k == "X-Fulla-Timestamp")
                  lastTimestamp = v;
          }
          cb(true, nextHttpStatus, nextHttpStatus >= 400 ? "upstream error" : "");
      },
      [suffix = uniqueSuffix()]() mutable { return "evt-pg-" + suffix + "-" + uniqueSuffix(); },
      nullptr,
      true);

    // 1. Insert subscription into Postgres.
    WebhookSubscriptionRecord subInput;
    subInput.endpointUrl = "https://hooks.example.invalid/pg-" + uniqueSuffix();
    subInput.secret = WebhookDeliveryService::generateSecret(*crypto);
    subInput.events = {ae::kLoginSuccess};
    subInput.description = "PG delivery integration";
    subInput.enabled = true;

    std::promise<WebhookSubscriptionRecord> insertSubPromise;
    auto insertSubFuture = insertSubPromise.get_future();
    repo->insertSubscription(
      subInput,
      [&](bool ok, const std::string &, std::optional<WebhookSubscriptionRecord> rec) {
          REQUIRE(ok);
          REQUIRE(rec.has_value());
          insertSubPromise.set_value(*rec);
      });
    REQUIRE(insertSubFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    WebhookSubscriptionRecord sub = insertSubFuture.get();

    waitForVoid([&](auto cb) { svc->refreshSubscriptions(std::move(cb)); });

    // Helper: read delivery rows for this subscription ordered by id ASC.
    auto fetchDeliveries = [&](const std::string &eventId) {
        auto r = db->execSqlSync(
          "SELECT status, attempt_count, last_http_status, "
          "       COALESCE(EXTRACT(EPOCH FROM next_attempt_at)::bigint, 0) AS next_epoch "
          "FROM webhook_deliveries "
          "WHERE subscription_id = $1 AND event_id = $2 "
          "ORDER BY id ASC",
          sub.id,
          eventId);
        return r;
    };

    // 2. Dispatch failure event (500) -> pending, attempt_count=1, next_attempt_at = t0 + 60.
    AuditEvent evFail;
    evFail.action = ae::kLoginSuccess;
    evFail.outcome = "success";
    svc->dispatchEvent(evFail);

    // Wait briefly until the async insert+attempt+updateDelivery settles in Postgres.
    std::string failEventId;
    for (int i = 0; i < 40; ++i)
    {
        auto rows = db->execSqlSync(
          "SELECT event_id, status, attempt_count, last_http_status, "
          "       COALESCE(EXTRACT(EPOCH FROM next_attempt_at)::bigint, 0) AS next_epoch "
          "FROM webhook_deliveries WHERE subscription_id = $1 ORDER BY id ASC",
          sub.id);
        if (!rows.empty() && rows[0]["attempt_count"].as<int32_t>() == 1)
        {
            failEventId = rows[0]["event_id"].as<std::string>();
            CHECK(rows[0]["status"].as<std::string>() == "pending");
            CHECK(rows[0]["last_http_status"].as<int32_t>() == 500);
            CHECK(rows[0]["next_epoch"].as<int64_t>() == t0 + 60);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(!failEventId.empty());
    CHECK(lastTimestamp == std::to_string(t0));
    CHECK(lastSignature ==
          WebhookDeliveryService::computeSignatureHeader(*crypto, sub.secret, t0, lastBody));

    // 3. Direct listDueDeliveries window assertion: excluded at +59s, included at +60s.
    auto queryDueContains = [&](int64_t nowEpoch) -> bool {
        std::promise<bool> p;
        auto f = p.get_future();
        repo->listDueDeliveries(
          nowEpoch, 100, [&](bool ok, std::vector<WebhookDeliveryRecord> recs) {
              bool found = false;
              if (ok)
              {
                  for (const auto &d : recs)
                  {
                      if (d.subscriptionId == sub.id && d.eventId == failEventId)
                          found = true;
                  }
              }
              p.set_value(found);
          });
        if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            return false;
        return f.get();
    };
    CHECK(!queryDueContains(t0 + 59));
    CHECK(queryDueContains(t0 + 60));

    // 4. Walk 1m (+60), 5m (+300), 30m (+1800) retry schedule -> dead at attempt_count=4.
    auto runRetryAt = [&](int64_t epoch) -> size_t {
        clock->setSeconds(epoch);
        std::promise<size_t> p;
        auto f = p.get_future();
        svc->processDueRetries(50, [&](size_t n) { p.set_value(n); });
        if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("timeout waiting for processDueRetries");
        return f.get();
    };

    CHECK(runRetryAt(t0 + 60) >= 1u);
    {
        auto r = fetchDeliveries(failEventId);
        REQUIRE(r.size() == 1u);
        CHECK(r[0]["status"].as<std::string>() == "pending");
        CHECK(r[0]["attempt_count"].as<int32_t>() == 2);
        CHECK(r[0]["next_epoch"].as<int64_t>() == t0 + 60 + 300);
    }

    CHECK(runRetryAt(t0 + 60 + 300) >= 1u);
    {
        auto r = fetchDeliveries(failEventId);
        REQUIRE(r.size() == 1u);
        CHECK(r[0]["status"].as<std::string>() == "pending");
        CHECK(r[0]["attempt_count"].as<int32_t>() == 3);
        CHECK(r[0]["next_epoch"].as<int64_t>() == t0 + 60 + 300 + 1800);
    }

    CHECK(runRetryAt(t0 + 60 + 300 + 1800) >= 1u);
    {
        auto r = fetchDeliveries(failEventId);
        REQUIRE(r.size() == 1u);
        CHECK(r[0]["status"].as<std::string>() == "dead");
        CHECK(r[0]["attempt_count"].as<int32_t>() == 4);
        CHECK(r[0]["next_epoch"].as<int64_t>() == 0);
    }

    // 5. Dispatch with 200 -> delivered immediately.
    nextHttpStatus = 200;
    clock->setSeconds(t0 + 5000);
    AuditEvent evOk;
    evOk.action = ae::kLoginSuccess;
    evOk.outcome = "success";
    svc->dispatchEvent(evOk);

    bool okDelivered = false;
    for (int i = 0; i < 40; ++i)
    {
        auto rows = db->execSqlSync(
          "SELECT status, attempt_count, "
          "       COALESCE(EXTRACT(EPOCH FROM next_attempt_at)::bigint, 0) AS next_epoch "
          "FROM webhook_deliveries WHERE subscription_id = $1 AND event_id <> $2",
          sub.id,
          failEventId);
        if (!rows.empty() && rows[0]["status"].as<std::string>() == "delivered")
        {
            CHECK(rows[0]["attempt_count"].as<int32_t>() == 1);
            CHECK(rows[0]["next_epoch"].as<int64_t>() == 0);
            okDelivered = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(okDelivered);

    // 6. Retention purge deletes terminal rows older than cutoff (updated_at = NOW()).
    std::promise<int64_t> purgePromise;
    auto purgeFuture = purgePromise.get_future();
    repo->purgeOldDeliveries(
      fulla::test::contract::nowSeconds() + 60,
      [&](bool ok, const std::string &, int64_t count) {
          REQUIRE(ok);
          purgePromise.set_value(count);
      });
    REQUIRE(purgeFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK(purgeFuture.get() >= 2);

    // Cleanup subscription.
    std::promise<bool> delPromise;
    auto delFuture = delPromise.get_future();
    repo->deleteById(sub.id, [&](bool ok, const std::string &, std::optional<WebhookSubscriptionRecord>) {
        delPromise.set_value(ok);
    });
    REQUIRE(delFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK(delFuture.get());
}
