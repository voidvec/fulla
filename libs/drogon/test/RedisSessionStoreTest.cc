// RedisSessionStoreTest.cc
//
// P2-3a: headless unit tests for RedisSessionStore serialization and null-client
// safety (no main() - provided by BackchannelLogoutNotifierTest.cc).

#include <fulla/common/testing/FakeClock.h>
#include <fulla/drogon/adapters/RedisSessionStore.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace
{

using fulla::common::testing::FakeClock;
using fulla::drogon::adapters::RedisSessionStore;
using fulla::identity::SessionRecord;
using fulla::identity::SessionStoreStatus;

TEST(RedisSessionStoreTest, EncodeDecodeRoundTripAndRejectsCorruptJson)
{
    SessionRecord rec;
    rec.sessionId = "sid-redis-1";
    rec.userId = "42";
    rec.publicSub = "sub-uuid-42";
    rec.amr = "pwd mfa";
    rec.authTime = 1700000100;
    rec.createdAt = 1700000000;
    rec.lastSeenAt = 1700000200;
    rec.expiresAt = 1700003600;
    rec.ipAddress = "10.0.0.5";
    rec.userAgent = "Mozilla/5.0";
    rec.mfaPending = true;
    rec.mustChangePassword = false;

    const std::string encoded = RedisSessionStore::encodeRecord(rec);
    const auto decoded = RedisSessionStore::decodeRecord(encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->sessionId, rec.sessionId);
    EXPECT_EQ(decoded->userId, rec.userId);
    EXPECT_EQ(decoded->publicSub, rec.publicSub);
    EXPECT_EQ(decoded->amr, rec.amr);
    EXPECT_EQ(decoded->authTime, rec.authTime);
    EXPECT_EQ(decoded->createdAt, rec.createdAt);
    EXPECT_EQ(decoded->lastSeenAt, rec.lastSeenAt);
    EXPECT_EQ(decoded->expiresAt, rec.expiresAt);
    EXPECT_EQ(decoded->ipAddress, rec.ipAddress);
    EXPECT_EQ(decoded->userAgent, rec.userAgent);
    EXPECT_TRUE(decoded->mfaPending);
    EXPECT_FALSE(decoded->mustChangePassword);

    EXPECT_FALSE(RedisSessionStore::decodeRecord("not-json").has_value());
    EXPECT_FALSE(RedisSessionStore::decodeRecord("[]").has_value());
    EXPECT_FALSE(RedisSessionStore::decodeRecord("{\"public_sub\":\"only-sub\"}").has_value());
}

TEST(RedisSessionStoreTest, NullClientReturnsUnavailableWithoutEventLoop)
{
    auto clock = std::make_shared<FakeClock>(1000);
    auto store = std::make_shared<RedisSessionStore>(nullptr, clock, 1.0);

    SessionRecord rec;
    rec.sessionId = "sid-1";
    rec.publicSub = "sub-1";

    SessionStoreStatus sPut = SessionStoreStatus::Ok;
    store->put(rec, 60, [&](SessionStoreStatus s) { sPut = s; });
    EXPECT_EQ(sPut, SessionStoreStatus::Unavailable);

    SessionStoreStatus sGet = SessionStoreStatus::Ok;
    store->get("sid-1", [&](SessionStoreStatus s, std::optional<SessionRecord>) { sGet = s; });
    EXPECT_EQ(sGet, SessionStoreStatus::Unavailable);

    SessionStoreStatus sTouch = SessionStoreStatus::Ok;
    store->touch("sid-1", 1001, 2000, [&](SessionStoreStatus s) { sTouch = s; });
    EXPECT_EQ(sTouch, SessionStoreStatus::Unavailable);

    SessionStoreStatus sList = SessionStoreStatus::Ok;
    store->listByUser("sub-1", [&](SessionStoreStatus s, std::vector<SessionRecord>) { sList = s; });
    EXPECT_EQ(sList, SessionStoreStatus::Unavailable);

    SessionStoreStatus sRevoke = SessionStoreStatus::Ok;
    store->revoke("sid-1", [&](SessionStoreStatus s) { sRevoke = s; });
    EXPECT_EQ(sRevoke, SessionStoreStatus::Unavailable);

    SessionStoreStatus sRevokeUser = SessionStoreStatus::Ok;
    store->revokeForUser("sub-1", "sid-1", [&](SessionStoreStatus s) { sRevokeUser = s; });
    EXPECT_EQ(sRevokeUser, SessionStoreStatus::Unavailable);

    SessionStoreStatus sRevokeAll = SessionStoreStatus::Ok;
    store->revokeAllForUser("sub-1", "", [&](SessionStoreStatus s, size_t) { sRevokeAll = s; });
    EXPECT_EQ(sRevokeAll, SessionStoreStatus::Unavailable);
}

}  // namespace
