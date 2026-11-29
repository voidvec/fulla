#include <fulla/identity/MemoryWebAuthnChallengeStore.h>

#include <chrono>
#include <utility>

namespace fulla::identity
{

MemoryWebAuthnChallengeStore::MemoryWebAuthnChallengeStore(
  std::shared_ptr<fulla::common::ports::IClock> clock
)
    : clock_(std::move(clock))
{
}

int64_t MemoryWebAuthnChallengeStore::nowSeconds() const
{
    if (clock_)
    {
        return clock_->nowSeconds();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void MemoryWebAuthnChallengeStore::store(
  const std::string &key,
  const std::string &challenge,
  int64_t ttlSeconds,
  Callback &&cb
)
{
    if (key.empty() || challenge.empty() || ttlSeconds <= 0)
    {
        cb(ChallengeStoreStatus::InvalidOrExpired);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = nowSeconds();
        for (auto it = entries_.begin(); it != entries_.end();)
        {
            if (now > it->second.expiresAt)
            {
                it = entries_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        entries_[key] = Entry{challenge, now + ttlSeconds};
    }
    cb(ChallengeStoreStatus::Ok);
}

void MemoryWebAuthnChallengeStore::consume(
  const std::string &key,
  const std::string &presentedChallenge,
  Callback &&cb
)
{
    ChallengeStoreStatus status = ChallengeStoreStatus::InvalidOrExpired;
    if (!key.empty())
    {
        Entry entry;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = entries_.find(key);
            if (it != entries_.end())
            {
                entry = std::move(it->second);
                entries_.erase(it);  // unconditional erase (anti-oracle)
            }
        }
        if (!entry.challenge.empty() && !presentedChallenge.empty() &&
            nowSeconds() <= entry.expiresAt && entry.challenge == presentedChallenge)
        {
            status = ChallengeStoreStatus::Ok;
        }
    }
    cb(status);
}

}  // namespace fulla::identity
