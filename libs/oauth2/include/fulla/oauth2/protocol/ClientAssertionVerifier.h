#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace fulla::oauth2::protocol
{

inline constexpr const char *kJwtBearerClientAssertionType =
  "urn:ietf:params:oauth:client-assertion-type:jwt-bearer";

enum class ClientAssertionResult
{
    Ok,
    UnsupportedAssertionType,
    MalformedJwt,
    UnsupportedAlgorithm,
    MissingClientKeys,
    KeyNotFound,
    InvalidSignature,
    IssuerMismatch,
    SubjectMismatch,
    AudienceMismatch,
    Expired,
    LifetimeTooLong,
    NotYetValid,
    IssuedInFuture,
    MissingJti,
    JtiReplayed
};

const char *clientAssertionResultName(ClientAssertionResult result);

/**
 * @brief Port for single-use JTI replay protection (RFC 7523 section 3).
 */
class IJtiReplayCache
{
  public:
    virtual ~IJtiReplayCache() = default;

    /// Returns true if (clientId, jti) was NOT seen before and is now recorded
    /// until expiresAt; returns false on replay.
    virtual bool consume(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs
    ) = 0;

    // N2 (P1) async interface for non-blocking Redis/Postgres JTI replay stores.
    virtual void consumeAsync(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs,
      std::function<void(bool)> &&cb
    )
    {
        if (cb)
            cb(consume(clientId, jti, expiresAt, nowSecs));
    }
};

class MemoryJtiReplayCache : public IJtiReplayCache
{
  public:
    bool consume(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs
    ) override;

  private:
    std::mutex mutex_;
    std::unordered_map<std::string, int64_t> seen_;
};

/**
 * @brief RFC 7523 private_key_jwt client authentication verifier.
 *
 * Domain-layer, framework-free (OpenSSL + jsoncpp only). Supports RS256 and
 * ES256 client assertions signed by a key in the client's registered JWK Set.
 */
class ClientAssertionVerifier
{
  public:
    explicit ClientAssertionVerifier(std::shared_ptr<IJtiReplayCache> replayCache = nullptr);

    ClientAssertionResult verify(
      const std::string &assertionType,
      const std::string &assertion,
      const std::string &expectedClientId,
      const std::string &clientJwksJson,
      const std::vector<std::string> &allowedAudiences,
      int64_t nowSecs,
      int64_t maxLifetimeSecs = 300
    ) const;

    void verifyAsync(
      const std::string &assertionType,
      const std::string &assertion,
      const std::string &expectedClientId,
      const std::string &clientJwksJson,
      const std::vector<std::string> &allowedAudiences,
      int64_t nowSecs,
      std::function<void(ClientAssertionResult)> &&cb,
      int64_t maxLifetimeSecs = 300
    ) const;

  private:
    ClientAssertionResult verifyWithoutReplay(
      const std::string &assertionType,
      const std::string &assertion,
      const std::string &expectedClientId,
      const std::string &clientJwksJson,
      const std::vector<std::string> &allowedAudiences,
      int64_t nowSecs,
      int64_t maxLifetimeSecs,
      std::string &outJti,
      int64_t &outExp
    ) const;

    std::shared_ptr<IJtiReplayCache> replayCache_;
};

}  // namespace fulla::oauth2::protocol
