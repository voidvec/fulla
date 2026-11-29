// MemoryFailureRateLimiter.h
//
// P2-4a: thread-safe in-memory implementation of IFailureRateLimiter using
// RateLimiterConfig and optional IClock for deterministic unit tests.

#pragma once

#include <fulla/common/ports/IClock.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace fulla::common::utils
{

class MemoryFailureRateLimiter : public fulla::common::ports::IFailureRateLimiter
{
  public:
    MemoryFailureRateLimiter(
      RateLimiterConfig config = RateLimiterConfig::defaults(),
      std::shared_ptr<fulla::common::ports::IClock> clock = nullptr
    )
        : config_(config), clock_(std::move(clock))
    {
    }

    void checkThrottled(const std::string &key, CheckCallback &&cb) override
    {
        std::chrono::seconds remaining(0);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const int64_t nowMs = currentMs();
            const bool inserted = (buckets_.find(key) == buckets_.end());
            auto &bucket = buckets_[key];
            purgeOldLocked(bucket, nowMs);
            if (inserted && buckets_.size() > config_.maxBuckets)
            {
                sweepLocked(nowMs);
            }
            auto it = buckets_.find(key);
            if (it != buckets_.end() && !it->second.empty() &&
                it->second.size() >= config_.maxFailures)
            {
                const int64_t oldestMs = it->second.front();
                const int64_t elapsedSec = (nowMs - oldestMs) / 1000;
                const int64_t rem = config_.windowSeconds.count() - elapsedSec;
                if (rem > 0)
                {
                    remaining = std::chrono::seconds(rem);
                }
            }
        }
        cb(remaining);
    }

    void recordFailure(const std::string &key, DoneCallback &&cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const int64_t nowMs = currentMs();
            auto &bucket = buckets_[key];
            purgeOldLocked(bucket, nowMs);
            bucket.push_back(nowMs);
            if (buckets_.size() > config_.maxBuckets)
            {
                sweepLocked(nowMs);
            }
        }
        if (cb)
        {
            cb();
        }
    }

    void recordSuccess(const std::string &key, DoneCallback &&cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            buckets_.erase(key);
        }
        if (cb)
        {
            cb();
        }
    }

    void reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        buckets_.clear();
    }

  private:
    int64_t currentMs() const
    {
        if (clock_)
        {
            return clock_->nowMilliseconds();
        }
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now().time_since_epoch())
          .count();
    }

    void purgeOldLocked(std::deque<int64_t> &bucket, int64_t nowMs) const
    {
        const int64_t windowMs = config_.windowSeconds.count() * 1000;
        const int64_t cutoffMs = nowMs - windowMs;
        while (!bucket.empty() && bucket.front() < cutoffMs)
        {
            bucket.pop_front();
        }
    }

    void sweepLocked(int64_t nowMs)
    {
        for (auto it = buckets_.begin(); it != buckets_.end();)
        {
            purgeOldLocked(it->second, nowMs);
            if (it->second.empty())
            {
                it = buckets_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        while (buckets_.size() > config_.maxBuckets)
        {
            auto victim = buckets_.end();
            int64_t victimLast = (std::numeric_limits<int64_t>::max)();
            for (auto it = buckets_.begin(); it != buckets_.end(); ++it)
            {
                if (!it->second.empty() && it->second.back() < victimLast)
                {
                    victimLast = it->second.back();
                    victim = it;
                }
            }
            if (victim == buckets_.end())
            {
                break;
            }
            buckets_.erase(victim);
        }
    }

    RateLimiterConfig config_;
    std::shared_ptr<fulla::common::ports::IClock> clock_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::deque<int64_t>> buckets_;
};

}  // namespace fulla::common::utils
