// RedisSessionStoreIntegrationTest.cc
//
// P2-3a: live Redis integration tests for RedisSessionStore.
// Skips gracefully when Redis is unavailable (e.g., memory-only mode).

#include "../../contract/ContractFixtures.h"

#include <drogon/drogon_test.h>
#include <fulla/common/ports/IClock.h>
#include <fulla/drogon/adapters/RedisSessionStore.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{

class SystemTestClock : public fulla::common::ports::IClock
{
  public:
    int64_t nowSeconds() const override
    {
        return std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch())
          .count();
    }

    int64_t nowMilliseconds() const override
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::system_clock::now().time_since_epoch())
          .count();
    }
};

}  // namespace

DROGON_TEST(Integration_P2_SessionStore_RedisLifecycle)
{
    auto redis = fulla::test::contract::getRedisClientOrNull();
    if (!redis)
    {
        CHECK(true);
        return;
    }

    auto clock = std::make_shared<SystemTestClock>();
    auto store = std::make_shared<fulla::drogon::adapters::RedisSessionStore>(redis, clock, 5.0);

    const std::string suffix = fulla::test::contract::uniqueSuffix();
    const std::string sub = "sub_redis_" + suffix;
    const std::string sid1 = "sid1_" + suffix;
    const std::string sid2 = "sid2_" + suffix;
    const int64_t now = clock->nowSeconds();

    fulla::identity::SessionRecord r1;
    r1.sessionId = sid1;
    r1.userId = "101";
    r1.publicSub = sub;
    r1.amr = "pwd";
    r1.authTime = now;
    r1.createdAt = now;
    r1.lastSeenAt = now;
    r1.expiresAt = now + 300;
    r1.ipAddress = "127.0.0.1";
    r1.userAgent = "RedisTest/1";

    fulla::identity::SessionRecord r2 = r1;
    r2.sessionId = sid2;
    r2.lastSeenAt = now + 10;
    r2.userAgent = "RedisTest/2";

    auto put1 = fulla::test::contract::waitForValue<fulla::identity::SessionStoreStatus>(
      [&](auto cb) { store->put(r1, 300, std::move(cb)); });
    if (put1 == fulla::identity::SessionStoreStatus::Unavailable)
    {
        // Redis server not reachable in this environment; skip gracefully.
        CHECK(true);
        return;
    }
    REQUIRE(put1 == fulla::identity::SessionStoreStatus::Ok);

    auto put2 = fulla::test::contract::waitForValue<fulla::identity::SessionStoreStatus>(
      [&](auto cb) { store->put(r2, 300, std::move(cb)); });
    REQUIRE(put2 == fulla::identity::SessionStoreStatus::Ok);

    using GetResult = std::pair<fulla::identity::SessionStoreStatus,
                                std::optional<fulla::identity::SessionRecord>>;
    auto get1 = fulla::test::contract::waitForValue<GetResult>([&](auto cb) {
        store->get(sid1, [cb = std::move(cb)](auto s, auto rec) mutable {
            cb({s, std::move(rec)});
        });
    });
    REQUIRE(get1.first == fulla::identity::SessionStoreStatus::Ok);
    REQUIRE(get1.second.has_value());
    CHECK(get1.second->userAgent == "RedisTest/1");

    auto touch1 = fulla::test::contract::waitForValue<fulla::identity::SessionStoreStatus>(
      [&](auto cb) { store->touch(sid1, now + 20, now + 600, std::move(cb)); });
    CHECK(touch1 == fulla::identity::SessionStoreStatus::Ok);

    using ListResult = std::pair<fulla::identity::SessionStoreStatus,
                                 std::vector<fulla::identity::SessionRecord>>;
    auto listed = fulla::test::contract::waitForValue<ListResult>([&](auto cb) {
        store->listByUser(sub, [cb = std::move(cb)](auto s, auto recs) mutable {
            cb({s, std::move(recs)});
        });
    });
    REQUIRE(listed.first == fulla::identity::SessionStoreStatus::Ok);
    REQUIRE(listed.second.size() == 2u);
    CHECK(listed.second[0].sessionId == sid1);

    auto wrongOwnerRevoke = fulla::test::contract::waitForValue<fulla::identity::SessionStoreStatus>(
      [&](auto cb) { store->revokeForUser("other-sub", sid1, std::move(cb)); });
    CHECK(wrongOwnerRevoke == fulla::identity::SessionStoreStatus::NotFound);

    using RevokeAllResult = std::pair<fulla::identity::SessionStoreStatus, size_t>;
    auto revokeExcept = fulla::test::contract::waitForValue<RevokeAllResult>([&](auto cb) {
        store->revokeAllForUser(sub, sid1, [cb = std::move(cb)](auto s, size_t count) mutable {
            cb({s, count});
        });
    });
    CHECK(revokeExcept.first == fulla::identity::SessionStoreStatus::Ok);
    CHECK(revokeExcept.second == 1u);

    auto cleanup = fulla::test::contract::waitForValue<fulla::identity::SessionStoreStatus>(
      [&](auto cb) { store->revokeForUser(sub, sid1, std::move(cb)); });
    CHECK(cleanup == fulla::identity::SessionStoreStatus::Ok);
}
