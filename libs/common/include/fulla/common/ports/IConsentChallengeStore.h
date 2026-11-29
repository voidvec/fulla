// IConsentChallengeStore.h
//
// P2-4a: framework-agnostic async port for bounded multi-slot consent CSRF
// nonces and org-context bindings. Replaces process-local Drogon session maps
// across multi-replica deployments when backed by RedisConsentChallengeStore.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace fulla::common::ports
{

enum class ConsentChallengeStatus
{
    Ok,
    NotFound,
    Unavailable
};

class IConsentChallengeStore
{
  public:
    virtual ~IConsentChallengeStore() = default;

    using StatusCallback = std::function<void(ConsentChallengeStatus status)>;
    using OrgContextCallback =
      std::function<void(ConsentChallengeStatus status, std::optional<int32_t> orgId)>;

    virtual void mintCsrf(const std::string &sessionId,
                          const std::string &nonce,
                          int64_t ttlSeconds,
                          std::size_t maxSlots,
                          StatusCallback &&cb) = 0;

    virtual void peekCsrf(const std::string &sessionId,
                          const std::string &nonce,
                          StatusCallback &&cb) = 0;

    virtual void consumeCsrf(const std::string &sessionId,
                             const std::string &nonce,
                             StatusCallback &&cb) = 0;

    virtual void mintOrgContext(const std::string &sessionId,
                                const std::string &state,
                                int32_t orgId,
                                int64_t ttlSeconds,
                                std::size_t maxSlots,
                                StatusCallback &&cb) = 0;

    virtual void peekOrgContext(const std::string &sessionId,
                                const std::string &state,
                                OrgContextCallback &&cb) = 0;

    virtual void consumeOrgContext(const std::string &sessionId,
                                   const std::string &state,
                                   OrgContextCallback &&cb) = 0;
};

}  // namespace fulla::common::ports
