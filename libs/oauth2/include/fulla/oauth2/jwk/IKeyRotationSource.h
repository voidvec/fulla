#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fulla::oauth2
{

enum class KeyLifecycleState
{
    Published,
    Active,
    Retiring,
    EmergencyRevoked
};

struct RotationKeyMaterial
{
    std::string kid;
    std::string pem;
    KeyLifecycleState state = KeyLifecycleState::Published;
    int64_t createdAtEpoch = 0;
    int64_t stateChangedAtEpoch = 0;
};

struct KeySetSnapshot
{
    uint64_t generation = 0;
    std::string activeKid;
    std::vector<RotationKeyMaterial> keys;
    int64_t fetchedAtEpoch = 0;
};

/**
 * @brief Domain-layer port for fetching versioned RSA signing keysets for
 * automatic hot rotation (P3-6 K1/K2). Implementations live either in
 * libs/oauth2 (FileKeystoreRotationSource) or libs/drogon (VaultKvKeySource).
 */
class IKeyRotationSource
{
  public:
    virtual ~IKeyRotationSource() = default;

    /**
     * @brief Fetch the latest versioned keyset snapshot.
     * @param errorOut Populated with a diagnostic reason on failure.
     * @return Snapshot on success, std::nullopt on transient/permanent error.
     */
    virtual std::optional<KeySetSnapshot> fetchSnapshot(std::string &errorOut) = 0;
};

}  // namespace fulla::oauth2
