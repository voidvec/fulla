#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/common/utils/EmailNormalizer.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace fulla::common::crypto
{
namespace
{

constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;

bool isValidKid(std::string_view kid)
{
    if (kid.empty() || kid.size() > 64)
        return false;
    for (unsigned char c : kid)
    {
        if (!std::isalnum(c) && c != '-' && c != '_' && c != '.')
            return false;
    }
    return true;
}

std::string toLowerHex(const uint8_t *data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i)
    {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

std::string base64UrlEncode(const uint8_t *data, size_t len)
{
    static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len)
    {
        uint32_t triple =
          (static_cast<uint32_t>(data[i]) << 16) |
          (static_cast<uint32_t>(data[i + 1]) << 8) |
          static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back(kTable[(triple >> 6) & 0x3F]);
        out.push_back(kTable[triple & 0x3F]);
        i += 3;
    }
    const size_t rem = len - i;
    if (rem == 1)
    {
        uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
    }
    else if (rem == 2)
    {
        uint32_t triple =
          (static_cast<uint32_t>(data[i]) << 16) |
          (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back(kTable[(triple >> 6) & 0x3F]);
    }
    return out;
}

int b64UrlCharValue(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '-')
        return 62;
    if (c == '_')
        return 63;
    return -1;
}

std::optional<std::vector<uint8_t>> base64UrlDecode(std::string_view input)
{
    if (input.empty() || (input.size() % 4) == 1)
        return std::nullopt;

    std::vector<uint8_t> out;
    out.reserve((input.size() / 4) * 3 + 2);

    size_t i = 0;
    while (i + 4 <= input.size())
    {
        int a = b64UrlCharValue(static_cast<unsigned char>(input[i]));
        int b = b64UrlCharValue(static_cast<unsigned char>(input[i + 1]));
        int c = b64UrlCharValue(static_cast<unsigned char>(input[i + 2]));
        int d = b64UrlCharValue(static_cast<unsigned char>(input[i + 3]));
        if (a < 0 || b < 0 || c < 0 || d < 0)
            return std::nullopt;
        uint32_t triple =
          (static_cast<uint32_t>(a) << 18) |
          (static_cast<uint32_t>(b) << 12) |
          (static_cast<uint32_t>(c) << 6) |
          static_cast<uint32_t>(d);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((triple >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(triple & 0xFF));
        i += 4;
    }

    const size_t rem = input.size() - i;
    if (rem == 2)
    {
        int a = b64UrlCharValue(static_cast<unsigned char>(input[i]));
        int b = b64UrlCharValue(static_cast<unsigned char>(input[i + 1]));
        if (a < 0 || b < 0 || (b & 0x0F) != 0)
            return std::nullopt;
        uint32_t triple = (static_cast<uint32_t>(a) << 18) | (static_cast<uint32_t>(b) << 12);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
    }
    else if (rem == 3)
    {
        int a = b64UrlCharValue(static_cast<unsigned char>(input[i]));
        int b = b64UrlCharValue(static_cast<unsigned char>(input[i + 1]));
        int c = b64UrlCharValue(static_cast<unsigned char>(input[i + 2]));
        if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0)
            return std::nullopt;
        uint32_t triple =
          (static_cast<uint32_t>(a) << 18) |
          (static_cast<uint32_t>(b) << 12) |
          (static_cast<uint32_t>(c) << 6);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((triple >> 8) & 0xFF));
    }
    return out;
}

struct EvpCipherCtxDeleter
{
    void operator()(EVP_CIPHER_CTX *ctx) const noexcept
    {
        if (ctx)
            EVP_CIPHER_CTX_free(ctx);
    }
};

using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;

}  // namespace

