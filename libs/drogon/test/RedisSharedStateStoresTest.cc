#include <fulla/drogon/adapters/RedisConsentChallengeStore.h>
#include <fulla/drogon/adapters/RedisFailureRateLimiter.h>
#include <fulla/drogon/adapters/RedisSessionStateBridge.h>
#include <fulla/drogon/adapters/RedisWebAuthnChallengeStore.h>

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace
{

using fulla::common::ports::ConsentChallengeStatus;
using fulla::common::utils::RateLimiterConfig;
using fulla::drogon::adapters::RedisConsentChallengeStore;
using fulla::drogon::adapters::RedisFailureRateLimiter;
using fulla::drogon::adapters::RedisSessionStateBridge;
using fulla::drogon::adapters::RedisWebAuthnChallengeStore;
using fulla::drogon::adapters::SessionStateSnapshot;
using fulla::identity::ChallengeStoreStatus;

TEST(RedisSharedStateStoresTest, FailureRateLimiterNullRedisIsFailOpen)
{
    RateLimiterConfig cfg;
    cfg.maxFailures = 2;
    cfg.windowSeconds = std::chrono::seconds(60);

    RedisFailureRateLimiter limiter(nullptr, cfg);

    std::chrono::seconds retry(-1);
    limiter.checkThrottled("127.0.0.1|client", [&](std::chrono::seconds rem) { retry = rem; });
    EXPECT_EQ(retry.count(), 0);

    bool failureDone = false;
    limiter.recordFailure("127.0.0.1|client", [&]() { failureDone = true; });
    EXPECT_TRUE(failureDone);

    bool successDone = false;
    limiter.recordSuccess("127.0.0.1|client", [&]() { successDone = true; });
    EXPECT_TRUE(successDone);
}

TEST(RedisSharedStateStoresTest, WebAuthnChallengeStoreNullRedisOrEmptyArgsFailClosed)
{
    RedisWebAuthnChallengeStore store(nullptr);

    ChallengeStoreStatus storeStatus = ChallengeStoreStatus::Ok;
    store.store("reg:sub-1", "chal-1", 300, [&](ChallengeStoreStatus st) { storeStatus = st; });
    EXPECT_EQ(storeStatus, ChallengeStoreStatus::Unavailable);

    ChallengeStoreStatus consumeStatus = ChallengeStoreStatus::Ok;
    store.consume("reg:sub-1", "chal-1", [&](ChallengeStoreStatus st) { consumeStatus = st; });
    EXPECT_EQ(consumeStatus, ChallengeStoreStatus::Unavailable);

    // With null Redis client, store/consume fail closed as Unavailable.
    ChallengeStoreStatus badStoreStatus = ChallengeStoreStatus::Ok;
    store.store("", "chal-1", 300, [&](ChallengeStoreStatus st) { badStoreStatus = st; });
    EXPECT_EQ(badStoreStatus, ChallengeStoreStatus::Unavailable);

    ChallengeStoreStatus zeroTtlStatus = ChallengeStoreStatus::Ok;
    store.store("reg:sub-1", "chal-1", 0, [&](ChallengeStoreStatus st) { zeroTtlStatus = st; });
    EXPECT_EQ(zeroTtlStatus, ChallengeStoreStatus::Unavailable);

    ChallengeStoreStatus emptyKeyConsume = ChallengeStoreStatus::Ok;
    store.consume("", "chal-1", [&](ChallengeStoreStatus st) { emptyKeyConsume = st; });
    EXPECT_EQ(emptyKeyConsume, ChallengeStoreStatus::Unavailable);
}

TEST(RedisSharedStateStoresTest, ConsentChallengeStoreNullRedisOrEmptyArgsFailClosed)
{
    RedisConsentChallengeStore store(nullptr);

    ConsentChallengeStatus st = ConsentChallengeStatus::Ok;
    store.mintCsrf("sid-1", "nonce-1", 600, 5, [&](ConsentChallengeStatus s) { st = s; });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);

    st = ConsentChallengeStatus::Ok;
    store.peekCsrf("sid-1", "nonce-1", [&](ConsentChallengeStatus s) { st = s; });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);

    st = ConsentChallengeStatus::Ok;
    store.consumeCsrf("sid-1", "nonce-1", [&](ConsentChallengeStatus s) { st = s; });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);

    st = ConsentChallengeStatus::Ok;
    store.mintOrgContext("sid-1", "state-1", 42, 600, 5, [&](ConsentChallengeStatus s) {
        st = s;
    });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);

    ConsentChallengeStatus orgSt = ConsentChallengeStatus::Ok;
    std::optional<int32_t> orgVal = 99;
    store.peekOrgContext("sid-1", "state-1",
                         [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
                             orgSt = s;
                             orgVal = o;
                         });
    EXPECT_EQ(orgSt, ConsentChallengeStatus::Unavailable);
    EXPECT_FALSE(orgVal.has_value());

    orgSt = ConsentChallengeStatus::Ok;
    orgVal = 99;
    store.consumeOrgContext("sid-1", "state-1",
                            [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
                                orgSt = s;
                                orgVal = o;
                            });
    EXPECT_EQ(orgSt, ConsentChallengeStatus::Unavailable);
    EXPECT_FALSE(orgVal.has_value());

    st = ConsentChallengeStatus::Ok;
    store.mintCsrf("", "nonce-1", 600, 5, [&](ConsentChallengeStatus s) { st = s; });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);

    st = ConsentChallengeStatus::Ok;
    store.peekCsrf("sid-1", "", [&](ConsentChallengeStatus s) { st = s; });
    EXPECT_EQ(st, ConsentChallengeStatus::Unavailable);
}

