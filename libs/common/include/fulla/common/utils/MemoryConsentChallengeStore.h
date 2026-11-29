// MemoryConsentChallengeStore.h
//
// P2-4a: thread-safe in-memory implementation of IConsentChallengeStore with
// per-session bounded FIFO slots and TTL enforcement.

#pragma once

#include <fulla/common/ports/IClock.h>
#include <fulla/common/ports/IConsentChallengeStore.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace fulla::common::utils
{

class MemoryConsentChallengeStore : public fulla::common::ports::IConsentChallengeStore
{
  public:
    explicit MemoryConsentChallengeStore(
      std::shared_ptr<fulla::common::ports::IClock> clock = nullptr
    );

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
    struct CsrfSlot
    {
        std::string nonce;
        int64_t expiresAt = 0;
    };

    struct OrgSlot
    {
        std::string state;
        int32_t orgId = 0;
        int64_t expiresAt = 0;
    };

    int64_t nowSeconds() const;

    std::shared_ptr<fulla::common::ports::IClock> clock_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::vector<CsrfSlot>> csrfSlots_;
    std::unordered_map<std::string, std::vector<OrgSlot>> orgSlots_;
};

}  // namespace fulla::common::utils
