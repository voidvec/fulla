#include <fulla/common/observability/AuditChain.h>
#include <gtest/gtest.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{

using fulla::common::observability::appendToAuditChain;
using fulla::common::observability::AuditChainCheckpoint;
using fulla::common::observability::AuditChainEntry;
using fulla::common::observability::kAuditChainGenesisHash;
using fulla::common::observability::signAuditCheckpoint;
using fulla::common::observability::verifyAuditChain;
using fulla::common::observability::verifyAuditCheckpointSignature;

std::pair<std::string, std::string> generateTestRsaKeyPairPem()
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    EXPECT_NE(ctx, nullptr);
    EXPECT_EQ(EVP_PKEY_keygen_init(ctx), 1);
    EXPECT_EQ(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048), 1);
    EVP_PKEY *pkey = nullptr;
    EXPECT_EQ(EVP_PKEY_keygen(ctx, &pkey), 1);
    EVP_PKEY_CTX_free(ctx);

    BIO *privBio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(privBio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    char *privPtr = nullptr;
    long privLen = BIO_get_mem_data(privBio, &privPtr);
    std::string privPem(privPtr, static_cast<size_t>(privLen));
    BIO_free(privBio);

    BIO *pubBio = BIO_new(BIO_s_mem());
    PEM_write_bio_PUBKEY(pubBio, pkey);
    char *pubPtr = nullptr;
    long pubLen = BIO_get_mem_data(pubBio, &pubPtr);
    std::string pubPem(pubPtr, static_cast<size_t>(pubLen));
    BIO_free(pubBio);

    EVP_PKEY_free(pkey);
    return {privPem, pubPem};
}

std::vector<AuditChainEntry> buildSampleChain(const std::string &streamId, size_t count)
{
    std::vector<AuditChainEntry> chain;
    std::string prevHash = kAuditChainGenesisHash;
    for (size_t i = 0; i < count; ++i)
    {
        AuditChainEntry draft;
        draft.eventId = "evt-" + std::to_string(i + 1);
        draft.timestampIso = "2026-12-15T12:00:0" + std::to_string(i) + "Z";
        draft.actorId = "usr_alice";
        draft.action = "login_success";
        draft.targetType = "user";
        draft.targetId = "usr_alice";
        draft.outcome = "success";
        draft.detailsCanonicalJson = "{\"ip\":\"127.0.0.1\"}";
        auto stamped = appendToAuditChain(streamId, i, prevHash, std::move(draft));
        prevHash = stamped.eventHash;
        chain.push_back(std::move(stamped));
    }
    return chain;
}

TEST(AuditChainTest, ValidChainAndSignedCheckpointPassVerification)
{
    auto chain = buildSampleChain("replica-a", 5);
    auto [privPem, pubPem] = generateTestRsaKeyPairPem();

    auto cp = signAuditCheckpoint(chain.back(), "2026-12-15T12:01:00Z", "jwk-1", privPem);
    ASSERT_TRUE(cp.has_value());
    EXPECT_TRUE(verifyAuditCheckpointSignature(*cp, pubPem));

    auto res = verifyAuditChain(chain, *cp, pubPem);
    EXPECT_TRUE(res.ok) << res.reason;
    EXPECT_EQ(res.verifiedCount, 5u);

    // Without trusted public key, checkpoint verification fails closed
    EXPECT_FALSE(verifyAuditChain(chain, *cp).ok);
}

TEST(AuditChainTest, DetectsFieldTamperingDeletionReorderingAndCrossStream)
{
    // 1. Field tampering
    {
        auto chain = buildSampleChain("replica-a", 4);
        chain[2].outcome = "failure";
        auto res = verifyAuditChain(chain);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.failedIndex, 2u);
    }

    // 2. Middle deletion
    {
        auto chain = buildSampleChain("replica-a", 4);
        chain.erase(chain.begin() + 1);
        auto res = verifyAuditChain(chain);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.failedIndex, 1u);
    }

    // 3. Reordering
    {
        auto chain = buildSampleChain("replica-a", 4);
        std::swap(chain[1], chain[2]);
        auto res = verifyAuditChain(chain);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.failedIndex, 1u);
    }

    // 4. Cross-stream mixing
    {
        auto chainA = buildSampleChain("replica-a", 3);
        auto chainB = buildSampleChain("replica-b", 3);
        chainA[2] = chainB[2];
        auto res = verifyAuditChain(chainA);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.failedIndex, 2u);
    }
}

TEST(AuditChainTest, DetectsTailTruncationAndForgedCheckpointSignature)
{
    auto chain = buildSampleChain("replica-a", 5);
    auto [privPem, pubPem] = generateTestRsaKeyPairPem();
    auto [otherPrivPem, otherPubPem] = generateTestRsaKeyPairPem();

    auto cp = signAuditCheckpoint(chain.back(), "2026-12-15T12:01:00Z", "jwk-1", privPem);
    ASSERT_TRUE(cp.has_value());

    // Wrong public key rejects checkpoint signature
    EXPECT_FALSE(verifyAuditCheckpointSignature(*cp, otherPubPem));

    // Tampered checkpoint headHash fails signature check
    auto forged = *cp;
    forged.headHash[0] = (forged.headHash[0] == 'a') ? 'b' : 'a';
    EXPECT_FALSE(verifyAuditCheckpointSignature(forged, pubPem));

    // Tail truncation (drop last 2 entries) detected by checkpoint anchor
    chain.resize(3);
    auto res = verifyAuditChain(chain, *cp, pubPem);
    EXPECT_FALSE(res.ok);
    EXPECT_NE(res.reason.find("tail truncation"), std::string::npos);

    // Truncated chain + forged unsigned checkpoint MUST be rejected fail-closed
    AuditChainCheckpoint forgedShort = *cp;
    forgedShort.upToSequence = 3;
    forgedShort.headHash = chain.back().eventHash;
    auto forgedRes = verifyAuditChain(chain, forgedShort, pubPem);
    EXPECT_FALSE(forgedRes.ok);
    EXPECT_NE(forgedRes.reason.find("signature"), std::string::npos);
}

TEST(AuditChainTest, NonAsciiUtf8DetailsRoundTripsDeterministically)
{
    AuditChainEntry draft;
    draft.eventId = "req-utf8-1";
    draft.timestampIso = "2026-12-23T02:22:29Z";
    draft.actorId = "admin-1";
    draft.action = "user_create";
    draft.targetType = "user";
    draft.targetId = "u-1";
    draft.outcome = "success";
    draft.detailsCanonicalJson = "{\"note\":\"\xe4\xb8\xad\xe6\x96\x87\xe5\xae\xa1\xe8\xae\xa1\"}";

    auto stamped = appendToAuditChain("node-utf8", 0, kAuditChainGenesisHash, draft);
    EXPECT_EQ(stamped.sequence, 1u);
    EXPECT_EQ(stamped.eventHash.size(), 64u);
    // Must match scripts/ops/verify-audit-chain.py compute_event_hash() byte-for-byte.
    EXPECT_EQ(
      stamped.eventHash,
      "59e07b7bdee48fb6fc0f11e2dc2ece2b42e90fb12259ab33d235448b4a3f9f02"
    );
    auto res = verifyAuditChain({stamped});
    EXPECT_TRUE(res.ok) << res.reason;
}

}  // namespace
