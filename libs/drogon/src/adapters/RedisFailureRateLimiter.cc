#include <fulla/drogon/adapters/RedisFailureRateLimiter.h>

#include <drogon/drogon.h>

#include <algorithm>
#include <chrono>
#include <utility>

namespace fulla::drogon::adapters
{

namespace
{

std::string makeKey(const std::string &key)
{
    return "fulla:ratelimit:" + key;
}

template <typename Callback, typename FallbackFn>
Callback makeBoundedCallback(Callback &&cb, double timeoutSeconds, FallbackFn &&fallbackFn)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto sharedCb = std::make_shared<Callback>(std::move(cb));
    auto finish = [done, sharedCb](auto &&...args) {
        if (!done->exchange(true))
        {
            if (*sharedCb)
            {
                auto fn = std::move(*sharedCb);
                fn(std::forward<decltype(args)>(args)...);
            }
        }
    };
    if (timeoutSeconds > 0.0)
    {
        if (auto *loop = ::drogon::app().getLoop())
        {
            loop->runAfter(timeoutSeconds, [finish, fallbackFn = std::forward<FallbackFn>(fallbackFn)]() {
                fallbackFn(finish);
            });
        }
    }
    return Callback(finish);
}

}  // namespace

RedisFailureRateLimiter::RedisFailureRateLimiter(
  ::drogon::nosql::RedisClientPtr redis,
  fulla::common::utils::RateLimiterConfig config,
  std::shared_ptr<fulla::common::ports::IClock> clock,
  double timeoutSeconds
)
    : redis_(std::move(redis)),
      config_(config),
      clock_(std::move(clock)),
      timeoutSeconds_(timeoutSeconds),
      instanceToken_(::drogon::utils::getUuid())
{
    fulla::common::utils::RateLimiter::instance().configure(config_);
}

