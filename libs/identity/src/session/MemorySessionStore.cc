// MemorySessionStore.cc
//
// P2-3a: in-memory ISessionStore implementation with lazy expiry eviction and
// per-user secondary index. Invokes callbacks outside mutex_ lock.

#include <fulla/identity/MemorySessionStore.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace fulla::identity
{

namespace
{
constexpr int64_t kDefaultSessionTtlSeconds = 3600;
}

MemorySessionStore::MemorySessionStore(std::shared_ptr<fulla::common::ports::IClock> clock)
    : clock_(std::move(clock))
{
}

bool MemorySessionStore::isExpired(const SessionRecord &record, int64_t nowSeconds)
{
    return record.expiresAt > 0 && nowSeconds >= record.expiresAt;
}

void MemorySessionStore::eraseUnlocked(const std::string &sessionId)
{
    auto it = sessions_.find(sessionId);
    if (it == sessions_.end())
    {
        return;
    }
    const std::string owner = it->second.publicSub;
    sessions_.erase(it);
    auto idxIt = userIndex_.find(owner);
    if (idxIt != userIndex_.end())
    {
        idxIt->second.erase(sessionId);
        if (idxIt->second.empty())
        {
            userIndex_.erase(idxIt);
        }
    }
}

void MemorySessionStore::put(const SessionRecord &record, int64_t ttlSeconds, StatusCallback &&cb)
{
    if (record.sessionId.empty() || record.publicSub.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    const int64_t effectiveTtl = ttlSeconds > 0 ? ttlSeconds : kDefaultSessionTtlSeconds;

    SessionRecord normalized = record;
    if (normalized.createdAt <= 0)
    {
        normalized.createdAt = now;
    }
    if (normalized.lastSeenAt <= 0)
    {
        normalized.lastSeenAt = now;
    }
    if (normalized.expiresAt <= 0 && now > 0)
    {
        normalized.expiresAt = now + effectiveTtl;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        eraseUnlocked(normalized.sessionId);
        userIndex_[normalized.publicSub].insert(normalized.sessionId);
        sessions_[normalized.sessionId] = std::move(normalized);
    }
    cb(SessionStoreStatus::Ok);
}

void MemorySessionStore::get(const std::string &sessionId, FindCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound, std::nullopt);
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    std::optional<SessionRecord> found;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(sessionId);
        if (it != sessions_.end())
        {
            if (now > 0 && isExpired(it->second, now))
            {
                eraseUnlocked(sessionId);
            }
            else
            {
                found = it->second;
            }
        }
    }
    if (!found)
    {
        cb(SessionStoreStatus::NotFound, std::nullopt);
        return;
    }
    cb(SessionStoreStatus::Ok, std::move(found));
}

void MemorySessionStore::touch(const std::string &sessionId,
                               int64_t lastSeenAt,
                               int64_t newExpiresAt,
                               StatusCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    bool updated = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(sessionId);
        if (it != sessions_.end())
        {
            if (now > 0 && isExpired(it->second, now))
            {
                eraseUnlocked(sessionId);
            }
            else
            {
                it->second.lastSeenAt = lastSeenAt > 0 ? lastSeenAt : now;
                if (newExpiresAt > 0)
                {
                    it->second.expiresAt = newExpiresAt;
                }
                updated = true;
            }
        }
    }
    cb(updated ? SessionStoreStatus::Ok : SessionStoreStatus::NotFound);
}

void MemorySessionStore::listByUser(const std::string &publicSub, ListCallback &&cb)
{
    if (publicSub.empty())
    {
        cb(SessionStoreStatus::Ok, {});
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    std::vector<SessionRecord> results;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto idxIt = userIndex_.find(publicSub);
        if (idxIt != userIndex_.end())
        {
            std::vector<std::string> expiredIds;
            for (const auto &sid : idxIt->second)
            {
                auto sessIt = sessions_.find(sid);
                if (sessIt == sessions_.end())
                {
                    expiredIds.push_back(sid);
                    continue;
                }
                if (now > 0 && isExpired(sessIt->second, now))
                {
                    expiredIds.push_back(sid);
                    continue;
                }
                results.push_back(sessIt->second);
            }
            for (const auto &sid : expiredIds)
            {
                sessions_.erase(sid);
                idxIt->second.erase(sid);
            }
            if (idxIt->second.empty())
            {
                userIndex_.erase(idxIt);
            }
        }
    }
    std::sort(results.begin(), results.end(), [](const SessionRecord &a, const SessionRecord &b) {
        if (a.createdAt != b.createdAt)
        {
            return a.createdAt > b.createdAt;
        }
        return a.sessionId < b.sessionId;
    });
    cb(SessionStoreStatus::Ok, std::move(results));
}

void MemorySessionStore::revoke(const std::string &sessionId, StatusCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    bool existed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(sessionId);
        if (it != sessions_.end())
        {
            eraseUnlocked(sessionId);
            existed = true;
        }
    }
    cb(existed ? SessionStoreStatus::Ok : SessionStoreStatus::NotFound);
}

void MemorySessionStore::revokeForUser(const std::string &publicSub,
                                       const std::string &sessionId,
                                       StatusCallback &&cb)
{
    if (publicSub.empty() || sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    bool revoked = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(sessionId);
        if (it != sessions_.end())
        {
            if (now > 0 && isExpired(it->second, now))
            {
                eraseUnlocked(sessionId);
            }
            else if (it->second.publicSub == publicSub)
            {
                eraseUnlocked(sessionId);
                revoked = true;
            }
        }
    }
    cb(revoked ? SessionStoreStatus::Ok : SessionStoreStatus::NotFound);
}

void MemorySessionStore::revokeAllForUser(const std::string &publicSub,
                                          const std::string &exceptSessionId,
                                          RevokeCountCallback &&cb)
{
    if (publicSub.empty())
    {
        cb(SessionStoreStatus::Ok, 0);
        return;
    }
    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    size_t revokedCount = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto idxIt = userIndex_.find(publicSub);
        if (idxIt != userIndex_.end())
        {
            std::vector<std::string> sids(idxIt->second.begin(), idxIt->second.end());
            for (const auto &sid : sids)
            {
                if (!exceptSessionId.empty() && sid == exceptSessionId)
                {
                    continue;
                }
                auto sessIt = sessions_.find(sid);
                const bool live =
                  sessIt != sessions_.end() && !(now > 0 && isExpired(sessIt->second, now));
                if (live)
                {
                    ++revokedCount;
                }
                eraseUnlocked(sid);
            }
        }
    }
    cb(SessionStoreStatus::Ok, revokedCount);
}

}  // namespace fulla::identity
