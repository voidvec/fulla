#include <fulla/oauth2/jwk/KeyRotationCoordinator.h>

namespace fulla::oauth2
{

KeyRotationCoordinator::KeyRotationCoordinator(
  std::shared_ptr<JwkManager> jwkManager,
  std::shared_ptr<IKeyRotationSource> source,
  KeyRotationCoordinatorConfig config,
  fulla::common::ports::ILogger *logger
)
    : jwkManager_(std::move(jwkManager)),
      source_(std::move(source)),
      config_(config),
      logger_(logger)
{
    if (config_.pollIntervalSeconds <= 0)
        config_.pollIntervalSeconds = kDefaultRotationPollIntervalSeconds;
    if (config_.maxStaleSeconds <= 0)
        config_.maxStaleSeconds = kDefaultRotationMaxStaleSeconds;
    if (config_.jwksCacheMaxAgeSeconds < 0)
        config_.jwksCacheMaxAgeSeconds = kDefaultJwksCacheMaxAgeRotationSeconds;
}

void KeyRotationCoordinator::log(
  fulla::common::ports::LogLevel level,
  const std::string &message
) const
{
    if (logger_)
        logger_->log(level, message);
}

KeyRotationStatus KeyRotationCoordinator::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

bool KeyRotationCoordinator::refreshOnce(int64_t nowEpoch)
{
    std::lock_guard<std::mutex> lock(mutex_);

    auto recordFailure = [&](const std::string &err) {
        status_.consecutiveFailures++;
        status_.lastError = err;
        log(
          fulla::common::ports::LogLevel::Error,
          "KeyRotationCoordinator: refresh failed (#" +
            std::to_string(status_.consecutiveFailures) + "): " + err
        );
        if (status_.initialized && jwkManager_ &&
            (nowEpoch - status_.lastSuccessEpoch) > config_.maxStaleSeconds)
        {
            if (!status_.signingSuspended)
            {
                status_.signingSuspended = true;
                jwkManager_->setSigningSuspended(true);
                log(
                  fulla::common::ports::LogLevel::Error,
                  "KeyRotationCoordinator: snapshot exceeded max_stale_seconds (" +
                    std::to_string(config_.maxStaleSeconds) +
                    "s); suspending new JWT signing while keeping verification active"
                );
            }
        }
        return false;
    };

    if (!jwkManager_ || !source_)
        return recordFailure("JwkManager or IKeyRotationSource is null");

    std::string fetchErr;
    auto snapOpt = source_->fetchSnapshot(fetchErr);
    if (!snapOpt)
        return recordFailure(fetchErr.empty() ? "source returned empty snapshot" : fetchErr);

    const auto &snap = *snapOpt;
    if (status_.initialized && snap.generation > 0 && snap.generation < status_.currentGeneration)
    {
        return recordFailure(
          "rejected stale keyset generation " + std::to_string(snap.generation) + " < current " +
          std::to_string(status_.currentGeneration)
        );
    }

    // If same non-zero generation and already initialized, treat as healthy heartbeat
    // without re-parsing PEMs, and clear any stale suspension.
    if (status_.initialized && snap.generation > 0 && snap.generation == status_.currentGeneration)
    {
        status_.lastSuccessEpoch = nowEpoch;
        status_.consecutiveFailures = 0;
        status_.lastError.clear();
        if (status_.signingSuspended)
        {
            status_.signingSuspended = false;
            jwkManager_->setSigningSuspended(false);
            log(
              fulla::common::ports::LogLevel::Info,
              "KeyRotationCoordinator: source recovered; resumed JWT signing"
            );
        }
        return true;
    }

    // P0: If the active key is marked emergency_revoked with no successor,
    // suspend signing IMMEDIATELY (never wait maxStaleSeconds) and evict any
    // emergency-revoked keys from the published JWKS if non-revoked keys remain.
    bool activeEmergencyRevoked = false;
    std::vector<std::pair<std::string, std::string>> survivingKeys;
    for (const auto &k : snap.keys)
    {
        if (k.state == KeyLifecycleState::EmergencyRevoked)
        {
            if (k.kid == snap.activeKid)
                activeEmergencyRevoked = true;
            continue;
        }
        if (!k.kid.empty() && !k.pem.empty())
            survivingKeys.emplace_back(k.kid, k.pem);
    }
    if (activeEmergencyRevoked)
    {
        status_.consecutiveFailures++;
        status_.lastError =
          "Active key '" + snap.activeKid +
          "' is marked emergency_revoked with no successor; suspending signing immediately";
        if (!survivingKeys.empty())
        {
            // Keep non-revoked keys published for verification while dropping the revoked key.
            jwkManager_->replaceKeySet(survivingKeys, survivingKeys.front().first);
        }
        status_.signingSuspended = true;
        jwkManager_->setSigningSuspended(true);
        log(fulla::common::ports::LogLevel::Error, "KeyRotationCoordinator: " + status_.lastError);
        return false;
    }

    std::vector<std::pair<std::string, std::string>> pairs;
    std::string filterErr;
    if (!filterPublishableKeys(snap, pairs, filterErr))
        return recordFailure(filterErr);

    if (!jwkManager_->replaceKeySet(pairs, snap.activeKid))
        return recordFailure("JwkManager::replaceKeySet rejected candidate keyset");

    status_.initialized = true;
    status_.currentGeneration = snap.generation;
    status_.lastSuccessEpoch = nowEpoch;
    status_.consecutiveFailures = 0;
    status_.lastError.clear();
    if (status_.signingSuspended)
    {
        status_.signingSuspended = false;
        jwkManager_->setSigningSuspended(false);
        log(
          fulla::common::ports::LogLevel::Info,
          "KeyRotationCoordinator: resumed JWT signing after fresh keyset load"
        );
    }
    return true;
}

}  // namespace fulla::oauth2
