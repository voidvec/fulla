// MemorySessionStore.h
//
// P2-3a: thread-safe in-memory implementation of ISessionStore (default store
// when Redis session storage is not enabled). Zero Drogon dependencies.

#pragma once

#include <fulla/common/ports/IClock.h>
#include <fulla/identity/ISessionStore.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace fulla::identity
{

class MemorySessionStore : public ISessionStore
{
  public:
    explicit MemorySessionStore(std::shared_ptr<fulla::common::ports::IClock> clock);

    void put(const SessionRecord &record, int64_t ttlSeconds, StatusCallback &&cb) override;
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
    static bool isExpired(const SessionRecord &record, int64_t nowSeconds);
    void eraseUnlocked(const std::string &sessionId);

    std::shared_ptr<fulla::common::ports::IClock> clock_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, SessionRecord> sessions_;
    std::unordered_map<std::string, std::unordered_set<std::string>> userIndex_;
};

}  // namespace fulla::identity
