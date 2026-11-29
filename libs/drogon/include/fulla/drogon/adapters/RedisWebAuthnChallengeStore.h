#pragma once

// P2-4a: Redis-backed implementation of fulla::identity::IWebAuthnChallengeStore.
// Stores challenges at "fulla:webauthn:challenge:<key>" with TTL and performs
// atomic unconditional consume (GET + DEL + compare) via Lua EVAL.

#include <fulla/identity/IWebAuthnChallengeStore.h>

#include <drogon/nosql/RedisClient.h>

#include <memory>
#include <string>

namespace fulla::drogon::adapters
{

class RedisWebAuthnChallengeStore : public fulla::identity::IWebAuthnChallengeStore,
                                    public std::enable_shared_from_this<RedisWebAuthnChallengeStore>
{
  public:
    RedisWebAuthnChallengeStore(::drogon::nosql::RedisClientPtr redis,
                                double timeoutSeconds = 5.0);

    void store(const std::string &key,
               const std::string &challenge,
               int64_t ttlSeconds,
               Callback &&cb) override;

    void consume(const std::string &key,
                 const std::string &presentedChallenge,
                 Callback &&cb) override;

  private:
    ::drogon::nosql::RedisClientPtr redis_;
    double timeoutSeconds_;
};

}  // namespace fulla::drogon::adapters
