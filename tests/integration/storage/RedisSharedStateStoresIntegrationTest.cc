#include <drogon/drogon_test.h>

#include <fulla/drogon/adapters/RedisConsentChallengeStore.h>
#include <fulla/drogon/adapters/RedisFailureRateLimiter.h>
#include <fulla/drogon/adapters/RedisSessionStateBridge.h>
#include <fulla/drogon/adapters/RedisWebAuthnChallengeStore.h>

#include "contract/ContractFixtures.h"

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

using fulla::common::ports::ConsentChallengeStatus;
using fulla::common::utils::RateLimiterConfig;
using fulla::drogon::adapters::RedisConsentChallengeStore;
using fulla::drogon::adapters::RedisFailureRateLimiter;
using fulla::drogon::adapters::RedisSessionStateBridge;
using fulla::drogon::adapters::RedisWebAuthnChallengeStore;
using fulla::drogon::adapters::SessionStateSnapshot;
using fulla::identity::ChallengeStoreStatus;
using fulla::test::contract::getRedisClientOrNull;
using fulla::test::contract::uniqueSuffix;
using fulla::test::contract::waitForValue;
using fulla::test::contract::waitForVoid;

DROGON_TEST(Integration_P2_SharedState_RedisRateLimiterLifecycle)
{
    auto redis = getRedisClientOrNull();
    if (!redis)
        return;

    RateLimiterConfig cfg;
    cfg.maxFailures = 3;
    cfg.windowSeconds = std::chrono::seconds(2);
    cfg.maxBuckets = 1000;

    RedisFailureRateLimiter limiter(redis, cfg);
    const std::string key = "127.0.0.1|p2-4a-" + uniqueSuffix();

    auto rem0 = waitForValue<std::chrono::seconds>([&](auto cb) {
        limiter.checkThrottled(key, std::move(cb));
    });
    CHECK(rem0.count() == 0);

    for (int i = 0; i < 3; ++i)
    {
        waitForVoid([&](auto cb) { limiter.recordFailure(key, std::move(cb)); });
    }

    auto remThrottled = waitForValue<std::chrono::seconds>([&](auto cb) {
        limiter.checkThrottled(key, std::move(cb));
    });
    CHECK(remThrottled.count() >= 1);
    CHECK(remThrottled.count() <= 2);

    waitForVoid([&](auto cb) { limiter.recordSuccess(key, std::move(cb)); });
    auto remAfterReset = waitForValue<std::chrono::seconds>([&](auto cb) {
        limiter.checkThrottled(key, std::move(cb));
    });
    CHECK(remAfterReset.count() == 0);

    // Window expiry resets bucket without calling recordSuccess.
    for (int i = 0; i < 3; ++i)
    {
        waitForVoid([&](auto cb) { limiter.recordFailure(key, std::move(cb)); });
    }
    auto remAgain = waitForValue<std::chrono::seconds>([&](auto cb) {
        limiter.checkThrottled(key, std::move(cb));
    });
    CHECK(remAgain.count() >= 1);

    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    auto remExpired = waitForValue<std::chrono::seconds>([&](auto cb) {
        limiter.checkThrottled(key, std::move(cb));
    });
    CHECK(remExpired.count() == 0);
}

DROGON_TEST(Integration_P2_SharedState_RedisWebAuthnChallengeLifecycle)
{
    auto redis = getRedisClientOrNull();
    if (!redis)
        return;

    RedisWebAuthnChallengeStore store(redis);
    const std::string key = "reg:p2-4a-" + uniqueSuffix();

    auto st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.store(key, "expected-challenge-1", 30, std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::Ok);

    // Wrong challenge fails and burns the stored entry atomically.
    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.consume(key, "wrong-challenge", std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::InvalidOrExpired);

    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.consume(key, "expected-challenge-1", std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::InvalidOrExpired);

    // Valid store -> consume -> replay rejected.
    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.store(key, "expected-challenge-2", 30, std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::Ok);

    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.consume(key, "expected-challenge-2", std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::Ok);

    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.consume(key, "expected-challenge-2", std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::InvalidOrExpired);

    // TTL expiry check (1s TTL).
    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.store(key, "expiring-chal", 1, std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::Ok);

    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    st = waitForValue<ChallengeStoreStatus>([&](auto cb) {
        store.consume(key, "expiring-chal", std::move(cb));
    });
    CHECK(st == ChallengeStoreStatus::InvalidOrExpired);
}

