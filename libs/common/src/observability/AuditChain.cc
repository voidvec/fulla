#include <fulla/common/observability/AuditChain.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>

#include <memory>
#include <vector>

namespace fulla::common::observability
{
namespace
{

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

void appendLengthPrefixed(std::string &buf, std::string_view field)
{
    buf.append(std::to_string(field.size()));
    buf.push_back(':');
    buf.append(field);
    buf.push_back('|');
}

std::string canonicalCheckpointPayload(const AuditChainCheckpoint &cp)
{
    std::string buf;
    buf.reserve(256);
    appendLengthPrefixed(buf, "fulla-audit-checkpoint-v1");
    appendLengthPrefixed(buf, cp.streamId);
    appendLengthPrefixed(buf, std::to_string(cp.upToSequence));
    appendLengthPrefixed(buf, cp.headHash);
    appendLengthPrefixed(buf, cp.createdAtIso);
    appendLengthPrefixed(buf, cp.keyId);
    return buf;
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

struct BioDeleter
{
    void operator()(BIO *b) const noexcept
    {
        if (b)
            BIO_free(b);
    }
};

struct EvpPkeyDeleter
{
    void operator()(EVP_PKEY *k) const noexcept
    {
        if (k)
            EVP_PKEY_free(k);
    }
};

struct EvpMdCtxDeleter
{
    void operator()(EVP_MD_CTX *c) const noexcept
    {
        if (c)
            EVP_MD_CTX_free(c);
    }
};

}  // namespace

std::string computeAuditEventHash(const AuditChainEntry &entry)
{
    std::string canonical;
    canonical.reserve(512);
    appendLengthPrefixed(canonical, "fulla-audit-chain-v1");
    appendLengthPrefixed(canonical, entry.streamId);
    appendLengthPrefixed(canonical, std::to_string(entry.sequence));
    appendLengthPrefixed(canonical, entry.eventId);
    appendLengthPrefixed(canonical, entry.timestampIso);
    appendLengthPrefixed(canonical, entry.actorId);
    appendLengthPrefixed(canonical, entry.action);
    appendLengthPrefixed(canonical, entry.targetType);
    appendLengthPrefixed(canonical, entry.targetId);
    appendLengthPrefixed(canonical, entry.outcome);
    appendLengthPrefixed(canonical, entry.detailsCanonicalJson);
    appendLengthPrefixed(canonical, entry.prevHash);

    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(
      reinterpret_cast<const unsigned char *>(canonical.data()),
      canonical.size(),
      digest
    );
    return toLowerHex(digest, SHA256_DIGEST_LENGTH);
}

AuditChainEntry appendToAuditChain(
  std::string streamId,
  uint64_t prevSequence,
  std::string prevHash,
  AuditChainEntry draft
)
{
    draft.streamId = std::move(streamId);
    draft.sequence = prevSequence + 1;
    // Only sequence 1 (prevSequence == 0) may default an empty prevHash to genesis.
    if (prevSequence == 0 && prevHash.empty())
        draft.prevHash = std::string(kAuditChainGenesisHash);
    else
        draft.prevHash = std::move(prevHash);
    draft.eventHash = computeAuditEventHash(draft);
    return draft;
}

AuditChainVerificationResult verifyAuditChainLinkage(
  const std::vector<AuditChainEntry> &entries
)
{
    return verifyAuditChain(entries, std::nullopt, {});
}

AuditChainVerificationResult verifyAuditChain(
  const std::vector<AuditChainEntry> &entries,
  const std::optional<AuditChainCheckpoint> &anchor,
  std::string_view rsaPublicKeyPem
)
{
    AuditChainVerificationResult result;
    if (anchor.has_value())
    {
        // Fail closed: an unverified/forged checkpoint must never be trusted.
        if (rsaPublicKeyPem.empty() || !verifyAuditCheckpointSignature(*anchor, rsaPublicKeyPem))
        {
            result.ok = false;
            result.reason = "checkpoint signature verification failed or public key missing";
            return result;
        }
    }
    if (entries.empty())
    {
        if (anchor.has_value() && anchor->upToSequence > 0)
        {
            result.ok = false;
            result.reason = "chain is empty but checkpoint expects sequence " +
                            std::to_string(anchor->upToSequence);
            return result;
        }
        result.ok = true;
        result.verifiedCount = 0;
        return result;
    }

    const std::string &streamId = entries.front().streamId;
    if (streamId.empty())
    {
        result.ok = false;
        result.failedIndex = 0;
        result.reason = "stream_id must not be empty";
        return result;
    }

    std::string expectedPrevHash = kAuditChainGenesisHash;
    uint64_t expectedSeq = 1;

    for (size_t i = 0; i < entries.size(); ++i)
    {
        const auto &e = entries[i];
        if (e.streamId != streamId)
        {
            result.ok = false;
            result.failedIndex = i;
            result.reason = "cross-stream mixing detected at index " + std::to_string(i);
            return result;
        }
        if (e.sequence != expectedSeq)
        {
            result.ok = false;
            result.failedIndex = i;
            result.reason = "sequence gap or reorder at index " + std::to_string(i) +
                            " (expected " + std::to_string(expectedSeq) + ", got " +
                            std::to_string(e.sequence) + ")";
            return result;
        }
        if (e.prevHash != expectedPrevHash)
        {
            result.ok = false;
            result.failedIndex = i;
            result.reason = "prev_hash mismatch at index " + std::to_string(i);
            return result;
        }
        const std::string recomputed = computeAuditEventHash(e);
        if (e.eventHash != recomputed)
        {
            result.ok = false;
            result.failedIndex = i;
            result.reason = "event_hash tamper detected at index " + std::to_string(i);
            return result;
        }
        expectedPrevHash = e.eventHash;
        ++expectedSeq;
    }

    if (anchor.has_value())
    {
        if (anchor->streamId != streamId)
        {
            result.ok = false;
            result.reason = "checkpoint stream_id mismatch";
            return result;
        }
        if (anchor->upToSequence == 0 || anchor->upToSequence > entries.size())
        {
            result.ok = false;
            result.failedIndex = entries.size();
            result.reason = "tail truncation detected: chain length " +
                            std::to_string(entries.size()) + " < checkpoint sequence " +
                            std::to_string(anchor->upToSequence);
            return result;
        }
        const auto &anchoredEntry = entries[static_cast<size_t>(anchor->upToSequence - 1)];
        if (anchoredEntry.eventHash != anchor->headHash)
        {
            result.ok = false;
            result.failedIndex = static_cast<size_t>(anchor->upToSequence - 1);
            result.reason = "checkpoint head_hash mismatch at sequence " +
                            std::to_string(anchor->upToSequence);
            return result;
        }
    }

    result.ok = true;
    result.verifiedCount = entries.size();
    return result;
}

std::optional<AuditChainCheckpoint> signAuditCheckpoint(
  const AuditChainEntry &headEntry,
  std::string_view createdAtIso,
  std::string_view keyId,
  std::string_view rsaPrivateKeyPem
)
{
    if (headEntry.streamId.empty() || headEntry.sequence == 0 || headEntry.eventHash.empty() ||
        createdAtIso.empty() || keyId.empty() || rsaPrivateKeyPem.empty())
    {
        return std::nullopt;
    }

    AuditChainCheckpoint cp;
    cp.streamId = headEntry.streamId;
    cp.upToSequence = headEntry.sequence;
    cp.headHash = headEntry.eventHash;
    cp.createdAtIso = std::string(createdAtIso);
    cp.keyId = std::string(keyId);

    const std::string payload = canonicalCheckpointPayload(cp);

    std::unique_ptr<BIO, BioDeleter> bio(
      BIO_new_mem_buf(rsaPrivateKeyPem.data(), static_cast<int>(rsaPrivateKeyPem.size()))
    );
    if (!bio)
        return std::nullopt;

    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(
      PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr)
    );
    if (!pkey || EVP_PKEY_base_id(pkey.get()) != EVP_PKEY_RSA || EVP_PKEY_bits(pkey.get()) < 2048)
        return std::nullopt;

