#pragma once

#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/oauth2/model/Client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fulla::oauth2::protocol
{

inline constexpr const char *kParRequestUriPrefix = "urn:ietf:params:oauth:request_uri:";

struct ParRequest
{
    std::string clientId;
    std::string responseType;
    std::string redirectUri;
    std::string scope;
    std::string state;
    std::string codeChallenge;
    std::string codeChallengeMethod;
    std::string nonce;
    std::string prompt;
    std::string maxAge;
    std::string orgId;
    std::vector<std::string> resources;
    bool fromPar = false;
};

struct ParRecord
{
    std::string requestUri;
    ParRequest request;
    int64_t expiresAt = 0;
    bool consumed = false;
};

struct ParCreateResult
{
    bool ok = false;
    std::string requestUri;
    int64_t expiresIn = 0;
    std::string error;
    std::string errorDescription;
};

enum class ParConsumeStatus
{
    Ok,
    InvalidRequestUri,
    NotFound,
    ClientMismatch,
    Expired,
    AlreadyConsumed
};

struct ParConsumeResult
{
    ParConsumeStatus status = ParConsumeStatus::NotFound;
    std::optional<ParRequest> request;
};

class IParStore
{
  public:
    virtual ~IParStore() = default;
    virtual bool save(const ParRecord &record) = 0;
    virtual ParConsumeResult consume(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs
    ) = 0;
    virtual void purgeExpired(int64_t nowSecs) = 0;

    // N2 (P1) async interface for non-blocking Postgres/Redis adapters.
    // Default implementations delegate to the synchronous methods for in-memory stores.
    virtual void saveAsync(const ParRecord &record, std::function<void(bool)> &&cb)
    {
        if (cb)
            cb(save(record));
    }
    virtual void consumeAsync(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs,
      std::function<void(ParConsumeResult)> &&cb
    )
    {
        if (cb)
            cb(consume(requestUri, clientId, nowSecs));
    }
    virtual void purgeExpiredAsync(int64_t nowSecs)
    {
        purgeExpired(nowSecs);
    }
};

class MemoryParStore : public IParStore
{
  public:
    bool save(const ParRecord &record) override;
    ParConsumeResult consume(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs
    ) override;
    void purgeExpired(int64_t nowSecs) override;

  private:
    std::mutex mutex_;
    std::unordered_map<std::string, ParRecord> records_;
};

/**
 * @brief RFC 9126 Pushed Authorization Request (PAR) Domain service.
 */
class ParService
{
  public:
    ParService(
      std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
      std::shared_ptr<IParStore> store = nullptr,
      int64_t ttlSeconds = 60
    );

    ParCreateResult createRequest(
      const ParRequest &request,
      const fulla::oauth2::model::OAuth2Client &client,
      bool requirePkce,
      int64_t nowSecs
    );

    ParConsumeResult consumeRequest(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs
    );

    void createRequestAsync(
      const ParRequest &request,
      const fulla::oauth2::model::OAuth2Client &client,
      bool requirePkce,
      int64_t nowSecs,
      std::function<void(ParCreateResult)> &&cb
    );

    void consumeRequestAsync(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs,
      std::function<void(ParConsumeResult)> &&cb
    );

    void setAllowInsecureResourceUri(bool allow)
    {
        allowInsecureResourceUri_ = allow;
    }

  private:
    ParCreateResult validateAndBuildRecord(
      const ParRequest &request,
      const fulla::oauth2::model::OAuth2Client &client,
      bool requirePkce,
      int64_t nowSecs,
      ParRecord &outRecord
    ) const;

    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto_;
    std::shared_ptr<IParStore> store_;
    int64_t ttlSeconds_;
    bool allowInsecureResourceUri_ = false;
};

}  // namespace fulla::oauth2::protocol