int64_t RedisFailureRateLimiter::nowMs() const
{
    if (clock_)
    {
        return clock_->nowMilliseconds();
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void RedisFailureRateLimiter::checkThrottled(const std::string &key, CheckCallback &&cb)
{
    if (!redis_ || key.empty() || config_.windowSeconds.count() <= 0 || config_.maxFailures == 0)
    {
        cb(std::chrono::seconds(0));
        return;
    }

    auto warnAndLocalCheck = [key](const char *reason) {
        static std::atomic<int64_t> lastWarnMs{0};
        const int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
        int64_t prev = lastWarnMs.load(std::memory_order_relaxed);
        if (t - prev >= 30000 && lastWarnMs.compare_exchange_strong(prev, t))
        {
            LOG_WARN << "RedisFailureRateLimiter degraded to local fallback (" << reason << ")";
        }
        return fulla::common::utils::RateLimiter::instance().checkThrottled(key);
    };

    auto bounded = makeBoundedCallback<CheckCallback>(
      std::move(cb),
      timeoutSeconds_,
      [warnAndLocalCheck](const auto &finish) { finish(warnAndLocalCheck("timeout")); }
    );

    static constexpr const char *kScript =
      "local now = tonumber(ARGV[1]); "
      "local winMs = tonumber(ARGV[2]); "
      "local maxF = tonumber(ARGV[3]); "
      "redis.call('ZREMRANGEBYSCORE', KEYS[1], '-inf', now - winMs - 1); "
      "local count = redis.call('ZCARD', KEYS[1]); "
      "if count >= maxF then "
      "  local oldest = redis.call('ZRANGE', KEYS[1], 0, 0, 'WITHSCORES'); "
      "  if oldest[2] then "
      "    local elapsed = math.floor((now - tonumber(oldest[2])) / 1000); "
      "    local winSec = math.floor(winMs / 1000); "
      "    local rem = winSec - elapsed; "
      "    if rem > 0 then return rem end; "
      "  end; "
      "end; "
      "return 0";

    const int64_t now = nowMs();
    const int64_t winMs = config_.windowSeconds.count() * 1000;
    const std::string redisKey = makeKey(key);
    const std::string nowStr = std::to_string(now);
    const std::string winStr = std::to_string(winMs);
    const std::string maxStr = std::to_string(config_.maxFailures);

    try
    {
        redis_->execCommandAsync(
          [bounded, warnAndLocalCheck](const ::drogon::nosql::RedisResult &result) {
              if (result.type() == ::drogon::nosql::RedisResultType::kInteger)
              {
                  const int64_t sec = result.asInteger();
                  bounded(sec > 0 ? std::chrono::seconds(sec) : std::chrono::seconds(0));
              }
              else
              {
                  bounded(warnAndLocalCheck("unexpected reply type"));
              }
          },
          [bounded, warnAndLocalCheck](const ::drogon::nosql::RedisException &) {
              bounded(warnAndLocalCheck("redis error"));
          },
          "EVAL %s 1 %s %s %s %s",
          kScript,
          redisKey.c_str(),
          nowStr.c_str(),
          winStr.c_str(),
          maxStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        bounded(warnAndLocalCheck("exception"));
    }
}

void RedisFailureRateLimiter::recordFailure(const std::string &key, DoneCallback &&cb)
{
    if (!redis_ || key.empty() || config_.windowSeconds.count() <= 0)
    {
        if (cb)
        {
            cb();
        }
        return;
    }

    auto warnAndLocalRecord = [key](const char *reason) {
        static std::atomic<int64_t> lastWarnMs{0};
        const int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
        int64_t prev = lastWarnMs.load(std::memory_order_relaxed);
        if (t - prev >= 30000 && lastWarnMs.compare_exchange_strong(prev, t))
        {
            LOG_WARN << "RedisFailureRateLimiter degraded to local fallback (" << reason << ")";
        }
        fulla::common::utils::RateLimiter::instance().recordFailure(key);
    };

    auto bounded = makeBoundedCallback<DoneCallback>(
      std::move(cb),
      timeoutSeconds_,
      [warnAndLocalRecord](const auto &finish) {
          warnAndLocalRecord("recordFailure timeout");
          finish();
      }
    );

    static constexpr const char *kScript =
      "local now = tonumber(ARGV[1]); "
      "local winMs = tonumber(ARGV[2]); "
      "redis.call('ZREMRANGEBYSCORE', KEYS[1], '-inf', now - winMs - 1); "
      "redis.call('ZADD', KEYS[1], now, ARGV[3]); "
      "redis.call('PEXPIRE', KEYS[1], winMs); "
      "return 1";

    const int64_t now = nowMs();
    const int64_t winMs = config_.windowSeconds.count() * 1000;
    const uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed);
    const std::string redisKey = makeKey(key);
    const std::string nowStr = std::to_string(now);
    const std::string winStr = std::to_string(winMs);
    const std::string member = nowStr + "-" + std::to_string(seq) + "-" + instanceToken_;

    try
    {
        redis_->execCommandAsync(
          [bounded](const ::drogon::nosql::RedisResult &) { bounded(); },
          [bounded, warnAndLocalRecord](const ::drogon::nosql::RedisException &) {
              warnAndLocalRecord("recordFailure redis error");
              bounded();
          },
          "EVAL %s 1 %s %s %s %s",
          kScript,
          redisKey.c_str(),
          nowStr.c_str(),
          winStr.c_str(),
          member.c_str()
        );
    }
    catch (const std::exception &)
    {
        warnAndLocalRecord("recordFailure exception");
        bounded();
    }
}

void RedisFailureRateLimiter::recordSuccess(const std::string &key, DoneCallback &&cb)
{
    if (!redis_ || key.empty())
    {
        if (cb)
        {
            cb();
        }
        return;
    }

    fulla::common::utils::RateLimiter::instance().recordSuccess(key);

    auto bounded = makeBoundedCallback<DoneCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &finish) { finish(); }
    );

    const std::string redisKey = makeKey(key);
    try
    {
        redis_->execCommandAsync(
          [bounded](const ::drogon::nosql::RedisResult &) { bounded(); },
          [bounded](const ::drogon::nosql::RedisException &) { bounded(); },
          "DEL %s",
          redisKey.c_str()
        );
    }
    catch (const std::exception &)
    {
        bounded();
    }
}

}  // namespace fulla::drogon::adapters
