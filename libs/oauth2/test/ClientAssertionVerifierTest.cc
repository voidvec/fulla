#include <fulla/oauth2/protocol/ClientAssertionVerifier.h>

#include <gtest/gtest.h>
#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace fulla::oauth2::protocol;

namespace
{

std::string base64UrlEncode(const unsigned char *data, size_t len)
{
    static const char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3)
    {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len)
            v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len)
            v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        if (i + 1 < len)
            out.push_back(kTable[(v >> 6) & 0x3F]);
        if (i + 2 < len)
            out.push_back(kTable[v & 0x3F]);
    }
    return out;
}

std::string base64UrlEncodeStr(const std::string &s)
{
    return base64UrlEncode(reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

std::string bnToBase64Url(const BIGNUM *bn, int fixedLen = 0)
{
    int len = fixedLen > 0 ? fixedLen : BN_num_bytes(bn);
    std::vector<unsigned char> buf(static_cast<size_t>(len), 0);
    if (fixedLen > 0)
        BN_bn2binpad(bn, buf.data(), fixedLen);
    else
        BN_bn2bin(bn, buf.data());
    return base64UrlEncode(buf.data(), buf.size());
}

std::string toCompactJson(const Json::Value &v)
{
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    return Json::writeString(w, v);
}

struct RsaTestKey
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey{nullptr, EVP_PKEY_free};
    std::string jwksJson;

    explicit RsaTestKey(const std::string &kid)
    {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
        EVP_PKEY_keygen_init(ctx);
        EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);
        EVP_PKEY *raw = nullptr;
        EVP_PKEY_keygen(ctx, &raw);
        EVP_PKEY_CTX_free(ctx);
        pkey.reset(raw);

        BIGNUM *n = nullptr;
        BIGNUM *e = nullptr;
        EVP_PKEY_get_bn_param(pkey.get(), "n", &n);
        EVP_PKEY_get_bn_param(pkey.get(), "e", &e);

        Json::Value jwk;
        jwk["kty"] = "RSA";
        jwk["kid"] = kid;
        jwk["use"] = "sig";
        jwk["alg"] = "RS256";
        jwk["n"] = bnToBase64Url(n);
        jwk["e"] = bnToBase64Url(e);
        BN_free(n);
        BN_free(e);

        Json::Value jwks;
        jwks["keys"] = Json::Value(Json::arrayValue);
        jwks["keys"].append(jwk);
        jwksJson = toCompactJson(jwks);
    }

    std::string signJwt(const Json::Value &header, const Json::Value &payload) const
    {
        std::string signingInput =
          base64UrlEncodeStr(toCompactJson(header)) + "." +
          base64UrlEncodeStr(toCompactJson(payload));

        EVP_MD_CTX *mctx = EVP_MD_CTX_new();
        EVP_DigestSignInit(mctx, nullptr, EVP_sha256(), nullptr, pkey.get());
        size_t sigLen = 0;
        EVP_DigestSign(
          mctx,
          nullptr,
          &sigLen,
          reinterpret_cast<const unsigned char *>(signingInput.data()),
          signingInput.size()
        );
        std::vector<unsigned char> sig(sigLen);
        EVP_DigestSign(
          mctx,
          sig.data(),
          &sigLen,
          reinterpret_cast<const unsigned char *>(signingInput.data()),
          signingInput.size()
        );
        EVP_MD_CTX_free(mctx);

        return signingInput + "." + base64UrlEncode(sig.data(), sigLen);
    }
};

struct EcTestKey
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey{nullptr, EVP_PKEY_free};
    std::string jwksJson;

    explicit EcTestKey(const std::string &kid)
    {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
        EVP_PKEY_keygen_init(ctx);
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1);
        EVP_PKEY *raw = nullptr;
        EVP_PKEY_keygen(ctx, &raw);
        EVP_PKEY_CTX_free(ctx);
        pkey.reset(raw);

        BIGNUM *x = nullptr;
        BIGNUM *y = nullptr;
        EVP_PKEY_get_bn_param(pkey.get(), "qx", &x);
        EVP_PKEY_get_bn_param(pkey.get(), "qy", &y);

        Json::Value jwk;
        jwk["kty"] = "EC";
        jwk["crv"] = "P-256";
        jwk["kid"] = kid;
        jwk["use"] = "sig";
        jwk["alg"] = "ES256";
        jwk["x"] = bnToBase64Url(x, 32);
        jwk["y"] = bnToBase64Url(y, 32);
        BN_free(x);
        BN_free(y);

        Json::Value jwks;
        jwks["keys"] = Json::Value(Json::arrayValue);
        jwks["keys"].append(jwk);
        jwksJson = toCompactJson(jwks);
    }

    std::string signJwt(const Json::Value &header, const Json::Value &payload) const
    {
        std::string signingInput =
          base64UrlEncodeStr(toCompactJson(header)) + "." +
          base64UrlEncodeStr(toCompactJson(payload));

        EVP_MD_CTX *mctx = EVP_MD_CTX_new();
        EVP_DigestSignInit(mctx, nullptr, EVP_sha256(), nullptr, pkey.get());
        size_t derLen = 0;
        EVP_DigestSign(
          mctx,
          nullptr,
          &derLen,
          reinterpret_cast<const unsigned char *>(signingInput.data()),
          signingInput.size()
        );
        std::vector<unsigned char> der(derLen);
        EVP_DigestSign(
          mctx,
          der.data(),
          &derLen,
          reinterpret_cast<const unsigned char *>(signingInput.data()),
          signingInput.size()
        );
        EVP_MD_CTX_free(mctx);

        // Convert DER ECDSA_SIG to 64-byte raw R||S (JWS ES256 format).
        const unsigned char *p = der.data();
        ECDSA_SIG *ecSig = d2i_ECDSA_SIG(nullptr, &p, static_cast<long>(derLen));
        const BIGNUM *r = nullptr;
        const BIGNUM *s = nullptr;
        ECDSA_SIG_get0(ecSig, &r, &s);
        std::vector<unsigned char> rawSig(64, 0);
        BN_bn2binpad(r, rawSig.data(), 32);
        BN_bn2binpad(s, rawSig.data() + 32, 32);
        ECDSA_SIG_free(ecSig);

        return signingInput + "." + base64UrlEncode(rawSig.data(), rawSig.size());
    }
};

