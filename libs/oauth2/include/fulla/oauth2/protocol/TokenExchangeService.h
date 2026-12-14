#pragma once

#include <fulla/common/ports/IAuditSink.h>
#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/oauth2/model/Dto.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>
#include <fulla/oauth2/repository/IDelegationPolicyRepository.h>
#include <fulla/oauth2/repository/ITokenRepository.h>
#include <json/json.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace fulla::oauth2::protocol
{

struct TokenExchangeRequest
{
    fulla::oauth2::model::OAuth2Client actorClient;
    std::string subjectToken;
    std::string subjectTokenType;
    std::optional<std::string> requestedTokenType;
    std::optional<std::string> resource;
    std::optional<std::string> audience;
    std::optional<std::string> scope;
    std::optional<std::string> actorToken;
    std::optional<std::string> actorTokenType;
};

/**
 * @brief Framework-free Domain service implementing RFC 8693 Token Exchange
 * (v1.8.0 P3-4 D1/D2: internal AT-only exchange with explicit fail-closed
 * delegation policies).
 */
class TokenExchangeService : public std::enable_shared_from_this<TokenExchangeService>
{
  public:
    using TokenExchangeCallback = std::function<void(const Json::Value &body, int httpStatus)>;

    TokenExchangeService(
      std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokens,
      std::shared_ptr<fulla::oauth2::repository::IDelegationPolicyRepository> policies,
      std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
      std::shared_ptr<fulla::common::ports::IAuditSink> auditSink,
      int64_t accessTokenTtlSeconds,
      int64_t exchangeMaxTtlSeconds,
      std::string issuer,
      bool allowInsecureResourceUri = false,
      bool emitActorClaim = false
    );

    void setExchangeMaxTtlSeconds(int64_t seconds)
    {
        exchangeMaxTtlSeconds_ = seconds > 0 ? seconds : kDefaultExchangeMaxTtlSeconds;
    }

    void setAllowInsecureResourceUri(bool allow)
    {
        allowInsecureResourceUri_ = allow;
    }

    void setEmitActorClaim(bool emit)
    {
        emitActorClaim_ = emit;
    }

    void exchange(const TokenExchangeRequest &request, TokenExchangeCallback &&cb);

  private:
    void emitAudit(
      const std::string &eventType,
      const std::string &status,
      const std::string &actorClientId,
      const std::string &subjectUserId,
      const std::string &details
    ) const;

    std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokens_;
    std::shared_ptr<fulla::oauth2::repository::IDelegationPolicyRepository> policies_;
    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto_;
    std::shared_ptr<fulla::common::ports::IAuditSink> auditSink_;
    int64_t accessTokenTtlSeconds_ = 3600;
    int64_t exchangeMaxTtlSeconds_ = kDefaultExchangeMaxTtlSeconds;
    std::string issuer_;
    bool allowInsecureResourceUri_ = false;
    bool emitActorClaim_ = false;
};

}  // namespace fulla::oauth2::protocol
