#include <fulla/oauth2/protocol/ClientAssertionVerifier.h>

#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace fulla::oauth2::protocol
{

const char *clientAssertionResultName(ClientAssertionResult result)
{
    switch (result)
    {
        case ClientAssertionResult::Ok:
            return "ok";
        case ClientAssertionResult::UnsupportedAssertionType:
            return "unsupported_assertion_type";
        case ClientAssertionResult::MalformedJwt:
            return "malformed_jwt";
        case ClientAssertionResult::UnsupportedAlgorithm:
            return "unsupported_algorithm";
        case ClientAssertionResult::MissingClientKeys:
            return "missing_client_keys";
        case ClientAssertionResult::KeyNotFound:
            return "key_not_found";
        case ClientAssertionResult::InvalidSignature:
            return "invalid_signature";
        case ClientAssertionResult::IssuerMismatch:
            return "issuer_mismatch";
        case ClientAssertionResult::SubjectMismatch:
            return "subject_mismatch";
        case ClientAssertionResult::AudienceMismatch:
            return "audience_mismatch";
        case ClientAssertionResult::Expired:
            return "expired";
        case ClientAssertionResult::LifetimeTooLong:
            return "lifetime_too_long";
        case ClientAssertionResult::NotYetValid:
            return "not_yet_valid";
        case ClientAssertionResult::IssuedInFuture:
            return "issued_in_future";
        case ClientAssertionResult::MissingJti:
            return "missing_jti";
        case ClientAssertionResult::JtiReplayed:
            return "jti_replayed";
    }
    return "unknown";
}

bool MemoryJtiReplayCache::consume(
  const std::string &clientId,
  const std::string &jti,
  int64_t expiresAt,
  int64_t nowSecs
)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = seen_.begin(); it != seen_.end();)
    {
        if (it->second <= nowSecs)
            it = seen_.erase(it);
        else
            ++it;
    }
    const std::string key = clientId + "|" + jti;
    if (seen_.find(key) != seen_.end())
        return false;
    seen_[key] = expiresAt;
    return true;
}

namespace
{

bool base64UrlDecode(const std::string &input, std::string &output)
{
    if (input.empty())
    {
        output.clear();
        return true;
    }
    auto decodeChar = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z')
            return c - 'A';
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 26;
        if (c >= '0' && c <= '9')
            return c - '0' + 52;
        if (c == '-' || c == '+')
            return 62;
        if (c == '_' || c == '/')
            return 63;
        return -1;
    };
    output.clear();
    output.reserve((input.size() * 3) / 4);
    uint32_t val = 0;
    int valb = -8;
    for (unsigned char c : input)
    {
        if (c == '=')
            break;
        int d = decodeChar(c);
        if (d < 0)
            return false;
        val = (val << 6) | static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0)
        {
            output.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return true;
}


bool parseJsonObject(const std::string &raw, Json::Value &out)
{
    Json::CharReaderBuilder rb;
    std::istringstream in(raw);
    std::string errs;
    return Json::parseFromStream(rb, in, &out, &errs) && out.isObject();
}

EVP_PKEY *buildRsaPublicKeyFromJwk(const Json::Value &jwk)
{
    if (!jwk.isMember("n") || !jwk["n"].isString() || !jwk.isMember("e") || !jwk["e"].isString())
        return nullptr;
    std::string nBytes, eBytes;
    if (!base64UrlDecode(jwk["n"].asString(), nBytes) || nBytes.empty())
        return nullptr;
    if (!base64UrlDecode(jwk["e"].asString(), eBytes) || eBytes.empty())
        return nullptr;

    BIGNUM *bnN =
      BN_bin2bn(reinterpret_cast<const unsigned char *>(nBytes.data()), static_cast<int>(nBytes.size()), nullptr);
    BIGNUM *bnE =
      BN_bin2bn(reinterpret_cast<const unsigned char *>(eBytes.data()), static_cast<int>(eBytes.size()), nullptr);
    if (!bnN || !bnE || BN_num_bits(bnN) < 2048)
    {
        BN_free(bnN);
        BN_free(bnE);
        return nullptr;
    }

    OSSL_PARAM_BLD *bld = OSSL_PARAM_BLD_new();
    EVP_PKEY *pkey = nullptr;
    if (
      bld && OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, bnN) == 1 &&
      OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, bnE) == 1
    )
    {
        OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(bld);
        if (params)
        {
            EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
            if (ctx && EVP_PKEY_fromdata_init(ctx) == 1)
            {
                EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params);
            }
            EVP_PKEY_CTX_free(ctx);
            OSSL_PARAM_free(params);
        }
    }
    OSSL_PARAM_BLD_free(bld);
    BN_free(bnN);
    BN_free(bnE);
    return pkey;
}

