// tests/integration/token/SecurityRfcHardeningTest.cc
//
// Regression tests for P0/P1 security and RFC compliance fixes:
//   1. RFC 6749 2.3.1: HTTP Basic Auth URL-decodes client_id and client_secret.
//   2. RFC 6749 5.2: client_credentials and enforceClientAuthMethod 401 errors
//      include WWW-Authenticate (for Basic) and Cache-Control: no-store.
//   3. RFC 8628: device_authorization enforces allowedGrantTypes and guards
//      memory-mode getDbClient() safely without aborting.
//   4. RFC 9700 2.1.1: showLoginPage no longer defaults empty
//      code_challenge_method to "plain".

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/Utilities.h>
#include <fulla/drogon/controllers/DeviceAuthController.h>
#include <fulla/drogon/controllers/SessionController.h>
#include <fulla/drogon/controllers/TokenEndpointController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <json/json.h>

#include <future>
#include <memory>
#include <string>

using namespace drogon;

namespace
{

bool parseJsonBody(const HttpResponsePtr &resp, Json::Value &out)
{
    if (!resp)
        return false;
    const std::string body(resp->getBody());
    Json::CharReaderBuilder builder;
    const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errs;
    return reader->parse(body.data(), body.data() + body.size(), &out, &errs);
}

std::unique_ptr<OAuth2Plugin> makeMemoryPluginWithClients()
{
    auto plugin = std::make_unique<OAuth2Plugin>();
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["tokens"]["auth_code_ttl"] = 600;
    cfg["tokens"]["access_token_ttl"] = 3600;
    cfg["tokens"]["refresh_token_ttl"] = 86400;

    Json::Value basicClient;
    basicClient["client_type"] = "CONFIDENTIAL";
    basicClient["secret"] = "sec+ret/val=ue";
    basicClient["token_endpoint_auth_method"] = "client_secret_basic";
    basicClient["redirect_uri"] = "https://client.example.com/cb";
    basicClient["allowed_scopes"].append("openid");
    basicClient["allowed_scopes"].append("profile");
    basicClient["allowed_grant_types"].append("client_credentials");
    cfg["clients"]["cid+a/b=1"] = basicClient;

    Json::Value deviceClient;
    deviceClient["client_type"] = "PUBLIC";
    deviceClient["token_endpoint_auth_method"] = "none";
    deviceClient["allowed_scopes"].append("openid");
    deviceClient["allowed_grant_types"].append("urn:ietf:params:oauth:grant-type:device_code");
    cfg["clients"]["device-pub"] = deviceClient;

    plugin->initAndStart(cfg);
    return plugin;
}

std::string buildRfc6749BasicHeader(const std::string &clientId, const std::string &clientSecret)
{
    const std::string raw = ::drogon::utils::urlEncodeComponent(clientId) + ":" +
                            ::drogon::utils::urlEncodeComponent(clientSecret);
    return "Basic " + ::drogon::utils::base64Encode(raw);
}

}  // namespace

DROGON_TEST(Integration_P0_Security_BasicAuth_UrlDecodesSpecialChars)
{
    auto plugin = makeMemoryPluginWithClients();
    fulla::drogon::controllers::TokenEndpointController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. POST /oauth2/token with URL-encoded special chars in Basic Auth
    auto tokenReq = HttpRequest::newHttpRequest();
    tokenReq->setMethod(Post);
    tokenReq->setPath("/oauth2/token");
    tokenReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    tokenReq->addHeader("Authorization", buildRfc6749BasicHeader("cid+a/b=1", "sec+ret/val=ue"));
    tokenReq->setBody("grant_type=client_credentials&scope=openid");

    std::promise<HttpResponsePtr> tokenPromise;
    ctrl.token(tokenReq, [&tokenPromise](const HttpResponsePtr &r) {
        tokenPromise.set_value(r);
    });
    auto tokenResp = tokenPromise.get_future().get();
    REQUIRE(tokenResp != nullptr);
    CHECK(tokenResp->getStatusCode() == k200OK);

    Json::Value tokenJson;
    REQUIRE(parseJsonBody(tokenResp, tokenJson));
    REQUIRE(tokenJson.isMember("access_token"));
    const std::string accessToken = tokenJson["access_token"].asString();
    CHECK(!accessToken.empty());

    // 2. POST /oauth2/introspect with the same URL-encoded Basic Auth
    auto introspectReq = HttpRequest::newHttpRequest();
    introspectReq->setMethod(Post);
    introspectReq->setPath("/oauth2/introspect");
    introspectReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    introspectReq->addHeader(
      "Authorization", buildRfc6749BasicHeader("cid+a/b=1", "sec+ret/val=ue")
    );
    introspectReq->setParameter("token", accessToken);

    std::promise<HttpResponsePtr> introspectPromise;
    ctrl.introspect(introspectReq, [&introspectPromise](const HttpResponsePtr &r) {
        introspectPromise.set_value(r);
    });
    auto introspectResp = introspectPromise.get_future().get();
    REQUIRE(introspectResp != nullptr);
    CHECK(introspectResp->getStatusCode() == k200OK);
    Json::Value introspectJson;
    REQUIRE(parseJsonBody(introspectResp, introspectJson));
    CHECK(introspectJson["active"].asBool() == true);

    // 3. POST /oauth2/revoke with the same URL-encoded Basic Auth
    auto revokeReq = HttpRequest::newHttpRequest();
    revokeReq->setMethod(Post);
    revokeReq->setPath("/oauth2/revoke");
    revokeReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    revokeReq->addHeader("Authorization", buildRfc6749BasicHeader("cid+a/b=1", "sec+ret/val=ue"));
    revokeReq->setParameter("token", accessToken);

    std::promise<HttpResponsePtr> revokePromise;
    ctrl.revoke(revokeReq, [&revokePromise](const HttpResponsePtr &r) {
        revokePromise.set_value(r);
    });
    auto revokeResp = revokePromise.get_future().get();
    REQUIRE(revokeResp != nullptr);
    CHECK(revokeResp->getStatusCode() == k200OK);

    // 4. Re-introspect confirms token was actually revoked
    std::promise<HttpResponsePtr> introspect2Promise;
    ctrl.introspect(introspectReq, [&introspect2Promise](const HttpResponsePtr &r) {
        introspect2Promise.set_value(r);
    });
    auto introspect2Resp = introspect2Promise.get_future().get();
    REQUIRE(introspect2Resp != nullptr);
    Json::Value introspect2Json;
    REQUIRE(parseJsonBody(introspect2Resp, introspect2Json));
    CHECK(introspect2Json["active"].asBool() == false);
}