TEST(RedisSharedStateStoresTest, SessionStateSnapshotTrackedMarkerAloneIsNotEmpty)
{
    SessionStateSnapshot snapshot;
    snapshot.trackedInStore = true;
    EXPECT_FALSE(snapshot.isEmpty());
}

TEST(RedisSharedStateStoresTest, SessionStateSnapshotSerializeDeserializeRoundTrip)
{
    SessionStateSnapshot full;
    full.userId = "42";
    full.sub = "11111111-2222-3333-4444-555555555555";
    full.authTime = 1764000123;
    full.amr = "pwd mfa";
    full.mfaPending = true;
    full.mustChangePassword = false;
    full.mfaCodeChallenge = "abc123challenge";
    full.mfaCodeChallengeMethod = "S256";
    full.trackedInStore = true;
    full.storeSessionId = "store-session-1";
    EXPECT_FALSE(full.isEmpty());

    const std::string json = SessionStateSnapshot::serialize(full);
    const auto decoded = SessionStateSnapshot::deserialize(json);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(*decoded, full);

    SessionStateSnapshot empty;
    EXPECT_TRUE(empty.isEmpty());
    const auto decodedEmpty =
      SessionStateSnapshot::deserialize(SessionStateSnapshot::serialize(empty));
    ASSERT_TRUE(decodedEmpty.has_value());
    EXPECT_TRUE(decodedEmpty->isEmpty());

    EXPECT_FALSE(SessionStateSnapshot::deserialize("").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("{bad json").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("[]").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("{\"auth_time\":\"not-int\"}").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("{\"mfa_pending\":123}").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("{\"tracked_in_store\":\"true\"}").has_value());
    EXPECT_FALSE(SessionStateSnapshot::deserialize("{\"session_store_id\":123}").has_value());
}

TEST(RedisSharedStateStoresTest, SessionStateBridgeNullRedisIsSafeNoOp)
{
    RedisSessionStateBridge bridge(nullptr, 1800);
    EXPECT_EQ(bridge.keyFor("sid-abc"), "fulla:session:state:sid-abc");

    bool loadOk = true;
    std::optional<SessionStateSnapshot> loaded;
    bridge.loadSnapshot(
      "sid-abc",
      [&](bool ok, std::optional<SessionStateSnapshot> snap, std::string) {
          loadOk = ok;
          loaded = std::move(snap);
      }
    );
    EXPECT_FALSE(loadOk);
    EXPECT_FALSE(loaded.has_value());

    SessionStateSnapshot snap;
    snap.userId = "7";
    bool saveOk = true;
    bridge.saveSnapshot("sid-abc", snap, [&](bool ok) { saveOk = ok; });
    EXPECT_FALSE(saveOk);

    bool delOk = true;
    bridge.deleteSnapshot("sid-abc", [&](bool ok) { delOk = ok; });
    EXPECT_FALSE(delOk);

    bool chainCalled = false;
    bridge.hydrateRequest(
      nullptr,
      [](const ::drogon::HttpResponsePtr &) {},
      [&]() { chainCalled = true; }
    );
    EXPECT_TRUE(chainCalled);
}

}  // namespace
