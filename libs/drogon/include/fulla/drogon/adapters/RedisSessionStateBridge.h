#pragma once

// P2-4b: Redis-backed cross-replica synchronization bridge for Drogon HTTP
// session attributes ("userId", "sub", "auth_time", "amr", "mfa_pending",
// "must_change_password", "mfa_code_challenge", "mfa_code_challenge_method",
// "tracked_in_store", "session_store_id").
//
// When enabled via shared_state.backend="redis" (or shared_state.session /
// FULLA_SESSION_STATE_BACKEND), registered PreHandlingAdvice hydrates
// req->session() from Redis before controllers run, and PreSendingAdvice
// persists session mutations (or deletes snapshots on rotation/logout) after
// handlers complete. Default remains in-memory (bridge disabled).

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/Session.h>
#include <drogon/drogon_callbacks.h>
#include <drogon/nosql/RedisClient.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace fulla::drogon::adapters
{

struct SessionStateSnapshot
{
    std::optional<std::string> userId;
    std::optional<std::string> sub;
    std::optional<int64_t> authTime;
    std::optional<std::string> amr;
    std::optional<bool> mfaPending;
    std::optional<bool> mustChangePassword;
    std::optional<std::string> mfaCodeChallenge;
    std::optional<std::string> mfaCodeChallengeMethod;
    std::optional<bool> trackedInStore;
    std::optional<std::string> storeSessionId;

    bool isEmpty() const noexcept;
    bool operator==(const SessionStateSnapshot &other) const noexcept;

    static SessionStateSnapshot captureFromSession(::drogon::Session &session);
    static void clearAuthKeys(::drogon::Session &session);
    static void applyToSession(
      ::drogon::Session &session,
      const SessionStateSnapshot &snapshot
    );
    static std::string serialize(const SessionStateSnapshot &snapshot);
    static std::optional<SessionStateSnapshot> deserialize(const std::string &json);
};

class RedisSessionStateBridge : public std::enable_shared_from_this<RedisSessionStateBridge>
{
  public:
    using LoadCallback =
      std::function<void(bool ok, std::optional<SessionStateSnapshot> snapshot, std::string rawJson)>;
    using MutationCallback = std::function<void(bool ok)>;

    explicit RedisSessionStateBridge(
      ::drogon::nosql::RedisClientPtr redisClient,
      int64_t ttlSeconds = 3600,
      std::string sessionCookieKey = "JSESSIONID",
      std::string keyPrefix = "fulla:session:state:",
      double timeoutSeconds = 5.0
    );

    void hydrateRequest(
      const ::drogon::HttpRequestPtr &req,
      ::drogon::AdviceCallback &&acb,
      ::drogon::AdviceChainCallback &&accb
    );

    void persistResponse(
      const ::drogon::HttpRequestPtr &req,
      const ::drogon::HttpResponsePtr &resp
    );

    void loadSnapshot(const std::string &sessionId, LoadCallback &&cb);
    void saveSnapshot(
      const std::string &sessionId,
      const SessionStateSnapshot &snapshot,
      MutationCallback &&cb = {}
    );
    void deleteSnapshot(const std::string &sessionId, MutationCallback &&cb = {});
    void refreshTtl(const std::string &sessionId, MutationCallback &&cb = {});

    std::string keyFor(const std::string &sessionId) const;

  private:
    ::drogon::nosql::RedisClientPtr redisClient_;
    int64_t ttlSeconds_;
    std::string sessionCookieKey_;
    std::string keyPrefix_;
    double timeoutSeconds_;
};

}  // namespace fulla::drogon::adapters
