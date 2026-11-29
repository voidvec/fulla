#pragma once

// P2-3a: Redis-backed implementation of fulla::identity::ISessionStore.
// Stores each session record as JSON at "fulla:session:<sessionId>" with TTL
// and maintains a per-user secondary set at "fulla:user-sessions:<publicSub>".
//
// Bounded completion: disconnected RedisClient instances buffer commands
// instead of invoking error callbacks, so requests are guarded with an
// event-loop timeout when a loop is running.

#include <fulla/common/ports/IClock.h>
#include <fulla/identity/ISessionStore.h>

#include <drogon/nosql/RedisClient.h>

#include <memory>
#include <optional>
#include <string>

namespace fulla::drogon::adapters
{

class RedisSessionStore : public fulla::identity::ISessionStore,
                          public std::enable_shared_from_this<RedisSessionStore>
{
  public:
    RedisSessionStore(::drogon::nosql::RedisClientPtr redis,
                      std::shared_ptr<fulla::common::ports::IClock> clock,
                      double timeoutSeconds = 5.0);

    static std::string encodeRecord(const fulla::identity::SessionRecord &record);
    static std::optional<fulla::identity::SessionRecord> decodeRecord(const std::string &raw);

    void put(const fulla::identity::SessionRecord &record,
             int64_t ttlSeconds,
             StatusCallback &&cb) override;
    void get(const std::string &sessionId, FindCallback &&cb) override;
    void touch(const std::string &sessionId,
               int64_t lastSeenAt,
               int64_t newExpiresAt,
               StatusCallback &&cb) override;
    void listByUser(const std::string &publicSub, ListCallback &&cb) override;
    void revoke(const std::string &sessionId, StatusCallback &&cb) override;
    void revokeForUser(const std::string &publicSub,
                       const std::string &sessionId,
                       StatusCallback &&cb) override;
    void revokeAllForUser(const std::string &publicSub,
                          const std::string &exceptSessionId,
                          RevokeCountCallback &&cb) override;

  private:
    ::drogon::nosql::RedisClientPtr redis_;
    std::shared_ptr<fulla::common::ports::IClock> clock_;
    double timeoutSeconds_;
};

}  // namespace fulla::drogon::adapters
