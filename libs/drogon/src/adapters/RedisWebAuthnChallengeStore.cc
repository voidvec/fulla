#include <fulla/drogon/adapters/RedisWebAuthnChallengeStore.h>

#include <drogon/drogon.h>

#include <atomic>
#include <utility>

namespace fulla::drogon::adapters
{

namespace
{

using Status = fulla::identity::ChallengeStoreStatus;
using Callback = fulla::identity::IWebAuthnChallengeStore::Callback;

std::string makeKey(const std::string &key)
{
    return "fulla:webauthn:challenge:" + key;
}

Callback makeBoundedCallback(Callback &&cb, double timeoutSeconds)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto sharedCb = std::make_shared<Callback>(std::move(cb));
    auto finish = [done, sharedCb](Status status) {
        if (!done->exchange(true))
        {
            if (*sharedCb)
            {
                auto fn = std::move(*sharedCb);
                fn(status);
            }
        }
    };
    if (timeoutSeconds > 0.0)
    {
        if (auto *loop = ::drogon::app().getLoop())
        {
            loop->runAfter(timeoutSeconds, [finish]() { finish(Status::Unavailable); });
        }
    }
    return Callback(finish);
}

}  // namespace

RedisWebAuthnChallengeStore::RedisWebAuthnChallengeStore(
  ::drogon::nosql::RedisClientPtr redis,
  double timeoutSeconds
)
    : redis_(std::move(redis)), timeoutSeconds_(timeoutSeconds)
{
}

void RedisWebAuthnChallengeStore::store(
  const std::string &key,
  const std::string &challenge,
  int64_t ttlSeconds,
  Callback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (key.empty() || challenge.empty() || ttlSeconds <= 0)
    {
        cb(Status::InvalidOrExpired);
        return;
    }

    auto finish = makeBoundedCallback(std::move(cb), timeoutSeconds_);
    const std::string redisKey = makeKey(key);
    try
    {
        redis_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() == ::drogon::nosql::RedisResultType::kStatus &&
                  result.asString() == "OK")
              {
                  finish(Status::Ok);
              }
              else
              {
                  finish(Status::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "SET %s %s EX %lld",
          redisKey.c_str(),
          challenge.c_str(),
          static_cast<long long>(ttlSeconds)
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

void RedisWebAuthnChallengeStore::consume(
  const std::string &key,
  const std::string &presentedChallenge,
  Callback &&cb
)
{
    if (!redis_)
    {
        cb(Status::Unavailable);
        return;
    }
    if (key.empty() || presentedChallenge.empty())
    {
        cb(Status::InvalidOrExpired);
        return;
    }

    auto finish = makeBoundedCallback(std::move(cb), timeoutSeconds_);
    static constexpr const char *kScript =
      "local v = redis.call('GET', KEYS[1]); "
      "redis.call('DEL', KEYS[1]); "
      "if v and v == ARGV[1] then return 1 end; "
      "return 0";

    const std::string redisKey = makeKey(key);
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
                  finish(result.asInteger() == 1 ? Status::Ok : Status::InvalidOrExpired);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) { finish(Status::Unavailable); },
          "EVAL %s 1 %s %s",
          kScript,
          redisKey.c_str(),
          presentedChallenge.c_str()
        );
    }
    catch (const std::exception &)
    {
        finish(Status::Unavailable);
    }
}

}  // namespace fulla::drogon::adapters