std::optional<std::array<uint8_t, 32>> decodeHexKey32(std::string_view hex)
{
    if (hex.size() != 64)
        return std::nullopt;
    std::array<uint8_t, 32> out{};
    auto hexNibble = [](unsigned char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < 32; ++i)
    {
        int hi = hexNibble(static_cast<unsigned char>(hex[i * 2]));
        int lo = hexNibble(static_cast<unsigned char>(hex[i * 2 + 1]));
        if (hi < 0 || lo < 0)
            return std::nullopt;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return out;
}

AesGcmDataEncryptor::AesGcmDataEncryptor(
  std::string activeKid,
  std::map<std::string, std::array<uint8_t, 32>> keys
)
  : activeKid_(std::move(activeKid)), keys_(std::move(keys))
{
}

AesGcmDataEncryptor::~AesGcmDataEncryptor()
{
    for (auto &[kid, key] : keys_)
    {
        OPENSSL_cleanse(key.data(), key.size());
    }
}

std::shared_ptr<AesGcmDataEncryptor> AesGcmDataEncryptor::create(
  std::string activeKid,
  std::vector<KeyRingEntry> keyRing
)
{
    if (!isValidKid(activeKid) || keyRing.empty())
        return nullptr;

    std::map<std::string, std::array<uint8_t, 32>> keys;
    for (auto &entry : keyRing)
    {
        if (!isValidKid(entry.kid))
        {
            for (auto &e : keyRing)
                OPENSSL_cleanse(e.key.data(), e.key.size());
            return nullptr;
        }
        keys[entry.kid] = entry.key;
        OPENSSL_cleanse(entry.key.data(), entry.key.size());
    }
    if (keys.find(activeKid) == keys.end())
        return nullptr;

    return std::shared_ptr<AesGcmDataEncryptor>(
      new AesGcmDataEncryptor(std::move(activeKid), std::move(keys))
    );
}

std::shared_ptr<AesGcmDataEncryptor> AesGcmDataEncryptor::fromHexKeys(
  std::string activeKid,
  const std::map<std::string, std::string> &hexKeys
)
{
    std::vector<KeyRingEntry> ring;
    ring.reserve(hexKeys.size());
    for (const auto &[kid, hex] : hexKeys)
    {
        auto decoded = decodeHexKey32(hex);
        if (!decoded.has_value())
        {
            for (auto &entry : ring)
                OPENSSL_cleanse(entry.key.data(), entry.key.size());
            return nullptr;
        }
        ring.push_back(KeyRingEntry{kid, *decoded});
    }
    return create(std::move(activeKid), std::move(ring));
}

bool AesGcmDataEncryptor::isEncrypted(std::string_view value) const noexcept
{
    return value.size() > kEnvelopePrefix.size() &&
           value.substr(0, kEnvelopePrefix.size()) == kEnvelopePrefix;
}

std::optional<std::string> AesGcmDataEncryptor::encrypt(
  std::string_view plaintext,
  std::string_view aad
) const
{
    if (aad.empty())
        return std::nullopt;

    const auto it = keys_.find(activeKid_);
    if (it == keys_.end())
        return std::nullopt;

    std::array<uint8_t, kNonceBytes> nonce{};
    if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1)
        return std::nullopt;

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx)
        return std::nullopt;

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
        return std::nullopt;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kNonceBytes), nullptr) != 1)
        return std::nullopt;
    if (EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, it->second.data(), nonce.data()) != 1)
        return std::nullopt;

    int outLen = 0;
    if (EVP_EncryptUpdate(
          ctx.get(),
          nullptr,
          &outLen,
          reinterpret_cast<const unsigned char *>(aad.data()),
          static_cast<int>(aad.size())
        ) != 1)
        return std::nullopt;

    std::vector<uint8_t> combined;
    combined.resize(kNonceBytes + plaintext.size() + kTagBytes);
    std::memcpy(combined.data(), nonce.data(), kNonceBytes);

    int ctLen = 0;
    if (!plaintext.empty())
    {
        if (EVP_EncryptUpdate(
              ctx.get(),
              combined.data() + kNonceBytes,
              &ctLen,
              reinterpret_cast<const unsigned char *>(plaintext.data()),
              static_cast<int>(plaintext.size())
            ) != 1)
            return std::nullopt;
    }

    int finalLen = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), combined.data() + kNonceBytes + ctLen, &finalLen) != 1)
        return std::nullopt;

    const size_t totalCtLen = static_cast<size_t>(ctLen + finalLen);
    if (EVP_CIPHER_CTX_ctrl(
          ctx.get(),
          EVP_CTRL_GCM_GET_TAG,
          static_cast<int>(kTagBytes),
          combined.data() + kNonceBytes + totalCtLen
        ) != 1)
        return std::nullopt;

    combined.resize(kNonceBytes + totalCtLen + kTagBytes);

    std::string envelope;
    envelope.reserve(kEnvelopePrefix.size() + activeKid_.size() + 1 + combined.size() * 2);
    envelope.append(kEnvelopePrefix);
    envelope.append(activeKid_);
    envelope.push_back(':');
    envelope.append(base64UrlEncode(combined.data(), combined.size()));
    return envelope;
}

