// MemorySessionStoreTest.cc
//
// P2-3a: unit tests for fulla::identity::MemorySessionStore.

#include <fulla/common/testing/FakeClock.h>
#include <fulla/identity/MemorySessionStore.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace
{

using fulla::common::testing::FakeClock;
using fulla::identity::MemorySessionStore;
using fulla::identity::SessionRecord;
using fulla::identity::SessionStoreStatus;

SessionRecord makeRecord(const std::string &sid,
                         const std::string &sub,
                         int64_t createdAt,
                         int64_t lastSeenAt,
                         int64_t expiresAt)
{
    SessionRecord rec;
    rec.sessionId = sid;
    rec.userId = "1";
    rec.publicSub = sub;
    rec.amr = "pwd";
    rec.authTime = createdAt;
    rec.createdAt = createdAt;
    rec.lastSeenAt = lastSeenAt;
    rec.expiresAt = expiresAt;
    rec.ipAddress = "127.0.0.1";
    rec.userAgent = "UnitTestAgent/1.0";
    return rec;
}

TEST(MemorySessionStoreTest, PutAndGetRoundTrip)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    SessionRecord input = makeRecord("sid-1", "sub-alice", 1000, 1000, 2000);
    input.mfaPending = false;
    input.mustChangePassword = true;

    SessionStoreStatus putStatus = SessionStoreStatus::Unavailable;
    store.put(input, 1000, [&](SessionStoreStatus s) { putStatus = s; });
    ASSERT_EQ(putStatus, SessionStoreStatus::Ok);

    SessionStoreStatus getStatus = SessionStoreStatus::Unavailable;
    std::optional<SessionRecord> fetched;
    store.get("sid-1", [&](SessionStoreStatus s, std::optional<SessionRecord> rec) {
        getStatus = s;
        fetched = std::move(rec);
    });
    ASSERT_EQ(getStatus, SessionStoreStatus::Ok);
    ASSERT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->sessionId, "sid-1");
    EXPECT_EQ(fetched->publicSub, "sub-alice");
    EXPECT_EQ(fetched->amr, "pwd");
    EXPECT_TRUE(fetched->mustChangePassword);
    EXPECT_FALSE(fetched->mfaPending);
}

TEST(MemorySessionStoreTest, ExpiredSessionIsEvictedOnGetAndList)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    store.put(makeRecord("sid-exp", "sub-alice", 1000, 1000, 1500), 500, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-live", "sub-alice", 1000, 1000, 3000), 2000, [](SessionStoreStatus) {});

    clock->setSeconds(1500);

    SessionStoreStatus getStatus = SessionStoreStatus::Unavailable;
    std::optional<SessionRecord> fetched;
    store.get("sid-exp", [&](SessionStoreStatus s, std::optional<SessionRecord> rec) {
        getStatus = s;
        fetched = std::move(rec);
    });
    EXPECT_EQ(getStatus, SessionStoreStatus::NotFound);
    EXPECT_FALSE(fetched.has_value());

    std::vector<SessionRecord> listed;
    store.listByUser("sub-alice", [&](SessionStoreStatus s, std::vector<SessionRecord> recs) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        listed = std::move(recs);
    });
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0].sessionId, "sid-live");
}

TEST(MemorySessionStoreTest, TouchExtendsExpiryAndUpdatesLastSeen)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    store.put(makeRecord("sid-t", "sub-alice", 1000, 1000, 1500), 500, [](SessionStoreStatus) {});

    clock->setSeconds(1400);
    SessionStoreStatus touchStatus = SessionStoreStatus::Unavailable;
    store.touch("sid-t", 1400, 2400, [&](SessionStoreStatus s) { touchStatus = s; });
    EXPECT_EQ(touchStatus, SessionStoreStatus::Ok);

    clock->setSeconds(1600);
    SessionStoreStatus getStatus = SessionStoreStatus::Unavailable;
    std::optional<SessionRecord> fetched;
    store.get("sid-t", [&](SessionStoreStatus s, std::optional<SessionRecord> rec) {
        getStatus = s;
        fetched = std::move(rec);
    });
    ASSERT_EQ(getStatus, SessionStoreStatus::Ok);
    ASSERT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->lastSeenAt, 1400);
    EXPECT_EQ(fetched->expiresAt, 2400);
}

