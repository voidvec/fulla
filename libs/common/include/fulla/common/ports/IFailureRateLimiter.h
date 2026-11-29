// IFailureRateLimiter.h
//
// P2-4a: framework-agnostic async port for failure-counting rate limiters
// (F-018). Default implementation is MemoryFailureRateLimiter (libs/common);
// multi-replica deployments use RedisFailureRateLimiter (libs/drogon).

#pragma once

#include <chrono>
#include <functional>
#include <string>

namespace fulla::common::ports
{

class IFailureRateLimiter
{
  public:
    virtual ~IFailureRateLimiter() = default;

    using CheckCallback = std::function<void(std::chrono::seconds retryAfter)>;
    using DoneCallback = std::function<void()>;

    virtual void checkThrottled(const std::string &key, CheckCallback &&cb) = 0;
    virtual void recordFailure(const std::string &key, DoneCallback &&cb) = 0;
    virtual void recordSuccess(const std::string &key, DoneCallback &&cb) = 0;
};

}  // namespace fulla::common::ports
