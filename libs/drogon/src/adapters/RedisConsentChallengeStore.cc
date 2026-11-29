#include <fulla/drogon/adapters/RedisConsentChallengeStore.h>

#include <drogon/drogon.h>

#include <chrono>
#include <utility>

namespace fulla::drogon::adapters
{

namespace
{

using Status = fulla::common::ports::ConsentChallengeStatus;

std::string makeCsrfKey(const std::string &sessionId)
{
    return "fulla:consent:csrf:" + sessionId;
}

std::string makeOrgKey(const std::string &sessionId)
{
    return "fulla:consent:org:" + sessionId;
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

RedisConsentChallengeStore::RedisConsentChallengeStore(
  ::drogon::nosql::RedisClientPtr redis,
  std::shared_ptr<fulla::common::ports::IClock> clock,
  double timeoutSeconds
)
    : redis_(std::move(redis)), clock_(std::move(clock)), timeoutSeconds_(timeoutSeconds)
{
}

int64_t RedisConsentChallengeStore::nowSeconds() const
{
    if (clock_)
    {
        return clock_->nowSeconds();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void RedisConsentChallengeStore::mintCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  int64_t ttlSeconds,
  std::size_t maxSlots,
  StatusCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (sessionId.empty() || nonce.empty() || ttlSeconds <= 0 || maxSlots == 0)
    {
        cb(Status::NotFound);
        return;
    }

    auto finish = makeBoundedCallback<StatusCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable); }
    );

    static constexpr const char *kScript =
      "local now = tonumber(ARGV[3]); "
      "local maxSlots = tonumber(ARGV[5]); "
      "local entries = redis.call('HGETALL', KEYS[1]); "
      "local live = {}; "
      "for i = 1, #entries, 2 do "
      "  local k = entries[i]; "
      "  local v = entries[i + 1]; "
      "  local sep = string.find(v, ':', 1, true); "
      "  local exp = sep and tonumber(string.sub(v, 1, sep - 1)) or 0; "
      "  local seq = sep and tonumber(string.sub(v, sep + 1)) or 0; "
      "  if not exp or now > exp then "
      "    redis.call('HDEL', KEYS[1], k); "
      "  elseif k ~= ARGV[1] then "
      "    table.insert(live, {k = k, exp = exp, seq = seq}); "
      "  end; "
      "end; "
      "table.sort(live, function(a, b) "
      "  if a.exp == b.exp then return a.seq < b.seq end; "
      "  return a.exp < b.exp; "
      "end); "
      "local idx = 1; "
      "while (#live - idx + 1) >= maxSlots do "
      "  redis.call('HDEL', KEYS[1], live[idx].k); "
      "  idx = idx + 1; "
      "end; "
      "redis.call('HSET', KEYS[1], ARGV[1], ARGV[2]); "
      "redis.call('EXPIRE', KEYS[1], tonumber(ARGV[4])); "
      "return 1";

