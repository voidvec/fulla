// MemoryWebAuthnChallengeStore.h
//
// P2-4a: thread-safe in-memory implementation of IWebAuthnChallengeStore.

#pragma once

#include <fulla/common/ports/IClock.h>
#include <fulla/identity/IWebAuthnChallengeStore.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace fulla::identity
{

class MemoryWebAuthnChallengeStore : public IWebAuthnChallengeStore
{
  public:
    explicit MemoryWebAuthnChallengeStore(
      std::shared_ptr<fulla::common::ports::IClock> clock = nullptr
    );

    void store(const std::string &key,
               const std::string &challenge,
               int64_t ttlSeconds,
               Callback &&cb) override;

    void consume(const std::string &key,
                 const std::string &presentedChallenge,
                 Callback &&cb) override;

  private:
    struct Entry
    {
        std::string challenge;
        int64_t expiresAt = 0;
    };

    int64_t nowSeconds() const;

    std::shared_ptr<fulla::common::ports::IClock> clock_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> entries_;
};

}  // namespace fulla::identity