    std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> mdCtx(EVP_MD_CTX_new());
    if (!mdCtx)
        return std::nullopt;

    if (EVP_DigestSignInit(mdCtx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1)
        return std::nullopt;
    if (EVP_DigestSignUpdate(mdCtx.get(), payload.data(), payload.size()) != 1)
        return std::nullopt;

    size_t sigLen = 0;
    if (EVP_DigestSignFinal(mdCtx.get(), nullptr, &sigLen) != 1 || sigLen == 0)
        return std::nullopt;

    std::vector<uint8_t> sig(sigLen);
    if (EVP_DigestSignFinal(mdCtx.get(), sig.data(), &sigLen) != 1)
        return std::nullopt;
    sig.resize(sigLen);

    cp.signatureB64Url = base64UrlEncode(sig.data(), sig.size());
    return cp;
}

bool verifyAuditCheckpointSignature(
  const AuditChainCheckpoint &checkpoint,
  std::string_view rsaPublicKeyPem
)
{
    if (checkpoint.streamId.empty() || checkpoint.upToSequence == 0 ||
        checkpoint.headHash.empty() || checkpoint.signatureB64Url.empty() ||
        rsaPublicKeyPem.empty())
    {
        return false;
    }

    auto sig = base64UrlDecode(checkpoint.signatureB64Url);
    if (!sig.has_value() || sig->empty())
        return false;

    const std::string payload = canonicalCheckpointPayload(checkpoint);

    std::unique_ptr<BIO, BioDeleter> bio(
      BIO_new_mem_buf(rsaPublicKeyPem.data(), static_cast<int>(rsaPublicKeyPem.size()))
    );
    if (!bio)
        return false;

    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(
      PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr)
    );
    if (!pkey || EVP_PKEY_base_id(pkey.get()) != EVP_PKEY_RSA || EVP_PKEY_bits(pkey.get()) < 2048)
        return false;

    std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> mdCtx(EVP_MD_CTX_new());
    if (!mdCtx)
        return false;

    if (EVP_DigestVerifyInit(mdCtx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1)
        return false;
    if (EVP_DigestVerifyUpdate(mdCtx.get(), payload.data(), payload.size()) != 1)
        return false;

    return EVP_DigestVerifyFinal(mdCtx.get(), sig->data(), sig->size()) == 1;
}

}  // namespace fulla::common::observability