    const int64_t now = nowSeconds();
    const int64_t exp = now + ttlSeconds;
    const uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed);
    const std::string redisKey = makeCsrfKey(sessionId);
    const std::string val = std::to_string(exp) + ":" + std::to_string(seq);
    const std::string nowStr = std::to_string(now);
    const std::string ttlStr = std::to_string(ttlSeconds);
    const std::string maxStr = std::to_string(maxSlots);

    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() == ::drogon::nosql::RedisResultType::kInteger &&
                  result.asInteger() == 1)
              {
                  finish(Status::Ok);
              }
              else
              {
                  finish(Status::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "EVAL %s 1 %s %s %s %s %s %s",
          kScript,
          redisKey.c_str(),
          nonce.c_str(),
          val.c_str(),
          nowStr.c_str(),
          ttlStr.c_str(),
          maxStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

void RedisConsentChallengeStore::peekCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  StatusCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (sessionId.empty() || nonce.empty())
    {
        cb(Status::NotFound);
        return;
    }

    auto finish = makeBoundedCallback<StatusCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable); }
    );

    static constexpr const char *kScript =
      "local v = redis.call('HGET', KEYS[1], ARGV[1]); "
      "if not v then return 0 end; "
      "local sep = string.find(v, ':', 1, true); "
      "local exp = sep and tonumber(string.sub(v, 1, sep - 1)) or 0; "
      "if not exp or tonumber(ARGV[2]) > exp then "
      "  redis.call('HDEL', KEYS[1], ARGV[1]); "
      "  return 0; "
      "end; "
      "return 1";

    const std::string redisKey = makeCsrfKey(sessionId);
    const std::string nowStr = std::to_string(nowSeconds());
    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() != ::drogon::nosql::RedisResultType::kInteger)
              {
                  finish(Status::Unavailable);
              }
              else
              {
                  finish(result.asInteger() == 1 ? Status::Ok : Status::NotFound);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "EVAL %s 1 %s %s %s",
          kScript,
          redisKey.c_str(),
          nonce.c_str(),
          nowStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

void RedisConsentChallengeStore::consumeCsrf(
  const std::string &sessionId,
  const std::string &nonce,
  StatusCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (sessionId.empty() || nonce.empty())
    {
        cb(Status::NotFound);
        return;
    }

    auto finish = makeBoundedCallback<StatusCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable); }
    );

    static constexpr const char *kScript =
      "local v = redis.call('HGET', KEYS[1], ARGV[1]); "
      "if not v then return 0 end; "
      "redis.call('HDEL', KEYS[1], ARGV[1]); "
      "local sep = string.find(v, ':', 1, true); "
      "local exp = sep and tonumber(string.sub(v, 1, sep - 1)) or 0; "
      "if not exp or tonumber(ARGV[2]) > exp then return 0 end; "
      "return 1";

    const std::string redisKey = makeCsrfKey(sessionId);
    const std::string nowStr = std::to_string(nowSeconds());
    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() != ::drogon::nosql::RedisResultType::kInteger)
              {
                  finish(Status::Unavailable);
              }
              else
              {
                  finish(result.asInteger() == 1 ? Status::Ok : Status::NotFound);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "EVAL %s 1 %s %s %s",
          kScript,
          redisKey.c_str(),
          nonce.c_str(),
          nowStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

void RedisConsentChallengeStore::mintOrgContext(
  const std::string &sessionId,
  const std::string &state,
  int32_t orgId,
  int64_t ttlSeconds,
  std::size_t maxSlots,
  StatusCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (sessionId.empty() || state.empty() || ttlSeconds <= 0 || maxSlots == 0)
    {
        cb(Status::NotFound);
        return;
    }

    auto finish = makeBoundedCallback<StatusCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable); }
    );

    static constexpr const char *kScript =
      "local now = tonumber(ARGV[3]); "
      "local maxSlots = tonumber(ARGV[5]); "
      "local entries = redis.call('HGETALL', KEYS[1]); "
      "local live = {}; "
      "for i = 1, #entries, 2 do "
      "  local k = entries[i]; "
      "  local v = entries[i + 1]; "
      "  local p1 = string.find(v, ':', 1, true); "
      "  local p2 = p1 and string.find(v, ':', p1 + 1, true) or nil; "
      "  local exp = (p1 and p2) and tonumber(string.sub(v, p1 + 1, p2 - 1)) or 0; "
      "  local seq = p2 and tonumber(string.sub(v, p2 + 1)) or 0; "
      "  if not exp or now > exp then "
      "    redis.call('HDEL', KEYS[1], k); "
      "  elseif k ~= ARGV[1] then "
      "    table.insert(live, {k = k, exp = exp, seq = seq}); "
      "  end; "
      "end; "
      "table.sort(live, function(a, b) "
      "  if a.exp == b.exp then return a.seq < b.seq end; "
      "  return a.exp < b.exp; "
      "end); "
      "local idx = 1; "
      "while (#live - idx + 1) >= maxSlots do "
      "  redis.call('HDEL', KEYS[1], live[idx].k); "
      "  idx = idx + 1; "
      "end; "
      "redis.call('HSET', KEYS[1], ARGV[1], ARGV[2]); "
      "redis.call('EXPIRE', KEYS[1], tonumber(ARGV[4])); "
      "return 1";

    const int64_t now = nowSeconds();
    const int64_t exp = now + ttlSeconds;
    const uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed);
    const std::string redisKey = makeOrgKey(sessionId);
    const std::string val =
      std::to_string(orgId) + ":" + std::to_string(exp) + ":" + std::to_string(seq);
    const std::string nowStr = std::to_string(now);
    const std::string ttlStr = std::to_string(ttlSeconds);
    const std::string maxStr = std::to_string(maxSlots);

    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() == ::drogon::nosql::RedisResultType::kInteger &&
                  result.asInteger() == 1)
              {
                  finish(Status::Ok);
              }
              else
              {
                  finish(Status::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "EVAL %s 1 %s %s %s %s %s %s",
          kScript,
          redisKey.c_str(),
          state.c_str(),
          val.c_str(),
          nowStr.c_str(),
          ttlStr.c_str(),
          maxStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

void RedisConsentChallengeStore::peekOrgContext(
  const std::string &sessionId,
  const std::string &state,
  OrgContextCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable, std::nullopt);
        return;
    }
    if (sessionId.empty() || state.empty())
    {
        cb(Status::NotFound, std::nullopt);
        return;
    }

    auto finish = makeBoundedCallback<OrgContextCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable, std::nullopt); }
    );

    static constexpr const char *kScript =
      "local v = redis.call('HGET', KEYS[1], ARGV[1]); "
      "if not v then return '' end; "
      "local p1 = string.find(v, ':', 1, true); "
      "local p2 = p1 and string.find(v, ':', p1 + 1, true) or nil; "
      "local exp = (p1 and p2) and tonumber(string.sub(v, p1 + 1, p2 - 1)) or 0; "
      "if not exp or tonumber(ARGV[2]) > exp then "
      "  redis.call('HDEL', KEYS[1], ARGV[1]); "
      "  return ''; "
      "end; "
      "return string.sub(v, 1, p1 - 1)";

    const std::string redisKey = makeOrgKey(sessionId);
    const std::string nowStr = std::to_string(nowSeconds());
    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(Status::Unavailable, std::nullopt);
                  return;
              }
              const std::string raw = result.asString();
              if (raw.empty())
              {
                  finish(Status::NotFound, std::nullopt);
                  return;
              }
              try
              {
                  finish(Status::Ok, static_cast<int32_t>(std::stoi(raw)));
              }
              catch (...)
              {
                  finish(Status::NotFound, std::nullopt);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(Status::Unavailable, std::nullopt);
          },
          "EVAL %s 1 %s %s %s",
          kScript,
          redisKey.c_str(),
          state.c_str(),
          nowStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable, std::nullopt);
    }
}

