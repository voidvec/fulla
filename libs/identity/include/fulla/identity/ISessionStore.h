// ISessionStore.h
//
// P2-3a: framework-agnostic port for externalizable browser SSO sessions.
// Default implementation is MemorySessionStore (libs/identity); multi-replica
// deployments use RedisSessionStore (libs/drogon).
//
// Convention: async-callback port matching IWebhookRepository /
// ISocialLoginStateStore; implementations must deliver exactly one callback per
// call, including on failure.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fulla::identity
{

enum class SessionStoreStatus
{
    Ok,
    NotFound,
    Unavailable
};

struct SessionRecord
{
    // Opaque store key; adapters must not assume it is the HTTP session id.
    std::string sessionId;
    // Internal numeric user id as string (matches Drogon session "userId").
    std::string userId;
    // Public UUID subject (matches Drogon session "sub" and OAuth2 userId attr).
    std::string publicSub;
    std::string amr;
    int64_t authTime = 0;
    int64_t createdAt = 0;
    int64_t lastSeenAt = 0;
    int64_t expiresAt = 0;
    std::string ipAddress;
    std::string userAgent;
    bool mfaPending = false;
    bool mustChangePassword = false;
};

class ISessionStore
{
  public:
    virtual ~ISessionStore() = default;

    using StatusCallback = std::function<void(SessionStoreStatus status)>;
    using FindCallback =
      std::function<void(SessionStoreStatus status, std::optional<SessionRecord> record)>;
    using ListCallback =
      std::function<void(SessionStoreStatus status, std::vector<SessionRecord> records)>;
    using RevokeCountCallback =
      std::function<void(SessionStoreStatus status, size_t revokedCount)>;

    virtual void put(const SessionRecord &record, int64_t ttlSeconds, StatusCallback &&cb) = 0;
    virtual void get(const std::string &sessionId, FindCallback &&cb) = 0;
    virtual void touch(const std::string &sessionId,
                       int64_t lastSeenAt,
                       int64_t newExpiresAt,
                       StatusCallback &&cb) = 0;
    virtual void listByUser(const std::string &publicSub, ListCallback &&cb) = 0;
    virtual void revoke(const std::string &sessionId, StatusCallback &&cb) = 0;
    virtual void revokeForUser(const std::string &publicSub,
                               const std::string &sessionId,
                               StatusCallback &&cb) = 0;
    virtual void revokeAllForUser(const std::string &publicSub,
                                  const std::string &exceptSessionId,
                                  RevokeCountCallback &&cb) = 0;
};

}  // namespace fulla::identity
