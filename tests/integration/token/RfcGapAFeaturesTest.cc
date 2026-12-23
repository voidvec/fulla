// tests/integration/token/RfcGapAFeaturesTest.cc
//
// Functional & regression tests for Gap A RFC compliance features:
//   - RFC 9207: authorization_response_iss_parameter_supported in both
//     RFC 8414 metadata and OIDC discovery documents.
//   - RFC 9207: iss query parameter included on authorization redirects.
//   - RFC 6750 2.2 + OIDC Core 5.3.1: OAuth2AuthFilter accepts form-encoded
//     access_token on POST /oauth2/userinfo while rejecting GET query tokens.

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/Utilities.h>
#include <fulla/drogon/controllers/AuthorizationEndpointController.h>
#include <fulla/drogon/controllers/DiscoveryController.h>
#include <fulla/drogon/filters/OAuth2AuthFilter.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <json/json.h>

#include <chrono>
#include <future>
#include <memory>
#include <string>

using namespace drogon;

namespace
{

bool parseJson(const HttpResponsePtr &resp, Json::Value &out)
{
    if (!resp)
        return false;
    const std::string body(resp->getBody());
    Json::CharReaderBuilder builder;
    const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errs;
    return reader->parse(body.data(), body.data() + body.size(), &out, &errs);
}

std::unique_ptr<OAuth2Plugin> makeGapAMemoryPlugin()
{
    auto plugin = std::make_unique<OAuth2Plugin>();
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["tokens"]["auth_code_ttl"] = 600;
    cfg["tokens"]["access_token_ttl"] = 3600;
    cfg["tokens"]["refresh_token_ttl"] = 86400;

    Json::Value client;
    client["client_type"] = "PUBLIC";
    client["token_endpoint_auth_method"] = "none";
    client["redirect_uri"] = "https://rp.example.com/callback";
    client["allowed_scopes"].append("openid");
    client["allowed_scopes"].append("profile");
    cfg["clients"]["gap-a-client"] = client;

    plugin->initAndStart(cfg);
    return plugin;
}

}  // namespace

DROGON_TEST(Integration_P0_Rfc9207_Discovery_AdvertisesIssParameterSupported)
{
    auto plugin = makeGapAMemoryPlugin();
    fulla::drogon::controllers::DiscoveryController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. RFC 8414 /.well-known/oauth-authorization-server
    auto metaReq = HttpRequest::newHttpRequest();
    metaReq->setMethod(Get);
    metaReq->setPath("/.well-known/oauth-authorization-server");
    std::promise<HttpResponsePtr> pMeta;
    ctrl.metadata(metaReq, [&pMeta](const HttpResponsePtr &r) { pMeta.set_value(r); });
    auto metaResp = pMeta.get_future().get();
    REQUIRE(metaResp != nullptr);
    CHECK(metaResp->getStatusCode() == k200OK);
    Json::Value metaJson;
    REQUIRE(parseJson(metaResp, metaJson));
    CHECK(metaJson["authorization_response_iss_parameter_supported"].asBool() == true);

    // 2. OIDC Discovery /.well-known/openid-configuration
    auto oidcReq = HttpRequest::newHttpRequest();
    oidcReq->setMethod(Get);
    oidcReq->setPath("/.well-known/openid-configuration");
    std::promise<HttpResponsePtr> pOidc;
    ctrl.oidcDiscovery(oidcReq, [&pOidc](const HttpResponsePtr &r) { pOidc.set_value(r); });
    auto oidcResp = pOidc.get_future().get();
    REQUIRE(oidcResp != nullptr);
    CHECK(oidcResp->getStatusCode() == k200OK);
    Json::Value oidcJson;
    REQUIRE(parseJson(oidcResp, oidcJson));
    CHECK(oidcJson["authorization_response_iss_parameter_supported"].asBool() == true);
}

DROGON_TEST(Integration_P0_Rfc9207_AuthorizeErrorRedirect_IncludesIssParameter)
{
    auto plugin = makeGapAMemoryPlugin();
    fulla::drogon::controllers::AuthorizationEndpointController ctrl;
    ctrl.setPlugin(plugin.get());

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);
    req->setPath("/oauth2/authorize");
    req->setParameter("response_type", "code");
    req->setParameter("client_id", "gap-a-client");
    req->setParameter("redirect_uri", "https://rp.example.com/callback");
    req->setParameter("scope", "openid");
    req->setParameter("state", "12345678");
    req->setParameter("prompt", "none");

    std::promise<HttpResponsePtr> p;
    ctrl.authorize(req, [&p](const HttpResponsePtr &r) { p.set_value(r); });
    auto resp = p.get_future().get();
    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == k302Found);

    const std::string location = resp->getHeader("Location");
    CHECK(location.find("error=login_required") != std::string::npos);
    CHECK(location.find("state=12345678") != std::string::npos);

    const std::string expectedIss =
      "iss=" + ::drogon::utils::urlEncodeComponent(plugin->getIssuer());
    CHECK(location.find(expectedIss) != std::string::npos);
}

DROGON_TEST(Integration_P0_Rfc6750_OAuth2AuthFilter_AcceptsPostUserinfoFormToken)
{
    auto plugin = makeGapAMemoryPlugin();
    const std::string rawToken = "gap-a-form-bearer-token-value";
    fulla::oauth2::model::OAuth2AccessToken at;
    at.token = fulla::drogon::utils::hashToken(rawToken);
    at.clientId = "gap-a-client";
    at.userId = "sub-user-123";
    at.scope = "openid profile";
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();
    at.issuedAt = now;
    at.notBefore = now;
    at.expiresAt = now + 3600;
    at.issuer = plugin->getIssuer();

    std::promise<void> saved;
    plugin->saveAccessToken(at, [&saved]() { saved.set_value(); });
    saved.get_future().get();

    fulla::drogon::filters::OAuth2AuthFilter filter;
    filter.setPlugin(plugin.get());

    // 1. POST /oauth2/userinfo with form-encoded access_token passes filter
    auto postReq = HttpRequest::newHttpRequest();
    postReq->setMethod(Post);
    postReq->setPath("/oauth2/userinfo");
    postReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    postReq->setBody("access_token=" + rawToken);

    std::promise<bool> postPassed;
    filter.doFilter(
      postReq,
      [&postPassed](const HttpResponsePtr &) { postPassed.set_value(false); },
      [&postPassed]() { postPassed.set_value(true); }
    );
    CHECK(postPassed.get_future().get() == true);
    CHECK(postReq->getAttributes()->get<std::string>("userId") == "sub-user-123");
    CHECK(postReq->getAttributes()->get<std::string>("scope") == "openid profile");

    // 2. GET /oauth2/userinfo with query access_token is rejected (RFC 9700)
    auto getReq = HttpRequest::newHttpRequest();
    getReq->setMethod(Get);
    getReq->setPath("/oauth2/userinfo");
    // Drogon's HttpRequest has no public setQuery() setter; setParameter()
    // still verifies GET /oauth2/userinfo never accepts query/param tokens.
    getReq->setParameter("access_token", rawToken);

    std::promise<HttpResponsePtr> getDenied;
    filter.doFilter(
      getReq,
      [&getDenied](const HttpResponsePtr &r) { getDenied.set_value(r); },
      [&getDenied]() { getDenied.set_value(nullptr); }
    );
    auto getResp = getDenied.get_future().get();
    REQUIRE(getResp != nullptr);
    CHECK(getResp->getStatusCode() == k401Unauthorized);
}