DROGON_TEST(Integration_P2_SharedState_RedisConsentChallengeLifecycle)
{
    auto redis = getRedisClientOrNull();
    if (!redis)
        return;

    RedisConsentChallengeStore store(redis);
    const std::string sid = "sid-p2-4a-" + uniqueSuffix();

    // CSRF: mint -> peek (non-destructive) -> consume (Ok) -> replay (NotFound).
    auto st = waitForValue<ConsentChallengeStatus>([&](auto cb) {
        store.mintCsrf(sid, "nonce-1", 60, 5, std::move(cb));
    });
    CHECK(st == ConsentChallengeStatus::Ok);

    st = waitForValue<ConsentChallengeStatus>([&](auto cb) {
        store.peekCsrf(sid, "nonce-1", std::move(cb));
    });
    CHECK(st == ConsentChallengeStatus::Ok);

    st = waitForValue<ConsentChallengeStatus>([&](auto cb) {
        store.consumeCsrf(sid, "nonce-1", std::move(cb));
    });
    CHECK(st == ConsentChallengeStatus::Ok);

    st = waitForValue<ConsentChallengeStatus>([&](auto cb) {
        store.consumeCsrf(sid, "nonce-1", std::move(cb));
    });
    CHECK(st == ConsentChallengeStatus::NotFound);

    // CSRF bounded FIFO slot eviction (maxSlots = 2).
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintCsrf(sid, "n1", 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintCsrf(sid, "n2", 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintCsrf(sid, "n3", 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);

    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.peekCsrf(sid, "n1", std::move(cb));
          }) == ConsentChallengeStatus::NotFound);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.consumeCsrf(sid, "n2", std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.consumeCsrf(sid, "n3", std::move(cb));
          }) == ConsentChallengeStatus::Ok);

    // OrgContext: mint -> overwrite same state -> peek -> consume -> replay.
    using OrgResult = std::pair<ConsentChallengeStatus, std::optional<int32_t>>;
    auto peekOrg = [&](const std::string &state) -> OrgResult {
        std::promise<OrgResult> p;
        auto f = p.get_future();
        store.peekOrgContext(sid, state, [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
            p.set_value({s, o});
        });
        if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("timeout waiting for peekOrgContext");
        return f.get();
    };
    auto consumeOrg = [&](const std::string &state) -> OrgResult {
        std::promise<OrgResult> p;
        auto f = p.get_future();
        store.consumeOrgContext(sid, state, [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
            p.set_value({s, o});
        });
        if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("timeout waiting for consumeOrgContext");
        return f.get();
    };

    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintOrgContext(sid, "st-a", 10, 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintOrgContext(sid, "st-a", 25, 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);

    auto peeked = peekOrg("st-a");
    CHECK(peeked.first == ConsentChallengeStatus::Ok);
    CHECK(peeked.second == std::optional<int32_t>(25));

    auto consumed = consumeOrg("st-a");
    CHECK(consumed.first == ConsentChallengeStatus::Ok);
    CHECK(consumed.second == std::optional<int32_t>(25));

    auto replay = consumeOrg("st-a");
    CHECK(replay.first == ConsentChallengeStatus::NotFound);
    CHECK(!replay.second.has_value());

    // Invalid/empty argument guards on a live Redis client.
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintCsrf("", "n", 60, 5, std::move(cb));
          }) == ConsentChallengeStatus::NotFound);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.peekCsrf(sid, "", std::move(cb));
          }) == ConsentChallengeStatus::NotFound);

    // OrgContext bounded FIFO slot eviction (maxSlots = 2).
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintOrgContext(sid, "s1", 1, 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintOrgContext(sid, "s2", 2, 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);
    CHECK(waitForValue<ConsentChallengeStatus>([&](auto cb) {
              store.mintOrgContext(sid, "s3", 3, 60, 2, std::move(cb));
          }) == ConsentChallengeStatus::Ok);

    auto evicted = peekOrg("s1");
    CHECK(evicted.first == ConsentChallengeStatus::NotFound);
    auto kept2 = consumeOrg("s2");
    CHECK(kept2.first == ConsentChallengeStatus::Ok);
    CHECK(kept2.second == std::optional<int32_t>(2));
    auto kept3 = consumeOrg("s3");
    CHECK(kept3.first == ConsentChallengeStatus::Ok);
    CHECK(kept3.second == std::optional<int32_t>(3));
}