TEST(MemorySessionStoreTest, ListByUserIsolatesUsersAndSortsNewestFirst)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    store.put(makeRecord("sid-a1", "sub-alice", 1000, 1100, 5000), 4000, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-b1", "sub-bob", 1000, 1300, 5000), 4000, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-a2", "sub-alice", 1050, 1250, 5000), 4000, [](SessionStoreStatus) {});

    std::vector<SessionRecord> aliceSessions;
    store.listByUser("sub-alice", [&](SessionStoreStatus s, std::vector<SessionRecord> recs) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        aliceSessions = std::move(recs);
    });
    ASSERT_EQ(aliceSessions.size(), 2u);
    EXPECT_EQ(aliceSessions[0].sessionId, "sid-a2");
    EXPECT_EQ(aliceSessions[1].sessionId, "sid-a1");
}

TEST(MemorySessionStoreTest, RevokeForUserEnforcesOwnership)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    store.put(makeRecord("sid-a", "sub-alice", 1000, 1000, 5000), 4000, [](SessionStoreStatus) {});

    SessionStoreStatus bobRevoke = SessionStoreStatus::Unavailable;
    store.revokeForUser("sub-bob", "sid-a", [&](SessionStoreStatus s) { bobRevoke = s; });
    EXPECT_EQ(bobRevoke, SessionStoreStatus::NotFound);

    SessionStoreStatus getAfterBob = SessionStoreStatus::Unavailable;
    store.get("sid-a", [&](SessionStoreStatus s, std::optional<SessionRecord>) { getAfterBob = s; });
    EXPECT_EQ(getAfterBob, SessionStoreStatus::Ok);

    SessionStoreStatus aliceRevoke = SessionStoreStatus::Unavailable;
    store.revokeForUser("sub-alice", "sid-a", [&](SessionStoreStatus s) { aliceRevoke = s; });
    EXPECT_EQ(aliceRevoke, SessionStoreStatus::Ok);

    SessionStoreStatus getAfterAlice = SessionStoreStatus::Unavailable;
    store.get("sid-a", [&](SessionStoreStatus s, std::optional<SessionRecord>) { getAfterAlice = s; });
    EXPECT_EQ(getAfterAlice, SessionStoreStatus::NotFound);
}

TEST(MemorySessionStoreTest, RevokeAllForUserHonorsExceptSessionId)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemorySessionStore store(clock);

    store.put(makeRecord("sid-1", "sub-alice", 1000, 1000, 5000), 4000, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-2", "sub-alice", 1010, 1010, 5000), 4000, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-3", "sub-alice", 1020, 1020, 5000), 4000, [](SessionStoreStatus) {});
    store.put(makeRecord("sid-other", "sub-bob", 1020, 1020, 5000), 4000, [](SessionStoreStatus) {});

    size_t revokedCount = 0;
    store.revokeAllForUser("sub-alice", "sid-2", [&](SessionStoreStatus s, size_t count) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        revokedCount = count;
    });
    EXPECT_EQ(revokedCount, 2u);

    std::vector<SessionRecord> remaining;
    store.listByUser("sub-alice", [&](SessionStoreStatus s, std::vector<SessionRecord> recs) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        remaining = std::move(recs);
    });
    ASSERT_EQ(remaining.size(), 1u);
    EXPECT_EQ(remaining[0].sessionId, "sid-2");

    std::vector<SessionRecord> bobRemaining;
    store.listByUser("sub-bob", [&](SessionStoreStatus s, std::vector<SessionRecord> recs) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        bobRemaining = std::move(recs);
    });
    EXPECT_EQ(bobRemaining.size(), 1u);

    size_t revokedAll = 0;
    store.revokeAllForUser("sub-alice", "", [&](SessionStoreStatus s, size_t count) {
        ASSERT_EQ(s, SessionStoreStatus::Ok);
        revokedAll = count;
    });
    EXPECT_EQ(revokedAll, 1u);
}

}  // namespace
