#include <fulla/common/testing/FakeClock.h>
#include <fulla/identity/MemoryWebAuthnChallengeStore.h>

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace
{

using fulla::common::testing::FakeClock;
using fulla::identity::ChallengeStoreStatus;
using fulla::identity::MemoryWebAuthnChallengeStore;

TEST(MemoryWebAuthnChallengeStoreTest, StoreAndConsumeHappyPathAndReplayRejected)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemoryWebAuthnChallengeStore store(clock);

    ChallengeStoreStatus status = ChallengeStoreStatus::InvalidOrExpired;
    store.store("reg:user-1", "chal-abc", 300, [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::Ok);

    status = ChallengeStoreStatus::InvalidOrExpired;
    store.consume("reg:user-1", "chal-abc", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::Ok);

    // One-shot: replay must fail.
    status = ChallengeStoreStatus::Ok;
    store.consume("reg:user-1", "chal-abc", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);
}

TEST(MemoryWebAuthnChallengeStoreTest, MismatchBurnsChallengeUnconditionally)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemoryWebAuthnChallengeStore store(clock);

    ChallengeStoreStatus status = ChallengeStoreStatus::InvalidOrExpired;
    store.store("auth:sid-1", "expected-chal", 300, [&](ChallengeStoreStatus st) { status = st; });
    ASSERT_EQ(status, ChallengeStoreStatus::Ok);

    // Wrong presented value must fail AND consume/burn the challenge.
    status = ChallengeStoreStatus::Ok;
    store.consume("auth:sid-1", "wrong-chal", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);

    // Subsequent attempt even with the right challenge must also fail.
    status = ChallengeStoreStatus::Ok;
    store.consume("auth:sid-1", "expected-chal", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);
}

TEST(MemoryWebAuthnChallengeStoreTest, TtlExpiryAndOverwrite)
{
    auto clock = std::make_shared<FakeClock>(2000);
    MemoryWebAuthnChallengeStore store(clock);

    ChallengeStoreStatus status = ChallengeStoreStatus::InvalidOrExpired;
    store.store("reg:user-2", "chal-1", 60, [&](ChallengeStoreStatus st) { status = st; });
    ASSERT_EQ(status, ChallengeStoreStatus::Ok);

    // Overwrite same key with newer challenge.
    store.store("reg:user-2", "chal-2", 60, [&](ChallengeStoreStatus st) { status = st; });
    ASSERT_EQ(status, ChallengeStoreStatus::Ok);

    // Boundary: still valid at t = 2060 (expiresAt == 2060, now <= expiresAt).
    clock->advanceSeconds(60);
    store.consume("reg:user-2", "chal-2", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::Ok);

    // Store another and advance past TTL -> InvalidOrExpired.
    store.store("reg:user-2", "chal-3", 60, [&](ChallengeStoreStatus st) { status = st; });
    ASSERT_EQ(status, ChallengeStoreStatus::Ok);
    clock->advanceSeconds(61);
    store.consume("reg:user-2", "chal-3", [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);
}

TEST(MemoryWebAuthnChallengeStoreTest, InvalidArgsReturnInvalidOrExpired)
{
    auto clock = std::make_shared<FakeClock>(1000);
    MemoryWebAuthnChallengeStore store(clock);

    ChallengeStoreStatus status = ChallengeStoreStatus::Ok;
    store.store("", "chal", 60, [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);

    status = ChallengeStoreStatus::Ok;
    store.store("reg:u", "", 60, [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);

    status = ChallengeStoreStatus::Ok;
    store.store("reg:u", "chal", 0, [&](ChallengeStoreStatus st) { status = st; });
    EXPECT_EQ(status, ChallengeStoreStatus::InvalidOrExpired);
}

}  // namespace
