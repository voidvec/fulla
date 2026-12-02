#pragma once

#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/oauth2/model/Client.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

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

  private:
    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto_;
    std::shared_ptr<IParStore> store_;
    int64_t ttlSeconds_;
};

}  // namespace fulla::oauth2::protocol