DROGON_TEST(Integration_P1_Security_ClientCredentials_InvalidClientSetsWwwAuthenticate)
{
    auto plugin = makeMemoryPluginWithClients();
    fulla::drogon::controllers::TokenEndpointController ctrl;
    ctrl.setPlugin(plugin.get());

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);
    req->setPath("/oauth2/token");
    req->setContentTypeCode(CT_APPLICATION_X_FORM);
    req->addHeader("Authorization", buildRfc6749BasicHeader("cid+a/b=1", "wrong-secret"));
    req->setBody("grant_type=client_credentials");

    std::promise<HttpResponsePtr> p;
    ctrl.token(req, [&p](const HttpResponsePtr &r) { p.set_value(r); });
    auto resp = p.get_future().get();
    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == k401Unauthorized);
    CHECK(resp->getHeader("WWW-Authenticate").find("Basic") == 0);
    CHECK(resp->getHeader("Cache-Control") == "no-store");

    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["error"].asString() == "invalid_client");
}

DROGON_TEST(Integration_P0_Security_DeviceAuth_EnforcesGrantAndMemorySafe)
{
    auto plugin = makeMemoryPluginWithClients();
    fulla::drogon::controllers::DeviceAuthController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. Client without device_code grant is rejected with unauthorized_client
    auto disallowedReq = HttpRequest::newHttpRequest();
    disallowedReq->setMethod(Post);
    disallowedReq->setPath("/oauth2/device_authorization");
    disallowedReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    disallowedReq->addHeader(
      "Authorization", buildRfc6749BasicHeader("cid+a/b=1", "sec+ret/val=ue")
    );
    disallowedReq->setBody("scope=openid");

    std::promise<HttpResponsePtr> p1;
    ctrl.deviceAuthorization(disallowedReq, [&p1](const HttpResponsePtr &r) { p1.set_value(r); });
    auto r1 = p1.get_future().get();
    REQUIRE(r1 != nullptr);
    Json::Value j1;
    REQUIRE(parseJsonBody(r1, j1));
    CHECK(j1["error"].asString() == "unauthorized_client");

    // 2. Allowed PUBLIC device client in memory mode returns 500 server_error
    //    instead of aborting on getDbClient().
    auto allowedReq = HttpRequest::newHttpRequest();
    allowedReq->setMethod(Post);
    allowedReq->setPath("/oauth2/device_authorization");
    allowedReq->setContentTypeCode(CT_APPLICATION_X_FORM);
    allowedReq->setBody("client_id=device-pub&scope=openid");

    std::promise<HttpResponsePtr> p2;
    ctrl.deviceAuthorization(allowedReq, [&p2](const HttpResponsePtr &r) { p2.set_value(r); });
    auto r2 = p2.get_future().get();
    REQUIRE(r2 != nullptr);
    CHECK(r2->getStatusCode() == k500InternalServerError);
    Json::Value j2;
    REQUIRE(parseJsonBody(r2, j2));
    CHECK(j2["error"].asString() == "server_error");
}

DROGON_TEST(Integration_P0_Security_ShowLoginPage_DoesNotDefaultPlainPkce)
{
    fulla::drogon::controllers::SessionController ctrl;
    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);
    req->setPath("/login");
    req->setParameter("client_id", "fulla-portal");
    req->setParameter("redirect_uri", "http://127.0.0.1:5173/callback");
    req->setParameter("scope", "openid");
    req->setParameter("state", "12345678");
    req->setParameter("response_type", "code");

    std::promise<HttpResponsePtr> p;
    ctrl.showLoginPage(req, [&p](const HttpResponsePtr &r) { p.set_value(r); });
    auto resp = p.get_future().get();
    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == k200OK);
    const std::string html(resp->getBody());
    CHECK(html.find("value=\"plain\"") == std::string::npos);
}
