#pragma once

#include <fulla/oauth2/jwk/IKeyRotationSource.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fulla::oauth2
{

inline constexpr int64_t kDefaultJwksCacheMaxAgeStaticSeconds = 3600;
inline constexpr int64_t kDefaultJwksCacheMaxAgeRotationSeconds = 300;
inline constexpr int64_t kDefaultRotationClockSkewSeconds = 60;
inline constexpr int64_t kDefaultRotationPollIntervalSeconds = 60;
inline constexpr int64_t kDefaultRotationMaxStaleSeconds = 3600;

struct KeyRotationWindowConfig
{
    int64_t jwksCacheMaxAgeSeconds = kDefaultJwksCacheMaxAgeRotationSeconds;
    int64_t clockSkewSeconds = kDefaultRotationClockSkewSeconds;
    int64_t publishToActivateDelaySeconds = 360;
    int64_t maxJwtLifetimeSeconds = 3600;
    int64_t retireDelaySeconds = 3660;
};

struct WindowValidationResult
{
    bool ok = false;
    std::string error;
};

/**
 * @brief Enforce P3-6 rotation window invariants:
 *   1. publish_to_activate_delay >= jwks_cache_max_age + clock_skew
 *      (prevents downstream RS verification failures during JWKS cache TTL).
 *   2. retire_delay >= max_jwt_lifetime + clock_skew
 *      (keeps retiring public keys published until all issued JWTs expire).
 */
inline WindowValidationResult validateRotationWindows(const KeyRotationWindowConfig &cfg)
{
    if (cfg.jwksCacheMaxAgeSeconds < 0 || cfg.clockSkewSeconds < 0 ||
        cfg.publishToActivateDelaySeconds < 0 || cfg.maxJwtLifetimeSeconds <= 0 ||
        cfg.retireDelaySeconds < 0)
    {
        return {false, "Key rotation window parameters must be non-negative (maxJwtLifetime > 0)"};
    }
    const int64_t minPublishDelay = cfg.jwksCacheMaxAgeSeconds + cfg.clockSkewSeconds;
    if (cfg.publishToActivateDelaySeconds < minPublishDelay)
    {
        return {
          false,
          "publish_to_activate_delay (" + std::to_string(cfg.publishToActivateDelaySeconds) +
            "s) must be >= jwks_cache_max_age + clock_skew (" + std::to_string(minPublishDelay) +
            "s)"
        };
    }
    const int64_t minRetireDelay = cfg.maxJwtLifetimeSeconds + cfg.clockSkewSeconds;
    if (cfg.retireDelaySeconds < minRetireDelay)
    {
        return {
          false,
          "retire_delay (" + std::to_string(cfg.retireDelaySeconds) +
            "s) must be >= max_jwt_lifetime + clock_skew (" + std::to_string(minRetireDelay) + "s)"
        };
    }
    return {true, {}};
}

inline KeyLifecycleState parseKeyLifecycleState(const std::string &raw)
{
    if (raw == "active")
        return KeyLifecycleState::Active;
    if (raw == "retiring")
        return KeyLifecycleState::Retiring;
    if (raw == "emergency_revoked" || raw == "revoked")
        return KeyLifecycleState::EmergencyRevoked;
    return KeyLifecycleState::Published;
}

/**
 * @brief Filter out EmergencyRevoked keys and extract (kid, pem) pairs ready
 * for JwkManager::replaceKeySet. Fails if activeKid is missing or revoked.
 */
inline bool filterPublishableKeys(
  const KeySetSnapshot &snapshot,
  std::vector<std::pair<std::string, std::string>> &outPairs,
  std::string &errorOut
)
{
    outPairs.clear();
    if (snapshot.activeKid.empty())
    {
        errorOut = "Keyset snapshot has empty activeKid";
        return false;
    }
    bool foundActive = false;
    for (const auto &k : snapshot.keys)
    {
        if (k.state == KeyLifecycleState::EmergencyRevoked)
        {
            if (k.kid == snapshot.activeKid)
            {
                errorOut = "Active key '" + k.kid + "' is marked emergency_revoked";
                return false;
            }
            continue;
        }
        if (k.kid.empty() || k.pem.empty())
        {
            errorOut = "Keyset snapshot contains empty kid or PEM";
            return false;
        }
        if (k.kid == snapshot.activeKid)
            foundActive = true;
        outPairs.emplace_back(k.kid, k.pem);
    }
    if (!foundActive || outPairs.empty())
    {
        errorOut = "Active key '" + snapshot.activeKid + "' not present among publishable keys";
        return false;
    }
    return true;
}

}  // namespace fulla::oauth2
