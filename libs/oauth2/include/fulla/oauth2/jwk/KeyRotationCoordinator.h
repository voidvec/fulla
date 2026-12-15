#pragma once

#include <fulla/common/ports/ILogger.h>
#include <fulla/oauth2/jwk/IKeyRotationSource.h>
#include <fulla/oauth2/jwk/JwkManager.h>
#include <fulla/oauth2/jwk/KeyRotationPolicy.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace fulla::oauth2
{

struct KeyRotationCoordinatorConfig
{
    int64_t pollIntervalSeconds = kDefaultRotationPollIntervalSeconds;
    int64_t maxStaleSeconds = kDefaultRotationMaxStaleSeconds;
    int64_t jwksCacheMaxAgeSeconds = kDefaultJwksCacheMaxAgeRotationSeconds;
};

struct KeyRotationStatus
{
    bool initialized = false;
    bool signingSuspended = false;
    uint64_t currentGeneration = 0;
    int64_t lastSuccessEpoch = 0;
    uint64_t consecutiveFailures = 0;
    std::string lastError;
};

/**
 * @brief Framework-free Domain coordinator driving hot keyset rotation (P3-6 K1).
 *
 * Guarantees:
 *   - Initial fetch failure returns false (fail-closed startup).
 *   - Runtime refresh failures retain the last known good snapshot (never
 *     publish a partial keyset or fall back to an ephemeral key).
 *   - Monotonic generation check prevents stale snapshots from rolling back
 *     newer generations.
 *   - Exceeding maxStaleSeconds suspends new JWT signing while keeping
 *     verification and JWKS available; recovery automatically resumes signing.
 */
class KeyRotationCoordinator
{
  public:
    KeyRotationCoordinator(
      std::shared_ptr<JwkManager> jwkManager,
      std::shared_ptr<IKeyRotationSource> source,
      KeyRotationCoordinatorConfig config = {},
      fulla::common::ports::ILogger *logger = nullptr
    );

    /**
     * @brief Execute one refresh cycle against the configured source.
     * @param nowEpoch Current unix timestamp in seconds (injectable for tests).
     * @return true if the refresh succeeded (or snapshot unchanged at same generation);
     *         false on source/validation/parse error.
     */
    bool refreshOnce(int64_t nowEpoch);

    KeyRotationStatus status() const;

    const KeyRotationCoordinatorConfig &config() const { return config_; }

  private:
    void log(fulla::common::ports::LogLevel level, const std::string &message) const;

    std::shared_ptr<JwkManager> jwkManager_;
    std::shared_ptr<IKeyRotationSource> source_;
    KeyRotationCoordinatorConfig config_;
    fulla::common::ports::ILogger *logger_ = nullptr;

    mutable std::mutex mutex_;
    KeyRotationStatus status_;
};

}  // namespace fulla::oauth2