EVP_PKEY *buildEcP256PublicKeyFromJwk(const Json::Value &jwk)
{
    if (
      !jwk.isMember("crv") || !jwk["crv"].isString() || jwk["crv"].asString() != "P-256" ||
      !jwk.isMember("x") || !jwk["x"].isString() || !jwk.isMember("y") || !jwk["y"].isString()
    )
        return nullptr;

    std::string xBytes, yBytes;
    if (!base64UrlDecode(jwk["x"].asString(), xBytes) || xBytes.size() != 32)
        return nullptr;
    if (!base64UrlDecode(jwk["y"].asString(), yBytes) || yBytes.size() != 32)
        return nullptr;

    std::vector<unsigned char> uncompressed(65);
    uncompressed[0] = 0x04;
    std::copy(xBytes.begin(), xBytes.end(), uncompressed.begin() + 1);
    std::copy(yBytes.begin(), yBytes.end(), uncompressed.begin() + 33);

    OSSL_PARAM_BLD *bld = OSSL_PARAM_BLD_new();
    EVP_PKEY *pkey = nullptr;
    if (
      bld && OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
      OSSL_PARAM_BLD_push_octet_string(
        bld, OSSL_PKEY_PARAM_PUB_KEY, uncompressed.data(), uncompressed.size()
      ) == 1
    )
    {
        OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(bld);
        if (params)
        {
            EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
            if (ctx && EVP_PKEY_fromdata_init(ctx) == 1)
            {
                EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params);
            }
            EVP_PKEY_CTX_free(ctx);
            OSSL_PARAM_free(params);
        }
    }
    OSSL_PARAM_BLD_free(bld);
    return pkey;
}

bool verifyRs256(EVP_PKEY *pkey, const std::string &signingInput, const std::string &sig)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx)
        return false;
    bool ok = false;
    if (
      EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
      EVP_DigestVerifyUpdate(ctx, signingInput.data(), signingInput.size()) == 1
    )
    {
        ok = EVP_DigestVerifyFinal(
               ctx, reinterpret_cast<const unsigned char *>(sig.data()), sig.size()
             ) == 1;
    }
    EVP_MD_CTX_free(ctx);
    return ok;
}

bool verifyEs256(EVP_PKEY *pkey, const std::string &signingInput, const std::string &rawSig)
{
    // RFC 7518 section 3.4: ES256 compact JWS signature is 64-byte raw (R || S).
    if (rawSig.size() != 64)
        return false;
    BIGNUM *r = BN_bin2bn(reinterpret_cast<const unsigned char *>(rawSig.data()), 32, nullptr);
    BIGNUM *s = BN_bin2bn(reinterpret_cast<const unsigned char *>(rawSig.data() + 32), 32, nullptr);
    if (!r || !s)
    {
        BN_free(r);
        BN_free(s);
        return false;
    }
    ECDSA_SIG *ecSig = ECDSA_SIG_new();
    if (!ecSig || ECDSA_SIG_set0(ecSig, r, s) != 1)
    {
        if (ecSig)
            ECDSA_SIG_free(ecSig);
        else
        {
            BN_free(r);
            BN_free(s);
        }
        return false;
    }

    int derLen = i2d_ECDSA_SIG(ecSig, nullptr);
    if (derLen <= 0)
    {
        ECDSA_SIG_free(ecSig);
        return false;
    }
    std::vector<unsigned char> der(static_cast<size_t>(derLen));
    unsigned char *derPtr = der.data();
    i2d_ECDSA_SIG(ecSig, &derPtr);
    ECDSA_SIG_free(ecSig);

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx)
        return false;
    bool ok = false;
    if (
      EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
      EVP_DigestVerifyUpdate(ctx, signingInput.data(), signingInput.size()) == 1
    )
    {
        ok = EVP_DigestVerifyFinal(ctx, der.data(), der.size()) == 1;
    }
    EVP_MD_CTX_free(ctx);
    return ok;
}

