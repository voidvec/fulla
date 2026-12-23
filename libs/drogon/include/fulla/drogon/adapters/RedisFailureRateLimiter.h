#pragma once

// P2-4a: Redis-backed sliding-window implementation of
// fulla::common::ports::IFailureRateLimiter. Uses Redis ZSET at
// "fulla:ratelimit:<key>" with atomic Lua pruning/counting. Fail-open (0s)
// on Redis errors or timeouts to avoid self-DoS if Redis briefly blips.

#include <fulla/common/ports/IClock.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>

#include <drogon/nosql/RedisClient.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace fulla::drogon::adapters
{

class RedisFailureRateLimiter : public fulla::common::ports::IFailureRateLimiter,
                                public std::enable_shared_from_this<RedisFailureRateLimiter>
{
  public:
    RedisFailureRateLimiter(
      ::drogon::nosql::RedisClientPtr redis,
      fulla::common::utils::RateLimiterConfig config =
        fulla::common::utils::RateLimiterConfig::defaults(),
      std::shared_ptr<fulla::common::ports::IClock> clock = nullptr,
      double timeoutSeconds = 2.0
    );

    void checkThrottled(const std::string &key, CheckCallback &&cb) override;
    void recordFailure(const std::string &key, DoneCallback &&cb) override;
    void recordSuccess(const std::string &key, DoneCallback &&cb) override;

  private:
    int64_t nowMs() const;

    ::drogon::nosql::RedisClientPtr redis_;
    fulla::common::utils::RateLimiterConfig config_;
    std::shared_ptr<fulla::common::ports::IClock> clock_;
    double timeoutSeconds_;
    std::atomic<uint64_t> seq_{0};
    // Per-instance unique token mixed into each ZSET member so two replicas
    // recording a failure in the same millisecond with the same local seq do
    // not collide on an identical member (ZADD would overwrite, undercounting).
    std::string instanceToken_;
    // #561: rate-limited warning timestamp when degrading to local RateLimiter::instance().
    std::atomic<int64_t> lastWarnMs_{0};
};

}  // namespace fulla::drogon::adapters
