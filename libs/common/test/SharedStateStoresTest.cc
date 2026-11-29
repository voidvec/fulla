#include <fulla/common/ports/IClock.h>
#include <fulla/common/utils/MemoryConsentChallengeStore.h>
#include <fulla/common/utils/MemoryFailureRateLimiter.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace
{

using fulla::common::ports::ConsentChallengeStatus;
using fulla::common::ports::IClock;
using fulla::common::utils::MemoryConsentChallengeStore;
using fulla::common::utils::MemoryFailureRateLimiter;
using fulla::common::utils::RateLimiterConfig;

class TestClock : public IClock
{
  public:
    explicit TestClock(int64_t initialSeconds = 1704067200) : seconds_(initialSeconds) {}

    int64_t nowSeconds() const override { return seconds_; }
    int64_t nowMilliseconds() const override { return seconds_ * 1000; }

    void advanceSeconds(int64_t delta) { seconds_ += delta; }

  private:
    int64_t seconds_;
};

TEST(MemoryFailureRateLimiterTest, ThresholdThrottleResetAndWindowExpiry)
{
    auto clock = std::make_shared<TestClock>(1000);
    RateLimiterConfig cfg;
    cfg.maxFailures = 3;
    cfg.windowSeconds = std::chrono::seconds(60);
    cfg.maxBuckets = 100;

    MemoryFailureRateLimiter limiter(cfg, clock);
    const std::string key = "10.0.0.1|client-a";

    auto check = [&](const std::string &k) {
        std::chrono::seconds retry(-1);
        limiter.checkThrottled(k, [&](std::chrono::seconds r) { retry = r; });
        return retry.count();
    };

    EXPECT_EQ(check(key), 0);

    // 2 failures < maxFailures(3): still allowed.
    limiter.recordFailure(key, []() {});
    limiter.recordFailure(key, []() {});
    EXPECT_EQ(check(key), 0);

    // 3rd failure hits threshold -> Retry-After == 60s.
    limiter.recordFailure(key, []() {});
    EXPECT_EQ(check(key), 60);

    // Advance 25s -> remaining drops to 35s.
    clock->advanceSeconds(25);
    EXPECT_EQ(check(key), 35);

    // Separate bucket remains unthrottled.
    EXPECT_EQ(check("10.0.0.1|client-b"), 0);

    // Success clears the failure bucket.
    limiter.recordSuccess(key, []() {});
    EXPECT_EQ(check(key), 0);

    // Re-trigger throttle, then let the window expire without recordSuccess.
    limiter.recordFailure(key, []() {});
    clock->advanceSeconds(10);
    limiter.recordFailure(key, []() {});
    limiter.recordFailure(key, []() {});
    EXPECT_EQ(check(key), 50);

    clock->advanceSeconds(51);
    EXPECT_EQ(check(key), 0);
}

TEST(MemoryFailureRateLimiterTest, MaxBucketsEvictsOldestBucket)
{
    auto clock = std::make_shared<TestClock>(1000);
    RateLimiterConfig cfg;
    cfg.maxFailures = 1;
    cfg.windowSeconds = std::chrono::seconds(60);
    cfg.maxBuckets = 2;

    MemoryFailureRateLimiter limiter(cfg, clock);
    limiter.recordFailure("k1", []() {});
    clock->advanceSeconds(5);
    limiter.recordFailure("k2", []() {});
    clock->advanceSeconds(5);
    // Adding k3 exceeds maxBuckets=2 and should evict oldest (k1).
    limiter.recordFailure("k3", []() {});

    std::chrono::seconds r1(-1), r2(-1), r3(-1);
    limiter.checkThrottled("k1", [&](std::chrono::seconds r) { r1 = r; });
    limiter.checkThrottled("k2", [&](std::chrono::seconds r) { r2 = r; });
    limiter.checkThrottled("k3", [&](std::chrono::seconds r) { r3 = r; });

    EXPECT_EQ(r1.count(), 0);
    EXPECT_GT(r2.count(), 0);
    EXPECT_GT(r3.count(), 0);
}

TEST(MemoryConsentChallengeStoreTest, CsrfMintPeekConsumeExpiryFifoAndSessionIsolation)
{
    auto clock = std::make_shared<TestClock>(5000);
    MemoryConsentChallengeStore store(clock);

    auto mintCsrf = [&](const std::string &sid, const std::string &nonce, int64_t ttl, size_t cap) {
        ConsentChallengeStatus st = ConsentChallengeStatus::NotFound;
        store.mintCsrf(sid, nonce, ttl, cap, [&](ConsentChallengeStatus s) { st = s; });
        return st;
    };
    auto peekCsrf = [&](const std::string &sid, const std::string &nonce) {
        ConsentChallengeStatus st = ConsentChallengeStatus::Unavailable;
        store.peekCsrf(sid, nonce, [&](ConsentChallengeStatus s) { st = s; });
        return st;
    };
    auto consumeCsrf = [&](const std::string &sid, const std::string &nonce) {
        ConsentChallengeStatus st = ConsentChallengeStatus::Unavailable;
        store.consumeCsrf(sid, nonce, [&](ConsentChallengeStatus s) { st = s; });
        return st;
    };

    EXPECT_EQ(mintCsrf("sid-1", "n1", 600, 5), ConsentChallengeStatus::Ok);
    EXPECT_EQ(peekCsrf("sid-2", "n1"), ConsentChallengeStatus::NotFound);
    EXPECT_EQ(peekCsrf("sid-1", "n1"), ConsentChallengeStatus::Ok);
    EXPECT_EQ(consumeCsrf("sid-1", "n1"), ConsentChallengeStatus::Ok);
    EXPECT_EQ(consumeCsrf("sid-1", "n1"), ConsentChallengeStatus::NotFound);

    // FIFO eviction when maxSlots=2.
    EXPECT_EQ(mintCsrf("sid-1", "a", 600, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(mintCsrf("sid-1", "b", 600, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(mintCsrf("sid-1", "c", 600, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(peekCsrf("sid-1", "a"), ConsentChallengeStatus::NotFound);
    EXPECT_EQ(peekCsrf("sid-1", "b"), ConsentChallengeStatus::Ok);
    EXPECT_EQ(peekCsrf("sid-1", "c"), ConsentChallengeStatus::Ok);

    // TTL expiry boundary: valid at t + 600, expired at t + 601.
    clock->advanceSeconds(600);
    EXPECT_EQ(peekCsrf("sid-1", "b"), ConsentChallengeStatus::Ok);
    clock->advanceSeconds(1);
    EXPECT_EQ(peekCsrf("sid-1", "b"), ConsentChallengeStatus::NotFound);
    EXPECT_EQ(consumeCsrf("sid-1", "c"), ConsentChallengeStatus::NotFound);
}

TEST(MemoryConsentChallengeStoreTest, OrgContextOverwriteOneShotExpiryAndFifo)
{
    auto clock = std::make_shared<TestClock>(8000);
    MemoryConsentChallengeStore store(clock);

    auto mintOrg = [&](const std::string &sid, const std::string &state, int32_t orgId, int64_t ttl, size_t cap) {
        ConsentChallengeStatus st = ConsentChallengeStatus::NotFound;
        store.mintOrgContext(sid, state, orgId, ttl, cap, [&](ConsentChallengeStatus s) { st = s; });
        return st;
    };
    auto peekOrg = [&](const std::string &sid, const std::string &state) {
        std::pair<ConsentChallengeStatus, std::optional<int32_t>> out;
        store.peekOrgContext(sid, state, [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
            out = {s, o};
        });
        return out;
    };
    auto consumeOrg = [&](const std::string &sid, const std::string &state) {
        std::pair<ConsentChallengeStatus, std::optional<int32_t>> out;
        store.consumeOrgContext(sid, state, [&](ConsentChallengeStatus s, std::optional<int32_t> o) {
            out = {s, o};
        });
        return out;
    };

    // Overwrite same state keeps the latest org_id.
    EXPECT_EQ(mintOrg("sid-x", "state-1", 11, 600, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(mintOrg("sid-x", "state-1", 22, 600, 2), ConsentChallengeStatus::Ok);
    auto peeked = peekOrg("sid-x", "state-1");
    EXPECT_EQ(peeked.first, ConsentChallengeStatus::Ok);
    EXPECT_EQ(peeked.second, std::optional<int32_t>(22));

    auto consumed = consumeOrg("sid-x", "state-1");
    EXPECT_EQ(consumed.first, ConsentChallengeStatus::Ok);
    EXPECT_EQ(consumed.second, std::optional<int32_t>(22));
    EXPECT_EQ(consumeOrg("sid-x", "state-1").first, ConsentChallengeStatus::NotFound);

    // FIFO eviction with maxSlots=2 and TTL expiry.
    EXPECT_EQ(mintOrg("sid-x", "s1", 1, 60, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(mintOrg("sid-x", "s2", 2, 60, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(mintOrg("sid-x", "s3", 3, 60, 2), ConsentChallengeStatus::Ok);
    EXPECT_EQ(peekOrg("sid-x", "s1").first, ConsentChallengeStatus::NotFound);
    EXPECT_EQ(peekOrg("sid-x", "s2").second, std::optional<int32_t>(2));
    EXPECT_EQ(peekOrg("sid-x", "s3").second, std::optional<int32_t>(3));

    clock->advanceSeconds(61);
    EXPECT_EQ(consumeOrg("sid-x", "s2").first, ConsentChallengeStatus::NotFound);
    EXPECT_EQ(consumeOrg("sid-x", "s3").first, ConsentChallengeStatus::NotFound);
}

}  // namespace