DROGON_TEST(Integration_P2_SharedState_RedisSessionStateBridge_CrossReplicaRoundTrip)
{
    auto redis = getRedisClientOrNull();
    if (!redis)
    {
        return;
    }

    const std::string prefix = "fulla:test:sessstate:" + uniqueSuffix() + ":";
    auto bridgeA = std::make_shared<RedisSessionStateBridge>(redis, 120, "JSESSIONID", prefix);
    auto bridgeB = std::make_shared<RedisSessionStateBridge>(redis, 120, "JSESSIONID", prefix);
    const std::string sid = "sid-" + uniqueSuffix();

    auto loadOn = [&](const std::shared_ptr<RedisSessionStateBridge> &bridge) {
        std::promise<std::pair<bool, std::optional<SessionStateSnapshot>>> p;
        auto f = p.get_future();
        bridge->loadSnapshot(
          sid,
          [&](bool ok, std::optional<SessionStateSnapshot> snap, std::string) {
              p.set_value({ok, std::move(snap)});
          }
        );
        if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("timeout waiting for loadSnapshot");
        return f.get();
    };

    // 1. Replica A persists MFA-pending login snapshot -> Replica B reads exact fields.
    SessionStateSnapshot pending;
    pending.userId = "101";
    pending.sub = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
    pending.authTime = 1764001000;
    pending.amr = "pwd";
    pending.mfaPending = true;
    pending.mfaCodeChallenge = "pkce-chal-xyz";
    pending.mfaCodeChallengeMethod = "S256";

    CHECK(waitForValue<bool>([&](auto cb) {
        bridgeA->saveSnapshot(sid, pending, std::move(cb));
    }));

    auto loaded1 = loadOn(bridgeB);
    REQUIRE(loaded1.first);
    REQUIRE(loaded1.second.has_value());
    CHECK(*loaded1.second == pending);

    // 2. Replica B elevates session (clears mfaPending, updates amr/authTime) -> Replica A sees it.
    SessionStateSnapshot elevated;
    elevated.userId = "101";
    elevated.sub = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
    elevated.authTime = 1764001050;
    elevated.amr = "pwd mfa";

    CHECK(waitForValue<bool>([&](auto cb) {
        bridgeB->saveSnapshot(sid, elevated, std::move(cb));
    }));

    auto loaded2 = loadOn(bridgeA);
    REQUIRE(loaded2.first);
    REQUIRE(loaded2.second.has_value());
    CHECK(*loaded2.second == elevated);
    CHECK(!loaded2.second->mfaPending.has_value());

    // 3. Replica B deletes on logout -> Replica A observes nil.
    CHECK(waitForValue<bool>([&](auto cb) {
        bridgeB->deleteSnapshot(sid, std::move(cb));
    }));

    auto loaded3 = loadOn(bridgeA);
    CHECK(loaded3.first);
    CHECK(!loaded3.second.has_value());
}