bool verifyWithJwk(
  const Json::Value &jwk,
  const std::string &alg,
  const std::string &signingInput,
  const std::string &signature
)
{
    if (!jwk.isObject() || !jwk.isMember("kty") || !jwk["kty"].isString())
        return false;
    const std::string kty = jwk["kty"].asString();
    if (jwk.isMember("use") && (!jwk["use"].isString() || jwk["use"].asString() != "sig"))
        return false;
    if (jwk.isMember("alg") && (!jwk["alg"].isString() || jwk["alg"].asString() != alg))
        return false;
    if (jwk.isMember("key_ops"))
    {
        if (!jwk["key_ops"].isArray())
            return false;
        bool allowsVerify = false;
        for (const auto &op : jwk["key_ops"])
        {
            if (op.isString() && op.asString() == "verify")
            {
                allowsVerify = true;
                break;
            }
        }
        if (!allowsVerify)
            return false;
    }

    if (alg == "RS256" && kty == "RSA")
    {
        EVP_PKEY *pkey = buildRsaPublicKeyFromJwk(jwk);
        if (!pkey)
            return false;
        const bool ok = verifyRs256(pkey, signingInput, signature);
        EVP_PKEY_free(pkey);
        return ok;
    }
    if (alg == "ES256" && kty == "EC")
    {
        EVP_PKEY *pkey = buildEcP256PublicKeyFromJwk(jwk);
        if (!pkey)
            return false;
        const bool ok = verifyEs256(pkey, signingInput, signature);
        EVP_PKEY_free(pkey);
        return ok;
    }
    return false;
}

}  // namespace

ClientAssertionVerifier::ClientAssertionVerifier(std::shared_ptr<IJtiReplayCache> replayCache)
    : replayCache_(replayCache ? std::move(replayCache) : std::make_shared<MemoryJtiReplayCache>())
{
}

ClientAssertionResult ClientAssertionVerifier::verifyWithoutReplay(
  const std::string &assertionType,
  const std::string &assertion,
  const std::string &expectedClientId,
  const std::string &clientJwksJson,
  const std::vector<std::string> &allowedAudiences,
  int64_t nowSecs,
  int64_t maxLifetimeSecs,
  std::string &outJti,
  int64_t &outExp
) const
{
    if (assertionType != kJwtBearerClientAssertionType)
        return ClientAssertionResult::UnsupportedAssertionType;

    if (clientJwksJson.empty())
        return ClientAssertionResult::MissingClientKeys;

    const size_t dot1 = assertion.find('.');
    if (dot1 == std::string::npos || dot1 == 0)
        return ClientAssertionResult::MalformedJwt;
    const size_t dot2 = assertion.find('.', dot1 + 1);
    if (
      dot2 == std::string::npos || dot2 == dot1 + 1 || dot2 + 1 == assertion.size() ||
      assertion.find('.', dot2 + 1) != std::string::npos
    )
        return ClientAssertionResult::MalformedJwt;

    const std::string headerB64 = assertion.substr(0, dot1);
    const std::string payloadB64 = assertion.substr(dot1 + 1, dot2 - dot1 - 1);
    const std::string sigB64 = assertion.substr(dot2 + 1);

    std::string headerStr;
    if (!base64UrlDecode(headerB64, headerStr))
        return ClientAssertionResult::MalformedJwt;
    Json::Value header;
    if (!parseJsonObject(headerStr, header))
        return ClientAssertionResult::MalformedJwt;

    if (header.isMember("crit"))
        return ClientAssertionResult::MalformedJwt;

    if (!header.isMember("alg") || !header["alg"].isString())
        return ClientAssertionResult::UnsupportedAlgorithm;
    const std::string alg = header["alg"].asString();
    if (alg != "RS256" && alg != "ES256")
        return ClientAssertionResult::UnsupportedAlgorithm;

    std::string kid;
    if (header.isMember("kid") && header["kid"].isString())
        kid = header["kid"].asString();

    std::string signature;
    if (!base64UrlDecode(sigB64, signature))
        return ClientAssertionResult::MalformedJwt;

    Json::Value jwks;
    if (!parseJsonObject(clientJwksJson, jwks) || !jwks.isMember("keys") || !jwks["keys"].isArray() ||
        jwks["keys"].empty())
        return ClientAssertionResult::MissingClientKeys;

    const std::string signingInput = headerB64 + "." + payloadB64;
    bool matchedKey = false;
    bool signatureOk = false;
    for (const auto &jwk : jwks["keys"])
    {
        if (!jwk.isObject())
            continue;
        if (!kid.empty())
        {
            if (!jwk.isMember("kid") || !jwk["kid"].isString() || jwk["kid"].asString() != kid)
                continue;
            matchedKey = true;
            if (verifyWithJwk(jwk, alg, signingInput, signature))
            {
                signatureOk = true;
                break;
            }
        }
        else
        {
            matchedKey = true;
            if (verifyWithJwk(jwk, alg, signingInput, signature))
            {
                signatureOk = true;
                break;
            }
        }
    }
    if (!matchedKey)
        return ClientAssertionResult::KeyNotFound;
    if (!signatureOk)
        return ClientAssertionResult::InvalidSignature;

    std::string payloadStr;
    if (!base64UrlDecode(payloadB64, payloadStr))
        return ClientAssertionResult::MalformedJwt;
    Json::Value payload;
    if (!parseJsonObject(payloadStr, payload))
        return ClientAssertionResult::MalformedJwt;

    if (
      !payload.isMember("iss") || !payload["iss"].isString() ||
      payload["iss"].asString() != expectedClientId
    )
        return ClientAssertionResult::IssuerMismatch;

    if (
      !payload.isMember("sub") || !payload["sub"].isString() ||
      payload["sub"].asString() != expectedClientId
    )
        return ClientAssertionResult::SubjectMismatch;

    bool audMatched = false;
    auto isAllowedAud = [&allowedAudiences](const std::string &candidate) {
        return std::find(allowedAudiences.begin(), allowedAudiences.end(), candidate) !=
               allowedAudiences.end();
    };
    if (payload.isMember("aud"))
    {
        if (payload["aud"].isString())
        {
            audMatched = isAllowedAud(payload["aud"].asString());
        }
        else if (payload["aud"].isArray())
        {
            for (const auto &el : payload["aud"])
            {
                if (el.isString() && isAllowedAud(el.asString()))
                {
                    audMatched = true;
                    break;
                }
            }
        }
    }
    if (!audMatched)
        return ClientAssertionResult::AudienceMismatch;

    if (!payload.isMember("exp") || !payload["exp"].isNumeric())
        return ClientAssertionResult::Expired;
    const int64_t exp = payload["exp"].asInt64();
    if (exp <= nowSecs)
        return ClientAssertionResult::Expired;
    if (maxLifetimeSecs > 0 && (exp - nowSecs) > maxLifetimeSecs)
        return ClientAssertionResult::LifetimeTooLong;

    if (payload.isMember("nbf"))
    {
        if (!payload["nbf"].isNumeric())
            return ClientAssertionResult::MalformedJwt;
        if (payload["nbf"].asInt64() > nowSecs)
            return ClientAssertionResult::NotYetValid;
    }

    if (payload.isMember("iat"))
    {
        if (!payload["iat"].isNumeric())
            return ClientAssertionResult::MalformedJwt;
        if (payload["iat"].asInt64() > nowSecs + 60)
            return ClientAssertionResult::IssuedInFuture;
    }

    if (!payload.isMember("jti") || !payload["jti"].isString() || payload["jti"].asString().empty())
        return ClientAssertionResult::MissingJti;
    outJti = payload["jti"].asString();
    outExp = exp;
    return ClientAssertionResult::Ok;
}

