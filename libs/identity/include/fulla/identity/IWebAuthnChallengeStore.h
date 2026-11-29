// IWebAuthnChallengeStore.h
//
// P2-4a: framework-agnostic async port for WebAuthn registration and
// authentication challenges with one-shot unconditional consume semantics.

#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace fulla::identity
{

enum class ChallengeStoreStatus
{
    Ok,
    InvalidOrExpired,
    Unavailable
};

class IWebAuthnChallengeStore
{
  public:
    virtual ~IWebAuthnChallengeStore() = default;

    using Callback = std::function<void(ChallengeStoreStatus status)>;

    // Store or overwrite the active challenge for `key` (last-write-wins).
    virtual void store(const std::string &key,
                       const std::string &challenge,
                       int64_t ttlSeconds,
                       Callback &&cb) = 0;

    // Unconditionally erase `key` and invoke `cb(Ok)` iff a live entry
    // existed and matched `presentedChallenge`.
    virtual void consume(const std::string &key,
                         const std::string &presentedChallenge,
                         Callback &&cb) = 0;
};

}  // namespace fulla::identity
