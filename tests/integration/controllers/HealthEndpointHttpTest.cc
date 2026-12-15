// tests/integration/controllers/HealthEndpointHttpTest.cc
//
// HTTP integration tests for the health endpoints
// (libs/drogon/src/controllers/HealthController.cc, 150 LOC, partially
// covered). These are MEMORY-SAFE -- they run in every CI leg (Windows
// memory-mode included) because the health routes do not require auth and
// the liveness/basic-health paths do not touch the DB.
//
// Route map (HealthController.h):
//   GET /health        -> health()      (plugin storage_type in body; no DB call)
//   GET /health/live   -> healthLive()  (always 200, pure metadata)
//   GET /health/ready  -> healthReady() (DB + Redis probe; under memory mode
//                          HealthController guards getDbClient() with a
//                          storage-type check and returns 200 with
//                          database/redis = "not_configured" instead of 503)

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>

#include "HttpTestClient.h"
#include <fulla/common/config/ConfigManager.h>
#include <fulla/drogon/controllers/HealthController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include <cstdlib>
#include <memory>
#include <string>

using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendGet;
using fulla::test::http::serverReachable;
using fulla::test::http::statusIs;

// /health/live is the cheapest reachability probe and the only health route
// that is guaranteed 200 with no side effects. serverReachable() in the
// shared header already uses it.
DROGON_TEST(Integration_P0_Health_Live_Returns200OkStatus)
{
    // No skip guard: /health/live is always available once the app is up, in
    // every storage mode. The serverReachable() probe inside sendGet's client
    // construction is implicit; if the server truly isn't up, sendGet returns
    // nullptr and the REQUIRE surfaces it.
    auto resp = sendGet("/health/live");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["status"].asString() == "ok");
}

// /health (basic) returns 200 with the plugin's storage_type in the body.
// Memory-safe: it only reads plugin->getStorageType(), no DB call.
DROGON_TEST(Integration_P0_Health_Basic_Returns200WithStorageType)
{
    auto resp = sendGet("/health");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["status"].asString() == "ok");
    CHECK(body.isMember("storage_type"));
    CHECK(body["database"].asString() == "connected");
}

// /health/ready branches on DB availability:
//  - Postgres configured + up     -> 200 {status:ok, database:connected, redis:connected}
//  - Postgres configured + down   -> 503 {status:unhealthy, database:disconnected}
//  - memory mode (no db_clients)  -> 200 {status:ok, database:not_configured, redis:not_configured}
//    (HealthController now guards getDbClient() with a storage-type check;
//     memory mode is intentionally-healthy, not degraded.)
// Assert the response shape for each environment.
DROGON_TEST(Integration_P1_Health_Ready_ReturnsPlausibleStatus)
{
    auto resp = sendGet("/health/ready");
    REQUIRE(resp != nullptr);

    if (!postgresAvailable())
    {
        // Memory mode: 200 with the not_configured shape (no longer crashes).
        CHECK(statusIs(resp, drogon::k200OK));
        Json::Value body;
        REQUIRE(parseJsonBody(resp, body));
        CHECK(body["status"].asString() == "ok");
        CHECK(body["database"].asString() == "not_configured");
        CHECK(body["redis"].asString() == "not_configured");
        return;
    }

    // Postgres mode: 200 (DB+Redis up) or 503 (DB down).
    const auto code = resp->getStatusCode();
    CHECK((code == drogon::k200OK || code == drogon::k503ServiceUnavailable));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body.isMember("status"));
    CHECK(body.isMember("database"));
}

// P3-5 H1: In HA mode (FULLA_HA_MODE=true), /health/ready MUST fail closed (503)
// if storage_type is memory instead of returning 200 ok.
DROGON_TEST(Integration_P0_Health_Ready_HaModeFailsClosedOnMemoryStorage)
{
    auto prevDotEnv = fulla::common::config::ConfigManager::getDotEnvForTesting();
    auto patched = prevDotEnv;
    patched.emplace_back("FULLA_HA_MODE", "true");
    fulla::common::config::ConfigManager::setDotEnvForTesting(patched);

    auto memPlugin = std::make_unique<::OAuth2Plugin>();
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "https://ha-health-test.example.test";
    memPlugin->initAndStart(cfg);

    fulla::drogon::controllers::HealthController ctrl;
    ctrl.setPlugin(memPlugin.get());

    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Get);
    req->setPath("/health/ready");
    drogon::HttpResponsePtr resp;
    ctrl.healthReady(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });

    fulla::common::config::ConfigManager::setDotEnvForTesting(prevDotEnv);
    memPlugin->shutdown();

    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == drogon::k503ServiceUnavailable);
    auto body = resp->getJsonObject();
    REQUIRE(body != nullptr);
    CHECK((*body)["status"].asString() == "unhealthy");
}
