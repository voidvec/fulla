// RedisSessionStoreTest.cc
//
// P2-3a: headless unit tests for RedisSessionStore serialization and null-client
// safety (no main() - provided by BackchannelLogoutNotifierTest.cc).

#include <fulla/common/testing/FakeClock.h>
#include <fulla/drogon/adapters/RedisSessionStore.h>

#include <gtest/gtest.h>

#include <drogon/nosql/RedisException.h>
#include <hiredis/hiredis.h>

#include <cstdarg>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{

using fulla::common::testing::FakeClock;
using fulla::drogon::adapters::RedisSessionStore;
using fulla::identity::SessionRecord;
using fulla::identity::SessionStoreStatus;

// Headless Redis double for the two governance fan-outs. RedisResult borrows a
// hiredis reply only for the duration of its synchronous result callback.
class GovernanceRedisClient : public ::drogon::nosql::RedisClient
{
  public:
    enum class Fault
    {
        Get,
        Delete
    };

    GovernanceRedisClient(std::vector<std::string> members,
                          SessionRecord successfulRecord,
                          std::string failedSessionId,
                          Fault fault)
        : members_(std::move(members)),
          successfulPayload_(RedisSessionStore::encodeRecord(successfulRecord)),
          failedKey_("fulla:session:" + std::move(failedSessionId)),
          fault_(fault)
    {
    }

    void execCommandAsync(
      ::drogon::nosql::RedisResultCallback &&resultCallback,
      ::drogon::nosql::RedisExceptionCallback &&exceptionCallback,
      std::string_view command,
      ...) noexcept override
    {
        va_list args;
        va_start(args, command);
        if (command == "SMEMBERS %s")
        {
            (void)va_arg(args, const char *);
            va_end(args);
            completeArray(std::move(resultCallback), members_);
            return;
        }
        if (command == "GET %s" || command == "DEL %s")
        {
            const char *key = va_arg(args, const char *);
            va_end(args);
            if (failedKey_ == key &&
                ((command == "GET %s" && fault_ == Fault::Get) ||
                 (command == "DEL %s" && fault_ == Fault::Delete)))
            {
                exceptionCallback(::drogon::nosql::RedisException(
                  ::drogon::nosql::RedisErrorCode::kConnectionBroken, "injected partial failure"));
                return;
            }
            if (command == "GET %s")
            {
                completeString(std::move(resultCallback), successfulPayload_);
            }
            else
            {
                completeInteger(std::move(resultCallback), 1);
            }
            return;
        }
        if (command == "SREM %s %s")
        {
            (void)va_arg(args, const char *);
            (void)va_arg(args, const char *);
            va_end(args);
            completeInteger(std::move(resultCallback), 1);
            return;
        }
        va_end(args);
        exceptionCallback(::drogon::nosql::RedisException(
          ::drogon::nosql::RedisErrorCode::kInternalError, "unexpected test command"));
    }

    std::shared_ptr<::drogon::nosql::RedisSubscriber> newSubscriber() noexcept override
    {
        return nullptr;
    }

    std::shared_ptr<::drogon::nosql::RedisTransaction> newTransaction() noexcept(false) override
    {
        throw ::drogon::nosql::RedisException(
          ::drogon::nosql::RedisErrorCode::kConnectionBroken, "unexpected test transaction");
    }

    void newTransactionAsync(
      const std::function<void(const std::shared_ptr<::drogon::nosql::RedisTransaction> &)>
        &callback) override
    {
        callback(nullptr);
    }

    void setTimeout(double) override
    {
    }

    void closeAll() override
    {
    }

  private:
    static void completeArray(::drogon::nosql::RedisResultCallback &&callback,
                              const std::vector<std::string> &values)
    {
        std::vector<redisReply> elements;
        std::vector<redisReply *> elementPointers;
        elements.reserve(values.size());
        elementPointers.reserve(values.size());
        for (const auto &value : values)
        {
            redisReply element{};
            element.type = REDIS_REPLY_STRING;
            element.len = value.size();
            element.str = const_cast<char *>(value.c_str());
            elements.push_back(element);
            elementPointers.push_back(&elements.back());
        }
        redisReply reply{};
        reply.type = REDIS_REPLY_ARRAY;
        reply.elements = elements.size();
        reply.element = elementPointers.data();
        ::drogon::nosql::RedisResult result(&reply);
        callback(result);
    }

    static void completeString(::drogon::nosql::RedisResultCallback &&callback,
                               const std::string &value)
    {
        redisReply reply{};
        reply.type = REDIS_REPLY_STRING;
        reply.len = value.size();
        reply.str = const_cast<char *>(value.c_str());
        ::drogon::nosql::RedisResult result(&reply);
        callback(result);
    }

    static void completeInteger(::drogon::nosql::RedisResultCallback &&callback, long long value)
    {
        redisReply reply{};
        reply.type = REDIS_REPLY_INTEGER;
        reply.integer = value;
        ::drogon::nosql::RedisResult result(&reply);
        callback(result);
    }

    std::vector<std::string> members_;
    std::string successfulPayload_;
    std::string failedKey_;
    Fault fault_;
};

SessionRecord governanceRecord(const std::string &sessionId)
{
    SessionRecord record;
    record.sessionId = sessionId;
    record.userId = "42";
    record.publicSub = "sub-1";
    record.createdAt = 1700000000;
    record.expiresAt = 1700003600;
    return record;
}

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

TEST(RedisSessionStoreTest, ListByUserReportsUnavailableWhenOneReadFails)
{
    auto redis = std::make_shared<GovernanceRedisClient>(
      std::vector<std::string>{"sid-good", "sid-bad"}, governanceRecord("sid-good"), "sid-bad",
      GovernanceRedisClient::Fault::Get);
    auto store = std::make_shared<RedisSessionStore>(redis, std::make_shared<FakeClock>(1000), 1.0);

    SessionStoreStatus status = SessionStoreStatus::Ok;
    std::vector<SessionRecord> records;
    store->listByUser("sub-1", [&](SessionStoreStatus s, std::vector<SessionRecord> out) {
        status = s;
        records = std::move(out);
    });

    EXPECT_EQ(status, SessionStoreStatus::Unavailable);
    ASSERT_EQ(records.size(), 1U);
    EXPECT_EQ(records.front().sessionId, "sid-good");
}

TEST(RedisSessionStoreTest, RevokeAllForUserReportsUnavailableWhenOneDeleteFails)
{
    auto redis = std::make_shared<GovernanceRedisClient>(
      std::vector<std::string>{"sid-good", "sid-bad"}, governanceRecord("sid-good"), "sid-bad",
      GovernanceRedisClient::Fault::Delete);
    auto store = std::make_shared<RedisSessionStore>(redis, std::make_shared<FakeClock>(1000), 1.0);

    SessionStoreStatus status = SessionStoreStatus::Ok;
    size_t count = 99;
    store->revokeAllForUser("sub-1", "", [&](SessionStoreStatus s, size_t deleted) {
        status = s;
        count = deleted;
    });

    EXPECT_EQ(status, SessionStoreStatus::Unavailable);
    EXPECT_EQ(count, 1U);
}

}  // namespace