Json::Value makeValidPayload(const std::string &clientId, int64_t now, const std::string &jti)
{
    Json::Value p;
    p["iss"] = clientId;
    p["sub"] = clientId;
    p["aud"] = "https://auth.example.com/oauth2/token";
    p["iat"] = static_cast<Json::Int64>(now);
    p["exp"] = static_cast<Json::Int64>(now + 60);
    p["jti"] = jti;
    return p;
}

}  // namespace

TEST(ClientAssertionVerifierTest, Rs256ValidAndReplayRejected)
{
    RsaTestKey key("rsa-kid-1");
    ClientAssertionVerifier verifier;
    const int64_t now = 1700000000;
    const std::vector<std::string> auds = {
      "https://auth.example.com", "https://auth.example.com/oauth2/token"
    };

    Json::Value hdr;
    hdr["alg"] = "RS256";
    hdr["typ"] = "JWT";
    hdr["kid"] = "rsa-kid-1";

    std::string jwt = key.signJwt(hdr, makeValidPayload("client-a", now, "jti-001"));

    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, jwt, "client-a", key.jwksJson, auds, now),
      ClientAssertionResult::Ok
    );
    // Single-use JTI replay protection
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, jwt, "client-a", key.jwksJson, auds, now),
      ClientAssertionResult::JtiReplayed
    );
}

TEST(ClientAssertionVerifierTest, Es256ValidWithArrayAudience)
{
    EcTestKey key("ec-kid-1");
    ClientAssertionVerifier verifier;
    const int64_t now = 1700000000;
    const std::vector<std::string> auds = {"https://auth.example.com/oauth2/token"};

    Json::Value hdr;
    hdr["alg"] = "ES256";
    hdr["typ"] = "JWT";
    hdr["kid"] = "ec-kid-1";

    Json::Value payload = makeValidPayload("client-ec", now, "jti-ec-1");
    payload["aud"] = Json::Value(Json::arrayValue);
    payload["aud"].append("https://other.example.com");
    payload["aud"].append("https://auth.example.com/oauth2/token");

    std::string jwt = key.signJwt(hdr, payload);

    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, jwt, "client-ec", key.jwksJson, auds, now),
      ClientAssertionResult::Ok
    );
}

TEST(ClientAssertionVerifierTest, RejectsInvalidAlgClaimsAndTampering)
{
    RsaTestKey key("rsa-kid-2");
    ClientAssertionVerifier verifier;
    const int64_t now = 1700000000;
    const std::vector<std::string> auds = {"https://auth.example.com/oauth2/token"};

    Json::Value hdr;
    hdr["alg"] = "RS256";
    hdr["kid"] = "rsa-kid-2";

    // Unsupported assertion type
    std::string validJwt = key.signJwt(hdr, makeValidPayload("client-b", now, "jti-1"));
    EXPECT_EQ(
      verifier.verify("urn:wrong", validJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::UnsupportedAssertionType
    );

    // Unsupported algorithm (alg: none)
    Json::Value noneHdr;
    noneHdr["alg"] = "none";
    std::string noneJwt = key.signJwt(noneHdr, makeValidPayload("client-b", now, "jti-2"));
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, noneJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::UnsupportedAlgorithm
    );

    // Wrong kid
    Json::Value badKidHdr;
    badKidHdr["alg"] = "RS256";
    badKidHdr["kid"] = "unknown-kid";
    std::string badKidJwt = key.signJwt(badKidHdr, makeValidPayload("client-b", now, "jti-3"));
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, badKidJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::KeyNotFound
    );

    // Tampered signature
    std::string tampered = validJwt;
    size_t lastDot = tampered.rfind('.');
    tampered[lastDot + 1] = (tampered[lastDot + 1] == 'A') ? 'B' : 'A';
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, tampered, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::InvalidSignature
    );

    // Expired
    Json::Value expPayload = makeValidPayload("client-b", now, "jti-4");
    expPayload["exp"] = static_cast<Json::Int64>(now - 10);
    std::string expJwt = key.signJwt(hdr, expPayload);
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, expJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::Expired
    );

    // Lifetime too long
    Json::Value longPayload = makeValidPayload("client-b", now, "jti-5");
    longPayload["exp"] = static_cast<Json::Int64>(now + 3600);
    std::string longJwt = key.signJwt(hdr, longPayload);
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, longJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::LifetimeTooLong
    );

    // Audience mismatch
    Json::Value audPayload = makeValidPayload("client-b", now, "jti-6");
    audPayload["aud"] = "https://evil.example.com/oauth2/token";
    std::string audJwt = key.signJwt(hdr, audPayload);
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, audJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::AudienceMismatch
    );

    // Missing jti
    Json::Value noJtiPayload = makeValidPayload("client-b", now, "jti-7");
    noJtiPayload.removeMember("jti");
    std::string noJtiJwt = key.signJwt(hdr, noJtiPayload);
    EXPECT_EQ(
      verifier.verify(kJwtBearerClientAssertionType, noJtiJwt, "client-b", key.jwksJson, auds, now),
      ClientAssertionResult::MissingJti
    );
}
