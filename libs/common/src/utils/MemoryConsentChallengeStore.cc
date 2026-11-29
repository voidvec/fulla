#include <fulla/common/utils/MemoryConsentChallengeStore.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <utility>

namespace fulla::common::utils
{

using fulla::common::ports::ConsentChallengeStatus;

MemoryConsentChallengeStore::MemoryConsentChallengeStore(
  std::shared_ptr<fulla::common::ports::IClock> clock
)
    : clock_(std::move(clock))
{
}

int64_t MemoryConsentChallengeStore::nowSeconds() const
{
    if (clock_)
    {
        return clock_->nowSeconds();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void MemoryConsentChallengeStore::mintCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  int64_t ttlSeconds,
  std::size_t maxSlots,
  StatusCallback &&cb
)
{
    if (sessionId.empty() || nonce.empty() || ttlSeconds <= 0 || maxSlots == 0)
    {
        cb(ConsentChallengeStatus::NotFound);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = nowSeconds();
        auto &slots = csrfSlots_[sessionId];
        slots.erase(
          std::remove_if(
            slots.begin(),
            slots.end(),
            [now](const CsrfSlot &slot) { return now > slot.expiresAt; }
          ),
          slots.end()
        );
        while (slots.size() >= maxSlots)
        {
            slots.erase(slots.begin());
        }
        slots.push_back(CsrfSlot{nonce, now + ttlSeconds});
    }
    cb(ConsentChallengeStatus::Ok);
}

void MemoryConsentChallengeStore::peekCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  StatusCallback &&cb
)
{
    ConsentChallengeStatus status = ConsentChallengeStatus::NotFound;
    if (!sessionId.empty() && !nonce.empty())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = csrfSlots_.find(sessionId);
        if (it != csrfSlots_.end())
        {
            const int64_t now = nowSeconds();
            for (const auto &slot : it->second)
            {
                if (slot.nonce == nonce && now <= slot.expiresAt)
                {
                    status = ConsentChallengeStatus::Ok;
                    break;
                }
            }
        }
    }
    cb(status);
}

void MemoryConsentChallengeStore::consumeCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  StatusCallback &&cb
)
{
    ConsentChallengeStatus status = ConsentChallengeStatus::NotFound;
    if (!sessionId.empty() && !nonce.empty())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = csrfSlots_.find(sessionId);
        if (it != csrfSlots_.end())
        {
            const int64_t now = nowSeconds();
            auto &slots = it->second;
            for (auto sit = slots.begin(); sit != slots.end(); ++sit)
            {
                if (sit->nonce == nonce && now <= sit->expiresAt)
                {
                    slots.erase(sit);
                    status = ConsentChallengeStatus::Ok;
                    break;
                }
            }
            if (slots.empty())
            {
                csrfSlots_.erase(it);
            }
        }
    }
    cb(status);
}

void MemoryConsentChallengeStore::mintOrgContext(
  const std::string &sessionId,
  const std::string &state,
  int32_t orgId,
  int64_t ttlSeconds,
  std::size_t maxSlots,
  StatusCallback &&cb
)
{
    if (sessionId.empty() || state.empty() || ttlSeconds <= 0 || maxSlots == 0)
    {
        cb(ConsentChallengeStatus::NotFound);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = nowSeconds();
        auto &slots = orgSlots_[sessionId];
        slots.erase(
          std::remove_if(
            slots.begin(),
            slots.end(),
            [now, &state](const OrgSlot &slot) {
                return now > slot.expiresAt || slot.state == state;
            }
          ),
          slots.end()
        );
        while (slots.size() >= maxSlots)
        {
            slots.erase(slots.begin());
        }
        slots.push_back(OrgSlot{state, orgId, now + ttlSeconds});
    }
    cb(ConsentChallengeStatus::Ok);
}

void MemoryConsentChallengeStore::peekOrgContext(
  const std::string &sessionId,
  const std::string &state,
  OrgContextCallback &&cb
)
{
    ConsentChallengeStatus status = ConsentChallengeStatus::NotFound;
    std::optional<int32_t> orgId;
    if (!sessionId.empty() && !state.empty())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = orgSlots_.find(sessionId);
        if (it != orgSlots_.end())
        {
            const int64_t now = nowSeconds();
            for (const auto &slot : it->second)
            {
                if (slot.state == state && now <= slot.expiresAt)
                {
                    status = ConsentChallengeStatus::Ok;
                    orgId = slot.orgId;
                    break;
                }
            }
        }
    }
    cb(status, orgId);
}

void MemoryConsentChallengeStore::consumeOrgContext(
  const std::string &sessionId,
  const std::string &state,
  OrgContextCallback &&cb
)
{
    ConsentChallengeStatus status = ConsentChallengeStatus::NotFound;
    std::optional<int32_t> orgId;
    if (!sessionId.empty() && !state.empty())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = orgSlots_.find(sessionId);
        if (it != orgSlots_.end())
        {
            const int64_t now = nowSeconds();
            auto &slots = it->second;
            for (auto sit = slots.begin(); sit != slots.end(); ++sit)
            {
                if (sit->state == state && now <= sit->expiresAt)
                {
                    orgId = sit->orgId;
                    slots.erase(sit);
                    status = ConsentChallengeStatus::Ok;
                    break;
                }
            }
            if (slots.empty())
            {
                orgSlots_.erase(it);
            }
        }
    }
    cb(status, orgId);
}

}  // namespace fulla::common::utils
