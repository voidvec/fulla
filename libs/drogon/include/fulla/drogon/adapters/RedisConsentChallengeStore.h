#pragma once

// P2-4a: Redis-backed implementation of fulla::common::ports::IConsentChallengeStore.
// Stores CSRF nonces in "fulla:consent:csrf:<sessionId>" (HASH) and org-context
// bindings in "fulla:consent:org:<sessionId>" (HASH), enforcing bounded FIFO
// slot caps and per-entry expiry atomically via Lua scripts.

#include <fulla/common/ports/IClock.h>
#include <fulla/common/ports/IConsentChallengeStore.h>

#include <drogon/nosql/RedisClient.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace fulla::drogon::adapters
{

class RedisConsentChallengeStore : public fulla::common::ports::IConsentChallengeStore,
                                   public std::enable_shared_from_this<RedisConsentChallengeStore>
{
  public:
    RedisConsentChallengeStore(::drogon::nosql::RedisClientPtr redis,
                               std::shared_ptr<fulla::common::ports::IClock> clock = nullptr,
                               double timeoutSeconds = 5.0);

    void mintCsrf(const std::string &sessionId,
                  const std::string &nonce,
                  int64_t ttlSeconds,
                  std::size_t maxSlots,
                  StatusCallback &&cb) override;

    void peekCsrf(const std::string &sessionId,
                  const std::string &nonce,
                  StatusCallback &&cb) override;

    void consumeCsrf(const std::string &sessionId,
                     const std::string &nonce,
                     StatusCallback &&cb) override;

    void mintOrgContext(const std::string &sessionId,
                        const std::string &state,
                        int32_t orgId,
                        int64_t ttlSeconds,
                        std::size_t maxSlots,
                        StatusCallback &&cb) override;

    void peekOrgContext(const std::string &sessionId,
                        const std::string &state,
                        OrgContextCallback &&cb) override;

    void consumeOrgContext(const std::string &sessionId,
                           const std::string &state,
                           OrgContextCallback &&cb) override;

  private:
    int64_t nowSeconds() const;

    ::drogon::nosql::RedisClientPtr redis_;
    std::shared_ptr<fulla::common::ports::IClock> clock_;
    double timeoutSeconds_;
    std::atomic<uint64_t> seq_{0};
};

}  // namespace fulla::drogon::adapters
