#pragma once

#include <fulla/oauth2/jwk/IKeyRotationSource.h>

#include <cstdint>
#include <string>

namespace fulla::oauth2
{

/**
 * @brief Hot-reloading keystore directory source (P3-6 K1).
 * Reads `<kid>.pem` files and the `active_kid` marker file from `dir`.
 * Computes a deterministic content fingerprint so unchanged directories keep
 * the same generation and any key/active_kid edit bumps generation monotonically.
 */
class FileKeystoreRotationSource : public IKeyRotationSource
{
  public:
    explicit FileKeystoreRotationSource(std::string keystoreDir);

    std::optional<KeySetSnapshot> fetchSnapshot(std::string &errorOut) override;

  private:
    std::string keystoreDir_;
    std::string lastDigest_;
    uint64_t generation_ = 0;
};

}  // namespace fulla::oauth2
