#include <fulla/common/crypto/DataEncryptor.h>
#include <gtest/gtest.h>

#include <string>

namespace
{

using fulla::common::crypto::AesGcmDataEncryptor;
using fulla::common::crypto::computeEmailBlindIndex;
using fulla::common::crypto::decodeHexKey32;

constexpr const char *kHexKey1 =
  "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
constexpr const char *kHexKey2 =
  "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100";

TEST(DataEncryptorTest, RoundTripAndRandomNonceUniqueness)
{
    auto enc = AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", kHexKey1}});
    ASSERT_NE(enc, nullptr);

    auto c1 = enc->encrypt("JBSWY3DPEHPK3PXP", "users.mfa_secret:usr_123");
    auto c2 = enc->encrypt("JBSWY3DPEHPK3PXP", "users.mfa_secret:usr_123");
    ASSERT_TRUE(c1.has_value());
    ASSERT_TRUE(c2.has_value());

    EXPECT_TRUE(enc->isEncrypted(*c1));
    EXPECT_NE(*c1, *c2) << "random 96-bit nonces must produce distinct ciphertexts";

    auto p1 = enc->decrypt(*c1, "users.mfa_secret:usr_123");
    auto p2 = enc->decrypt(*c2, "users.mfa_secret:usr_123");
    ASSERT_TRUE(p1.has_value());
    ASSERT_TRUE(p2.has_value());
    EXPECT_EQ(*p1, "JBSWY3DPEHPK3PXP");
    EXPECT_EQ(*p2, "JBSWY3DPEHPK3PXP");
    EXPECT_EQ(enc->keyIdOf(*c1), "k1");

    // Empty plaintext round-trip
    auto emptyCt = enc->encrypt("", "users.mfa_secret:usr_empty");
    ASSERT_TRUE(emptyCt.has_value());
    auto emptyPt = enc->decrypt(*emptyCt, "users.mfa_secret:usr_empty");
    ASSERT_TRUE(emptyPt.has_value());
    EXPECT_EQ(*emptyPt, "");
}

TEST(DataEncryptorTest, FailClosedOnWrongAadTamperAndEmptyAad)
{
    auto enc = AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", kHexKey1}});
    ASSERT_NE(enc, nullptr);

    // Mandatory AAD
    EXPECT_FALSE(enc->encrypt("secret", "").has_value());

    auto ct = enc->encrypt("secret-value", "users.mfa_secret:usr_a");
    ASSERT_TRUE(ct.has_value());

    // Wrong AAD (cross-user replay) must fail-closed
    EXPECT_FALSE(enc->decrypt(*ct, "users.mfa_secret:usr_b").has_value());
    EXPECT_FALSE(enc->decrypt(*ct, "").has_value());

    // Tampering with a byte in the ciphertext/tag must fail-closed
    std::string tampered = *ct;
    tampered.back() = (tampered.back() == 'A') ? 'B' : 'A';
    EXPECT_FALSE(enc->decrypt(tampered, "users.mfa_secret:usr_a").has_value());

    // Plaintext value is not treated as encrypted
    EXPECT_FALSE(enc->isEncrypted("JBSWY3DPEHPK3PXP"));
    EXPECT_FALSE(enc->decrypt("JBSWY3DPEHPK3PXP", "users.mfa_secret:usr_a").has_value());
}

TEST(DataEncryptorTest, KeyRotationMultiKeyRingDecryptsOldAndEncryptsNew)
{
    auto encV1 = AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", kHexKey1}});
    ASSERT_NE(encV1, nullptr);
    auto oldCt = encV1->encrypt("legacy-secret", "users.mfa_secret:usr_1");
    ASSERT_TRUE(oldCt.has_value());
    EXPECT_EQ(oldCt->rfind("enc:v1:k1:", 0), 0u);

    auto encV2 = AesGcmDataEncryptor::fromHexKeys("k2", {{"k1", kHexKey1}, {"k2", kHexKey2}});
    ASSERT_NE(encV2, nullptr);

    // Decrypts v1 ciphertext seamlessly
    auto plainOld = encV2->decrypt(*oldCt, "users.mfa_secret:usr_1");
    ASSERT_TRUE(plainOld.has_value());
    EXPECT_EQ(*plainOld, "legacy-secret");

    // New encryptions use active kid k2
    auto newCt = encV2->encrypt("new-secret", "users.mfa_secret:usr_1");
    ASSERT_TRUE(newCt.has_value());
    EXPECT_EQ(newCt->rfind("enc:v1:k2:", 0), 0u);

    // Unknown kid fails closed
    EXPECT_FALSE(encV1->decrypt(*newCt, "users.mfa_secret:usr_1").has_value());
}

TEST(DataEncryptorTest, InvalidFactoryInputsFailClosed)
{
    EXPECT_EQ(AesGcmDataEncryptor::fromHexKeys("missing", {{"k1", kHexKey1}}), nullptr);
    EXPECT_EQ(AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", "not-64-hex"}}), nullptr);
    EXPECT_EQ(AesGcmDataEncryptor::fromHexKeys("bad:kid", {{"bad:kid", kHexKey1}}), nullptr);
}

TEST(DataEncryptorTest, EmailBlindIndexNormalizationAndKeySeparation)
{
    auto key1 = decodeHexKey32(kHexKey1);
    auto key2 = decodeHexKey32(kHexKey2);
    ASSERT_TRUE(key1.has_value());
    ASSERT_TRUE(key2.has_value());

    auto idx1 = computeEmailBlindIndex(*key1, "  Alice@Example.COM \t");
    auto idx2 = computeEmailBlindIndex(*key1, "alice@example.com");
    ASSERT_TRUE(idx1.has_value());
    ASSERT_TRUE(idx2.has_value());
    EXPECT_EQ(idx1->size(), 64u);
    EXPECT_EQ(*idx1, *idx2);

    // Matches EmailNormalizer canonicalization (Gmail dot & +tag folding)
    auto gmail1 = computeEmailBlindIndex(*key1, "Alice.X+tag@GMail.com");
    auto gmail2 = computeEmailBlindIndex(*key1, "alicex@gmail.com");
    ASSERT_TRUE(gmail1.has_value());
    ASSERT_TRUE(gmail2.has_value());
    EXPECT_EQ(*gmail1, *gmail2);

    // Different index key yields different blind index
    auto idxOtherKey = computeEmailBlindIndex(*key2, "alice@example.com");
    ASSERT_TRUE(idxOtherKey.has_value());
    EXPECT_NE(*idx1, *idxOtherKey);

    // Whitespace-only / empty email rejected
    EXPECT_FALSE(computeEmailBlindIndex(*key1, "   \r\n").has_value());
}

}  // namespace
