// OidcUpstreamAuthService.cc -- see the header's contract block.
//
// P2-1: generic OIDC-in federation for registry-configured upstreams. All
// upstream I/O goes through the injected transport seams; every continuation
// captures `self` (domain-service lifetime rule).

#ifdef WITH_SOCIAL

#include <fulla/identity/OidcUpstreamAuthService.h>

#include "AccountLinkFlow.h"

#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <sstream>

namespace fulla::identity
{

namespace
{
constexpr auto kDiscoveryTtl = std::chrono::minutes(10);

std::string trimmed(std::string s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.erase(s.begin());
    return s;
}

bool parseJson(const std::string &body, Json::Value &out)
{
    Json::CharReaderBuilder builder;
    std::string errs;
    std::istringstream stream(body);
    return Json::parseFromStream(builder, stream, &out, &errs);
}

// N5 (P1) fix: safe string extraction that never throws Json::LogicError when
// a remote IdP or config supplies an object/array/number/bool instead of string.
std::string jsonStringField(
  const Json::Value &obj,
  const char *key,
  const char *fallback = "")
{
    if (!obj.isObject() || !obj.isMember(key))
        return fallback;
    const Json::Value &v = obj[key];
    return v.isString() ? v.asString() : std::string(fallback);
}

bool isValidEndpointUrl(const std::string &url, bool requireHttps)
{
    if (url.empty())
        return false;
    for (unsigned char c : url)
    {
        if (c <= 0x20 || c == 0x7f)
            return false;
    }
    std::size_t hostStart = 0;
    if (url.rfind("https://", 0) == 0)
    {
        hostStart = 8;
    }
    else if (!requireHttps && url.rfind("http://", 0) == 0)
    {
        hostStart = 7;
    }
    else
    {
        return false;
    }
    const std::size_t slashPos = url.find('/', hostStart);
    const std::size_t hostLen =
      (slashPos == std::string::npos) ? (url.size() - hostStart) : (slashPos - hostStart);
    return hostLen > 0;
}

// Minimal application/x-www-form-urlencoded component escaping for URL
// building (authorize URL + nothing else; the token exchange goes through
// the transport seam as pre-encoded form fields).
std::string urlEscape(const std::string &value)
{
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3 / 2);
    for (unsigned char c : value)
    {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out += static_cast<char>(c);
        }
        else
        {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

bool base64UrlDecode(const std::string &in, std::string &out)
{
    static const int8_t kTable[128] = {
      -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
      -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
      -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1,
      52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
      -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
      15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
      -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
      41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1};
    out.clear();
    if (in.size() % 4 == 1)
        return false;
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char c : in)
    {
        if (c == '=')
            break;
        if (c >= 128 || kTable[c] < 0)
            return false;
        val = (val << 6) | static_cast<uint32_t>(kTable[c]);
        bits += 6;
        if (bits >= 0)
        {
            out.push_back(static_cast<char>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return true;
}

bool verifyUpstreamJwkSignature(
  const Json::Value &jwk,
  const std::string &alg,
  const std::string &signingInput,
  const std::string &signature)
{
    if (!jwk.isObject() || !jwk.isMember("kty") || !jwk["kty"].isString())
        return false;
    if (jwk.isMember("use") && (!jwk["use"].isString() || jwk["use"].asString() != "sig"))
        return false;
    if (jwk.isMember("alg") && (!jwk["alg"].isString() || jwk["alg"].asString() != alg))
        return false;

    const std::string kty = jwk["kty"].asString();
    EVP_PKEY *pkey = nullptr;

    if (alg == "RS256" && kty == "RSA")
    {
        if (!jwk.isMember("n") || !jwk["n"].isString() || !jwk.isMember("e") ||
            !jwk["e"].isString())
            return false;
        std::string nBytes, eBytes;
        if (!base64UrlDecode(jwk["n"].asString(), nBytes) || nBytes.empty() ||
            !base64UrlDecode(jwk["e"].asString(), eBytes) || eBytes.empty())
            return false;
        BIGNUM *bnN = BN_bin2bn(
          reinterpret_cast<const unsigned char *>(nBytes.data()),
          static_cast<int>(nBytes.size()), nullptr);
        BIGNUM *bnE = BN_bin2bn(
          reinterpret_cast<const unsigned char *>(eBytes.data()),
          static_cast<int>(eBytes.size()), nullptr);
        if (!bnN || !bnE || BN_num_bits(bnN) < 2048)
        {
            BN_free(bnN);
            BN_free(bnE);
            return false;
        }
        OSSL_PARAM_BLD *bld = OSSL_PARAM_BLD_new();
        if (bld && OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, bnN) == 1 &&
            OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, bnE) == 1)
        {
            OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(bld);
            if (params)
            {
                EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
                if (ctx && EVP_PKEY_fromdata_init(ctx) == 1)
                    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params);
                EVP_PKEY_CTX_free(ctx);
                OSSL_PARAM_free(params);
            }
        }
        OSSL_PARAM_BLD_free(bld);
        BN_free(bnN);
        BN_free(bnE);
        if (!pkey)
            return false;

        EVP_MD_CTX *mctx = EVP_MD_CTX_new();
        bool ok = false;
        if (mctx && EVP_DigestVerifyInit(mctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
            EVP_DigestVerifyUpdate(mctx, signingInput.data(), signingInput.size()) == 1)
        {
            ok = EVP_DigestVerifyFinal(
                   mctx, reinterpret_cast<const unsigned char *>(signature.data()),
                   signature.size()) == 1;
        }
        EVP_MD_CTX_free(mctx);
        EVP_PKEY_free(pkey);
        return ok;
    }

    if (alg == "ES256" && kty == "EC")
    {
        if (!jwk.isMember("crv") || !jwk["crv"].isString() || jwk["crv"].asString() != "P-256" ||
            !jwk.isMember("x") || !jwk["x"].isString() || !jwk.isMember("y") ||
            !jwk["y"].isString() || signature.size() != 64)
            return false;
        std::string xBytes, yBytes;
        if (!base64UrlDecode(jwk["x"].asString(), xBytes) || xBytes.size() != 32 ||
            !base64UrlDecode(jwk["y"].asString(), yBytes) || yBytes.size() != 32)
            return false;
        std::vector<unsigned char> uncompressed(65);
        uncompressed[0] = 0x04;
        std::copy(xBytes.begin(), xBytes.end(), uncompressed.begin() + 1);
        std::copy(yBytes.begin(), yBytes.end(), uncompressed.begin() + 33);

        OSSL_PARAM_BLD *bld = OSSL_PARAM_BLD_new();
        if (bld &&
            OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) ==
              1 &&
            OSSL_PARAM_BLD_push_octet_string(
              bld, OSSL_PKEY_PARAM_PUB_KEY, uncompressed.data(), uncompressed.size()) == 1)
        {
            OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(bld);
            if (params)
            {
                EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
                if (ctx && EVP_PKEY_fromdata_init(ctx) == 1)
                    EVP_PKEY_fromdata(ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params);
                EVP_PKEY_CTX_free(ctx);
                OSSL_PARAM_free(params);
            }
        }
        OSSL_PARAM_BLD_free(bld);
        if (!pkey)
            return false;

        BIGNUM *r = BN_bin2bn(reinterpret_cast<const unsigned char *>(signature.data()), 32, nullptr);
        BIGNUM *s =
          BN_bin2bn(reinterpret_cast<const unsigned char *>(signature.data() + 32), 32, nullptr);
        ECDSA_SIG *ecSig = ECDSA_SIG_new();
        if (!r || !s || !ecSig || ECDSA_SIG_set0(ecSig, r, s) != 1)
        {
            if (ecSig)
                ECDSA_SIG_free(ecSig);
            else
            {
                BN_free(r);
                BN_free(s);
            }
            EVP_PKEY_free(pkey);
            return false;
        }
        int derLen = i2d_ECDSA_SIG(ecSig, nullptr);
        std::vector<unsigned char> der(derLen > 0 ? static_cast<size_t>(derLen) : 0);
        if (derLen > 0)
        {
            unsigned char *derPtr = der.data();
            i2d_ECDSA_SIG(ecSig, &derPtr);
        }
        ECDSA_SIG_free(ecSig);

        EVP_MD_CTX *mctx = EVP_MD_CTX_new();
        bool ok = false;
        if (!der.empty() && mctx &&
            EVP_DigestVerifyInit(mctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
            EVP_DigestVerifyUpdate(mctx, signingInput.data(), signingInput.size()) == 1)
        {
            ok = EVP_DigestVerifyFinal(mctx, der.data(), der.size()) == 1;
        }
        EVP_MD_CTX_free(mctx);
        EVP_PKEY_free(pkey);
        return ok;
    }

    return false;
}

bool verifyWithJwksJson(
  const std::string &jwksJson,
  const std::string &alg,
  const std::string &kid,
  const std::string &signingInput,
  const std::string &signature,
  bool &matchedKid)
{
    matchedKid = false;
    Json::Value doc;
    if (!parseJson(jwksJson, doc) || !doc.isObject() || !doc.isMember("keys") ||
        !doc["keys"].isArray())
        return false;
    for (const auto &jwk : doc["keys"])
    {
        if (!jwk.isObject())
            continue;
        if (!kid.empty())
        {
            if (!jwk.isMember("kid") || !jwk["kid"].isString() || jwk["kid"].asString() != kid)
                continue;
            matchedKid = true;
            if (verifyUpstreamJwkSignature(jwk, alg, signingInput, signature))
                return true;
        }
        else if (verifyUpstreamJwkSignature(jwk, alg, signingInput, signature))
        {
            return true;
        }
    }
    return false;
}

struct ParsedIdToken
{
    std::string alg;
    std::string kid;
    std::string signingInput;
    std::string signature;
    std::string sub;
};

bool parseAndValidateIdTokenClaims(
  const std::string &idToken,
  const UpstreamProviderRecord &record,
  const std::string &expectedNonce,
  ParsedIdToken &out)
{
    const size_t dot1 = idToken.find('.');
    if (dot1 == std::string::npos || dot1 == 0)
        return false;
    const size_t dot2 = idToken.find('.', dot1 + 1);
    if (dot2 == std::string::npos || dot2 == dot1 + 1 || dot2 + 1 == idToken.size() ||
        idToken.find('.', dot2 + 1) != std::string::npos)
        return false;

    const std::string headerB64 = idToken.substr(0, dot1);
    const std::string payloadB64 = idToken.substr(dot1 + 1, dot2 - dot1 - 1);
    const std::string sigB64 = idToken.substr(dot2 + 1);

    std::string headerStr, payloadStr;
    if (!base64UrlDecode(headerB64, headerStr) || !base64UrlDecode(payloadB64, payloadStr) ||
        !base64UrlDecode(sigB64, out.signature))
        return false;

    Json::Value header, payload;
    if (!parseJson(headerStr, header) || !header.isObject() ||
        !parseJson(payloadStr, payload) || !payload.isObject())
        return false;

    if (header.isMember("crit"))
        return false;
    out.alg = jsonStringField(header, "alg");
    if (out.alg != "RS256" && out.alg != "ES256")
        return false;
    out.kid = jsonStringField(header, "kid");
    out.signingInput = headerB64 + "." + payloadB64;

    // iss check (OIDC Core §3.1.3.7)
    const std::string expectedIss = trimmed(record.issuer);
    const std::string actualIss = jsonStringField(payload, "iss");
    if (!expectedIss.empty() && actualIss != expectedIss)
        return false;

    // aud & azp check (OIDC Core §3.1.3.7)
    if (!payload.isMember("aud"))
        return false;
    bool audOk = false;
    bool multiAud = false;
    if (payload["aud"].isString())
    {
        audOk = (payload["aud"].asString() == record.clientId);
    }
    else if (payload["aud"].isArray())
    {
        multiAud = payload["aud"].size() > 1;
        for (const auto &a : payload["aud"])
        {
            if (a.isString() && a.asString() == record.clientId)
            {
                audOk = true;
                break;
            }
        }
    }
    if (!audOk)
        return false;
    if (multiAud && jsonStringField(payload, "azp") != record.clientId)
        return false;

    // exp / nbf time checks (60s clock skew)
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (!payload.isMember("exp") || !payload["exp"].isIntegral())
        return false;
    if (payload["exp"].asInt64() <= now - 60)
        return false;
    if (payload.isMember("nbf") && payload["nbf"].isIntegral() &&
        payload["nbf"].asInt64() > now + 60)
        return false;

    // nonce binding (OIDC Core §3.1.3.7)
    if (!expectedNonce.empty())
    {
        if (jsonStringField(payload, "nonce") != expectedNonce)
            return false;
    }

    out.sub = jsonStringField(payload, "sub");
    return !out.sub.empty();
}
}  // namespace

OidcUpstreamAuthService::OidcUpstreamAuthService(
  std::shared_ptr<ISocialAccountRepository> accountRepo,
  bool autoCreate,
  HttpGet httpGet,
  HttpPostForm httpPostForm)
    : accountRepo_(std::move(accountRepo)),
      autoCreate_(autoCreate),
      httpGet_(std::move(httpGet)),
      httpPostForm_(std::move(httpPostForm))
{
}

void OidcUpstreamAuthService::resolveEndpoints(
  const UpstreamProviderRecord &record,
  std::function<void(bool ok, OidcEndpoints endpoints)> &&cb)
{
    OidcEndpoints endpoints;
    // 1) endpoint_overrides: any of the three keys may be pinned; the rest
    //    still come from discovery.
    Json::Value overrides;
    if (!record.endpointOverrides.empty())
    {
        parseJson(record.endpointOverrides, overrides);
    }
    endpoints.authorize = jsonStringField(overrides, "authorize");
    endpoints.token = jsonStringField(overrides, "token");
    endpoints.userinfo = jsonStringField(overrides, "userinfo");
    endpoints.jwksUri = jsonStringField(overrides, "jwks_uri");
    if (!endpoints.authorize.empty() && !endpoints.token.empty() && !endpoints.userinfo.empty())
    {
        cb(true, endpoints);
        return;
    }

    // 2) Discovery (cached per issuer).
    const std::string issuer = trimmed(record.issuer);
    {
        std::unique_lock<std::mutex> lock(discoveryMutex_);
        auto it = discoveryCache_.find(issuer);
        if (it != discoveryCache_.end() && it->second.valid &&
            std::chrono::steady_clock::now() - it->second.fetchedAt < kDiscoveryTtl)
        {
            const auto cached = it->second.endpoints;
            lock.unlock();
            if (endpoints.authorize.empty())
                endpoints.authorize = cached.authorize;
            if (endpoints.token.empty())
                endpoints.token = cached.token;
            if (endpoints.userinfo.empty())
                endpoints.userinfo = cached.userinfo;
            if (endpoints.jwksUri.empty())
                endpoints.jwksUri = cached.jwksUri;
            cb(!endpoints.authorize.empty() && !endpoints.token.empty() && !endpoints.userinfo.empty(),
               endpoints);
            return;
        }
    }

    const bool requireHttps = issuer.rfind("https://", 0) == 0;
    auto self = shared_from_this();
    httpGet_(issuer + "/.well-known/openid-configuration", "",
             [self, issuer, requireHttps, endpoints, cb = std::move(cb)](
               bool ok, int status, std::string body) mutable {
                 OidcEndpoints merged = endpoints;
                 try
                 {
                     if (ok && status == 200)
                     {
                         Json::Value doc;
                         if (parseJson(body, doc) &&
                             jsonStringField(doc, "issuer") == issuer)
                         {
                             OidcEndpoints discovered;
                             discovered.authorize = jsonStringField(doc, "authorization_endpoint");
                             discovered.token = jsonStringField(doc, "token_endpoint");
                             discovered.userinfo = jsonStringField(doc, "userinfo_endpoint");
                             const std::string rawJwksUri = jsonStringField(doc, "jwks_uri");
                             if (isValidEndpointUrl(rawJwksUri, requireHttps))
                                 discovered.jwksUri = rawJwksUri;
                             const bool validUrls =
                               isValidEndpointUrl(discovered.authorize, requireHttps) &&
                               isValidEndpointUrl(discovered.token, requireHttps) &&
                               isValidEndpointUrl(discovered.userinfo, requireHttps);
                             if (validUrls)
                             {
                                 {
                                     std::lock_guard<std::mutex> lock(self->discoveryMutex_);
                                     CachedDiscovery &entry = self->discoveryCache_[issuer];
                                     entry.endpoints = discovered;
                                     entry.valid = true;
                                     entry.fetchedAt = std::chrono::steady_clock::now();
                                 }
                                 if (merged.authorize.empty())
                                     merged.authorize = discovered.authorize;
                                 if (merged.token.empty())
                                     merged.token = discovered.token;
                                 if (merged.userinfo.empty())
                                     merged.userinfo = discovered.userinfo;
                                 if (merged.jwksUri.empty())
                                     merged.jwksUri = discovered.jwksUri;
                             }
                         }
                     }
                 }
                 catch (...)
                 {
                     // Never let JSON/parsing exceptions escape into the event loop.
                     cb(false, OidcEndpoints{});
                     return;
                 }
                 const bool complete = !merged.authorize.empty() && !merged.token.empty() &&
                                       !merged.userinfo.empty();
                 // Identity layer is logging-free by design (no drogon/
                 // trantor dependency): failure travels through the callback.
                 cb(complete, merged);
             });
}

std::string OidcUpstreamAuthService::buildAuthorizeUrl(
  const UpstreamProviderRecord &record,
  const OidcEndpoints &endpoints,
  const std::string &redirectUri,
  const std::string &state)
{
    return buildAuthorizeUrlWithSecurity(record, endpoints, redirectUri, state, "", "");
}

std::string OidcUpstreamAuthService::buildAuthorizeUrlWithSecurity(
  const UpstreamProviderRecord &record,
  const OidcEndpoints &endpoints,
  const std::string &redirectUri,
  const std::string &state,
  const std::string &nonce,
  const std::string &codeChallenge)
{
    if (endpoints.authorize.empty() || state.empty() || redirectUri.empty())
        return "";
    std::string url =
      endpoints.authorize + "?response_type=code&client_id=" + urlEscape(record.clientId) +
      "&redirect_uri=" + urlEscape(redirectUri) +
      "&scope=" + urlEscape(record.scopes.empty() ? "openid profile email" : record.scopes) +
      "&state=" + urlEscape(state);
    if (!nonce.empty())
        url += "&nonce=" + urlEscape(nonce);
    if (!codeChallenge.empty())
        url += "&code_challenge=" + urlEscape(codeChallenge) + "&code_challenge_method=S256";
    return url;
}

bool OidcUpstreamAuthService::mapClaims(const std::string &claimsMappingJson,
                                        const std::string &userinfoBody,
                                        UpstreamIdentity &out)
{
    Json::Value userinfo;
    if (!parseJson(userinfoBody, userinfo))
        return false;

    // Spec defaults; an explicit mapping row overrides any of them.
    Json::Value mapping;
    if (!claimsMappingJson.empty())
    {
        parseJson(claimsMappingJson, mapping);  // invalid JSON falls back to defaults
    }
    const auto claim = [&](const char *slot, const char *defaultClaim) -> std::string {
        const std::string source = jsonStringField(mapping, slot, defaultClaim);
        return jsonStringField(userinfo, source.c_str());
    };

    out.subject = claim("sub", "sub");
    out.email = claim("email", "email");
    out.username = claim("username", "preferred_username");
    out.displayName = claim("name", "name");
    out.emailVerified = false;
    if (!out.email.empty() && userinfo.isMember("email_verified"))
    {
        const auto &ev = userinfo["email_verified"];
        if (ev.isBool())
            out.emailVerified = ev.asBool();
        else if (ev.isString())
            out.emailVerified = (ev.asString() == "true");
    }
    if (out.username.empty())
        out.username = out.subject;  // seed fallback; AccountLinkFlow suffixes collisions
    return !out.subject.empty();
}

void OidcUpstreamAuthService::verifyIdTokenWithJwks(
  const std::string &jwksUri,
  const std::string &alg,
  const std::string &kid,
  const std::string &signingInput,
  const std::string &signature,
  bool allowRefresh,
  std::function<void(bool)> &&cb)
{
    auto sharedCb = std::make_shared<std::function<void(bool)>>(std::move(cb));
    if (jwksUri.empty())
    {
        (*sharedCb)(false);
        return;
    }

    std::string cachedJson;
    if (allowRefresh)
    {
        std::lock_guard<std::mutex> lock(jwksMutex_);
        auto it = jwksCache_.find(jwksUri);
        if (it != jwksCache_.end() &&
            std::chrono::steady_clock::now() - it->second.fetchedAt < kDiscoveryTtl)
        {
            cachedJson = it->second.jwksJson;
        }
    }
    if (!cachedJson.empty())
    {
        bool matchedKid = false;
        if (verifyWithJwksJson(cachedJson, alg, kid, signingInput, signature, matchedKid))
        {
            (*sharedCb)(true);
            return;
        }
        // If the kid wasn't in the cached keyset, fall through to refresh JWKS once.
        if (matchedKid)
        {
            (*sharedCb)(false);
            return;
        }
    }

    auto self = shared_from_this();
    httpGet_(jwksUri, "",
             [self, jwksUri, alg, kid, signingInput, signature, sharedCb](
               bool ok, int status, std::string body) {
                 if (!ok || status != 200 || body.empty())
                 {
                     (*sharedCb)(false);
                     return;
                 }
                 {
                     std::lock_guard<std::mutex> lock(self->jwksMutex_);
                     self->jwksCache_[jwksUri] = {body, std::chrono::steady_clock::now()};
                 }
                 bool matchedKid = false;
                 (*sharedCb)(
                   verifyWithJwksJson(body, alg, kid, signingInput, signature, matchedKid));
             });
}

void OidcUpstreamAuthService::login(const UpstreamProviderRecord &record,
                                    const OidcEndpoints &endpoints,
                                    const std::string &redirectUri,
                                    const std::string &code,
                                    std::function<void(LoginResult)> &&cb)
{
    loginWithSecurity(record, endpoints, redirectUri, code, "", "", std::move(cb));
}

void OidcUpstreamAuthService::loginWithSecurity(const UpstreamProviderRecord &record,
                                                const OidcEndpoints &endpoints,
                                                const std::string &redirectUri,
                                                const std::string &code,
                                                const std::string &expectedNonce,
                                                const std::string &codeVerifier,
                                                std::function<void(LoginResult)> &&cb)
{
    auto sharedCb = std::make_shared<std::function<void(LoginResult)>>(std::move(cb));
    if (!accountRepo_ || endpoints.token.empty() || endpoints.userinfo.empty())
    {
        LoginResult result;
        result.errorCode = "INTERNAL_ERROR";
        (*sharedCb)(std::move(result));
        return;
    }

    std::vector<std::pair<std::string, std::string>> form = {
      {"grant_type", "authorization_code"},
      {"code", code},
      {"redirect_uri", redirectUri},
      {"client_id", record.clientId},
      {"client_secret", record.clientSecret}};
    if (!codeVerifier.empty())
        form.emplace_back("code_verifier", codeVerifier);

    auto self = shared_from_this();
    httpPostForm_(endpoints.token, form,
                  [self, record, endpoints, expectedNonce, sharedCb](
                    bool ok, int status, std::string body) mutable {
                      try
                      {
                          if (!ok || status != 200)
                          {
                              LoginResult result;
                              result.errorCode = "NET_CONNECTION_FAILED";
                              (*sharedCb)(std::move(result));
                              return;
                          }
                          Json::Value token;
                          if (!parseJson(body, token))
                          {
                              LoginResult result;
                              result.errorCode = "NET_CONNECTION_FAILED";
                              (*sharedCb)(std::move(result));
                              return;
                          }
                          const std::string accessToken = jsonStringField(token, "access_token");
                          if (accessToken.empty())
                          {
                              LoginResult result;
                              result.errorCode = "NET_CONNECTION_FAILED";
                              (*sharedCb)(std::move(result));
                              return;
                          }

                          const std::string idToken = jsonStringField(token, "id_token");
                          if (!idToken.empty())
                          {
                              ParsedIdToken parsed;
                              if (!parseAndValidateIdTokenClaims(
                                    idToken, record, expectedNonce, parsed))
                              {
                                  LoginResult result;
                                  result.errorCode = "AUTH_TOKEN_INVALID";
                                  (*sharedCb)(std::move(result));
                                  return;
                              }
                              if (endpoints.jwksUri.empty())
                              {
                                  // Fail closed: an ID token MUST be signature-verified against
                                  // the issuer's JWKS before trusting its claims.
                                  LoginResult result;
                                  result.errorCode = "AUTH_TOKEN_INVALID";
                                  (*sharedCb)(std::move(result));
                                  return;
                              }
                              self->verifyIdTokenWithJwks(
                                endpoints.jwksUri, parsed.alg, parsed.kid, parsed.signingInput,
                                parsed.signature, true,
                                [self, record, endpoints, accessToken, sub = parsed.sub,
                                 sharedCb](bool sigOk) {
                                    if (!sigOk)
                                    {
                                        LoginResult result;
                                        result.errorCode = "AUTH_TOKEN_INVALID";
                                        (*sharedCb)(std::move(result));
                                        return;
                                    }
                                    self->fetchUserinfoVerified(
                                      record, endpoints, accessToken, sub, sharedCb);
                                });
                              return;
                          }

                          self->fetchUserinfoVerified(record, endpoints, accessToken, "", sharedCb);
                      }
                      catch (...)
                      {
                          LoginResult result;
                          result.errorCode = "NET_CONNECTION_FAILED";
                          (*sharedCb)(std::move(result));
                      }
                  });
}

void OidcUpstreamAuthService::fetchUserinfo(
  const UpstreamProviderRecord &record,
  const OidcEndpoints &endpoints,
  const std::string &accessToken,
  std::shared_ptr<std::function<void(LoginResult)>> sharedCb)
{
    fetchUserinfoVerified(record, endpoints, accessToken, "", std::move(sharedCb));
}

void OidcUpstreamAuthService::fetchUserinfoVerified(
  const UpstreamProviderRecord &record,
  const OidcEndpoints &endpoints,
  const std::string &accessToken,
  const std::string &expectedSub,
  std::shared_ptr<std::function<void(LoginResult)>> sharedCb)
{
    auto self = shared_from_this();
    httpGet_(endpoints.userinfo, accessToken,
             [self, record, expectedSub, sharedCb](bool ok, int status, std::string body) mutable {
                 try
                 {
                     if (!ok || status != 200)
                     {
                         LoginResult result;
                         result.errorCode = "NET_CONNECTION_FAILED";
                         (*sharedCb)(std::move(result));
                         return;
                     }
                     UpstreamIdentity identity;
                     if (!mapClaims(record.claimsMapping, body, identity))
                     {
                         LoginResult result;
                         result.errorCode = "VALIDATION_INVALID_INPUT";
                         (*sharedCb)(std::move(result));
                         return;
                     }
                     // OIDC Core §5.3.4: userinfo sub MUST match id_token sub.
                     if (!expectedSub.empty() && identity.subject != expectedSub)
                     {
                         LoginResult result;
                         result.errorCode = "AUTH_TOKEN_INVALID";
                         (*sharedCb)(std::move(result));
                         return;
                     }
                     social_detail::resolveOrCreateAccountWithEmailStatus(
                       self->accountRepo_,
                       self->autoCreate_,
                       record.providerKey,
                       identity.subject,
                       identity.username,
                       identity.email,
                       identity.emailVerified,
                       [sharedCb](int32_t userId, const std::string &username, bool isNewUser,
                                  const std::string &publicSub) {
                           LoginResult result;
                           result.userId = userId;
                           result.username = username;
                           result.isNewUser = isNewUser;
                           result.publicSub = publicSub;
                           (*sharedCb)(std::move(result));
                       },
                       [sharedCb](std::string errorCode) {
                           LoginResult result;
                           result.errorCode = std::move(errorCode);
                           (*sharedCb)(std::move(result));
                       });
                 }
                 catch (...)
                 {
                     LoginResult result;
                     result.errorCode = "NET_CONNECTION_FAILED";
                     (*sharedCb)(std::move(result));
                 }
             });
}

}  // namespace fulla::identity

#endif  // WITH_SOCIAL