void RedisConsentChallengeStore::consumeOrgContext(
  const std::string &sessionId,
  const std::string &state,
  OrgContextCallback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable, std::nullopt);
        return;
    }
    if (sessionId.empty() || state.empty())
    {
        cb(Status::NotFound, std::nullopt);
        return;
    }

    auto finish = makeBoundedCallback<OrgContextCallback>(
      std::move(cb),
      timeoutSeconds_,
      [](const auto &fn) { fn(Status::Unavailable, std::nullopt); }
    );

    static constexpr const char *kScript =
      "local v = redis.call('HGET', KEYS[1], ARGV[1]); "
      "if not v then return '' end; "
      "redis.call('HDEL', KEYS[1], ARGV[1]); "
      "local p1 = string.find(v, ':', 1, true); "
      "local p2 = p1 and string.find(v, ':', p1 + 1, true) or nil; "
      "local exp = (p1 and p2) and tonumber(string.sub(v, p1 + 1, p2 - 1)) or 0; "
      "if not exp or tonumber(ARGV[2]) > exp then return '' end; "
      "return string.sub(v, 1, p1 - 1)";

    const std::string redisKey = makeOrgKey(sessionId);
    const std::string nowStr = std::to_string(nowSeconds());
    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(Status::Unavailable, std::nullopt);
                  return;
              }
              const std::string raw = result.asString();
              if (raw.empty())
              {
                  finish(Status::NotFound, std::nullopt);
                  return;
              }
              try
              {
                  finish(Status::Ok, static_cast<int32_t>(std::stoi(raw)));
              }
              catch (...)
              {
                  finish(Status::NotFound, std::nullopt);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(Status::Unavailable, std::nullopt);
          },
          "EVAL %s 1 %s %s %s",
          kScript,
          redisKey.c_str(),
          state.c_str(),
          nowStr.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable, std::nullopt);
    }
}

}  // namespace fulla::drogon::adapters
