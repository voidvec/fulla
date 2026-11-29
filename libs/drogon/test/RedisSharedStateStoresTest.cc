#include <fulla/drogon/adapters/RedisConsentChallengeStore.h>
#include <fulla/drogon/adapters/RedisFailureRateLimiter.h>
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
using fulla::drogon::adapters::RedisWebAuthnChallengeStore;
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

}  // namespace
