#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fulla::common::crypto
{

inline constexpr std::string_view kEnvelopePrefix = "enc:v1:";

struct KeyRingEntry
{
    std::string kid;
    std::array<uint8_t, 32> key{};
};

/// Domain-layer port for authenticated field-level encryption (P3-8 C2).
class IDataEncryptor
{
  public:
    virtual ~IDataEncryptor() = default;

    /// Encrypts plaintext with mandatory AAD context binding.
    /// Returns std::nullopt on invalid input (e.g. empty AAD) or crypto failure.
    virtual std::optional<std::string> encrypt(
      std::string_view plaintext,
      std::string_view aad
    ) const = 0;

    /// Decrypts an envelope ciphertext with mandatory AAD verification.
    /// Fail-closed: returns std::nullopt on malformed envelope, unknown kid,
    /// AAD mismatch, or GCM tag verification failure.
    virtual std::optional<std::string> decrypt(
      std::string_view ciphertext,
      std::string_view aad
    ) const = 0;

    /// True if value carries the versioned envelope prefix ("enc:v1:").
    virtual bool isEncrypted(std::string_view value) const noexcept = 0;

    /// Extracts the key id (`<kid>`) from a well-formed envelope, or std::nullopt.
    virtual std::optional<std::string> keyIdOf(std::string_view value) const
    {
        if (!isEncrypted(value))
            return std::nullopt;
        const std::string_view rest = value.substr(kEnvelopePrefix.size());
        const size_t sep = rest.find(':');
        if (sep == std::string_view::npos || sep == 0)
            return std::nullopt;
        return std::string(rest.substr(0, sep));
    }
};

/// AES-256-GCM envelope encryptor with multi-key decryption ring.
/// Envelope wire format: enc:v1:<kid>:<base64url(nonce_12B || ciphertext || tag_16B)>
class AesGcmDataEncryptor final : public IDataEncryptor
{
  public:
    /// Construct from an active key id and a ring of 256-bit keys.
    /// Returns nullptr if activeKid is invalid/missing from the ring or any kid
    /// contains disallowed characters.
    static std::shared_ptr<AesGcmDataEncryptor> create(
      std::string activeKid,
      std::vector<KeyRingEntry> keyRing
    );

    /// Convenience factory parsing 64-character hex keys.
    static std::shared_ptr<AesGcmDataEncryptor> fromHexKeys(
      std::string activeKid,
      const std::map<std::string, std::string> &hexKeys
    );

    ~AesGcmDataEncryptor() override;

    std::optional<std::string> encrypt(
      std::string_view plaintext,
      std::string_view aad
    ) const override;

    std::optional<std::string> decrypt(
      std::string_view ciphertext,
      std::string_view aad
    ) const override;

    bool isEncrypted(std::string_view value) const noexcept override;

    const std::string &activeKeyId() const noexcept { return activeKid_; }

  private:
    AesGcmDataEncryptor(std::string activeKid, std::map<std::string, std::array<uint8_t, 32>> keys);

    std::string activeKid_;
    std::map<std::string, std::array<uint8_t, 32>> keys_;
};

/// Decodes a 64-character hex string into a 32-byte key.
std::optional<std::array<uint8_t, 32>> decodeHexKey32(std::string_view hex);

/// Computes a deterministic HMAC-SHA256 blind index for email lookup:
/// trims ASCII whitespace and lowercases ASCII characters before hashing.
/// Returns 64-character lowercase hex, or std::nullopt if normalized email is empty.
std::optional<std::string> computeEmailBlindIndex(
  const std::array<uint8_t, 32> &indexKey,
  std::string_view email
);

}  // namespace fulla::common::crypto