std::optional<std::string> AesGcmDataEncryptor::decrypt(
  std::string_view ciphertext,
  std::string_view aad
) const
{
    if (aad.empty() || !isEncrypted(ciphertext))
        return std::nullopt;

    const std::string_view rest = ciphertext.substr(kEnvelopePrefix.size());
    const size_t sep = rest.find(':');
    if (sep == std::string_view::npos || sep == 0 || sep + 1 >= rest.size())
        return std::nullopt;

    const std::string kid(rest.substr(0, sep));
    const std::string_view payloadB64 = rest.substr(sep + 1);

    const auto it = keys_.find(kid);
    if (it == keys_.end())
        return std::nullopt;

    auto decoded = base64UrlDecode(payloadB64);
    if (!decoded.has_value() || decoded->size() < kNonceBytes + kTagBytes)
        return std::nullopt;

    const uint8_t *nonce = decoded->data();
    const size_t ctLen = decoded->size() - kNonceBytes - kTagBytes;
    const uint8_t *ct = decoded->data() + kNonceBytes;
    const uint8_t *tag = decoded->data() + kNonceBytes + ctLen;

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx)
        return std::nullopt;

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
        return std::nullopt;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kNonceBytes), nullptr) != 1)
        return std::nullopt;
    if (EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, it->second.data(), nonce) != 1)
        return std::nullopt;

    int outLen = 0;
    if (EVP_DecryptUpdate(
          ctx.get(),
          nullptr,
          &outLen,
          reinterpret_cast<const unsigned char *>(aad.data()),
          static_cast<int>(aad.size())
        ) != 1)
        return std::nullopt;

    std::string plaintext(ctLen, '\0');
    int ptLen = 0;
    if (ctLen > 0)
    {
        if (EVP_DecryptUpdate(
              ctx.get(),
              reinterpret_cast<unsigned char *>(plaintext.data()),
              &ptLen,
              ct,
              static_cast<int>(ctLen)
            ) != 1)
            return std::nullopt;
    }

    if (EVP_CIPHER_CTX_ctrl(
          ctx.get(),
          EVP_CTRL_GCM_SET_TAG,
          static_cast<int>(kTagBytes),
          const_cast<uint8_t *>(tag)
        ) != 1)
        return std::nullopt;

    int finalLen = 0;
    if (EVP_DecryptFinal_ex(
          ctx.get(),
          reinterpret_cast<unsigned char *>(plaintext.data()) + ptLen,
          &finalLen
        ) != 1)
    {
        if (!plaintext.empty())
            OPENSSL_cleanse(plaintext.data(), plaintext.size());
        return std::nullopt;
    }

    plaintext.resize(static_cast<size_t>(ptLen + finalLen));
    return plaintext;
}

std::optional<std::string> computeEmailBlindIndex(
  const std::array<uint8_t, 32> &indexKey,
  std::string_view email
)
{
    const std::string normalized = fulla::common::utils::normalizeEmail(std::string(email));
    if (normalized.empty())
        return std::nullopt;

    // Domain-separated HMAC input so an index key can never collide with other usages.
    const std::string domainInput = "fulla:email_blind_index:v1:" + normalized;

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestLen = 0;
    if (HMAC(
          EVP_sha256(),
          indexKey.data(),
          static_cast<int>(indexKey.size()),
          reinterpret_cast<const unsigned char *>(domainInput.data()),
          domainInput.size(),
          digest,
          &digestLen
        ) == nullptr ||
        digestLen != 32)
    {
        return std::nullopt;
    }

    return toLowerHex(digest, digestLen);
}

}  // namespace fulla::common::crypto