ClientAssertionResult ClientAssertionVerifier::verify(
  const std::string &assertionType,
  const std::string &assertion,
  const std::string &expectedClientId,
  const std::string &clientJwksJson,
  const std::vector<std::string> &allowedAudiences,
  int64_t nowSecs,
  int64_t maxLifetimeSecs
) const
{
    std::string jti;
    int64_t exp = 0;
    const auto pre = verifyWithoutReplay(
      assertionType,
      assertion,
      expectedClientId,
      clientJwksJson,
      allowedAudiences,
      nowSecs,
      maxLifetimeSecs,
      jti,
      exp
    );
    if (pre != ClientAssertionResult::Ok)
        return pre;

    if (replayCache_ && !replayCache_->consume(expectedClientId, jti, exp, nowSecs))
        return ClientAssertionResult::JtiReplayed;

    return ClientAssertionResult::Ok;
}

void ClientAssertionVerifier::verifyAsync(
  const std::string &assertionType,
  const std::string &assertion,
  const std::string &expectedClientId,
  const std::string &clientJwksJson,
  const std::vector<std::string> &allowedAudiences,
  int64_t nowSecs,
  std::function<void(ClientAssertionResult)> &&cb,
  int64_t maxLifetimeSecs
) const
{
    auto sharedCb = std::make_shared<std::function<void(ClientAssertionResult)>>(std::move(cb));
    std::string jti;
    int64_t exp = 0;
    const auto pre = verifyWithoutReplay(
      assertionType,
      assertion,
      expectedClientId,
      clientJwksJson,
      allowedAudiences,
      nowSecs,
      maxLifetimeSecs,
      jti,
      exp
    );
    if (pre != ClientAssertionResult::Ok)
    {
        if (*sharedCb)
            (*sharedCb)(pre);
        return;
    }

    if (!replayCache_)
    {
        if (*sharedCb)
            (*sharedCb)(ClientAssertionResult::Ok);
        return;
    }

    replayCache_->consumeAsync(
      expectedClientId,
      jti,
      exp,
      nowSecs,
      [sharedCb](bool fresh) {
          if (!*sharedCb)
              return;
          (*sharedCb)(
            fresh ? ClientAssertionResult::Ok : ClientAssertionResult::JtiReplayed
          );
      }
    );
}

}  // namespace fulla::oauth2::protocol
