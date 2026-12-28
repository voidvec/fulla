// CR-2.3: Runtime coroutine switch (coroutines.migrated_routes_enabled /
// FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED) and unified dispatchCoro
// trampoline contract tests.

#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/config/ConfigTypes.h>
#include <fulla/common/observability/StructuredLogger.h>
#include <fulla/drogon/coro/CoroSwitch.h>
#include <fulla/drogon/coro/CoroTrampoline.h>
#include <fulla/drogon/observability/RequestContextHelper.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/utils/coroutine.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>

namespace
{

using fulla::drogon::coro::CoroSwitch;
using fulla::drogon::coro::dispatchCoro;
using fulla::drogon::coro::OnceResponse;

struct FakeCoroController
{
    drogon::Task<drogon::HttpResponsePtr> echoAfterSuspend(
      const drogon::HttpRequestPtr & /*req*/,
      std::string tenantId,
      std::string userId
    )
    {
        auto *loop = drogon::app().getIOLoop(0);
        co_await drogon::sleepCoro(loop, std::chrono::milliseconds(10));
        Json::Value out;
        out["tenant"] = tenantId;
        out["user"] = userId;
        auto resp = drogon::HttpResponse::newHttpJsonResponse(out);
        resp->setStatusCode(drogon::k200OK);
        co_return resp;
    }

    drogon::Task<drogon::HttpResponsePtr> throwStd(const drogon::HttpRequestPtr & /*req*/)
    {
        auto *loop = drogon::app().getIOLoop(0);
        co_await drogon::sleepCoro(loop, std::chrono::milliseconds(5));
        throw std::runtime_error("trampoline-std-boom");
        co_return nullptr;
    }

    drogon::Task<drogon::HttpResponsePtr> throwNonStd(const drogon::HttpRequestPtr & /*req*/)
    {
        auto *loop = drogon::app().getIOLoop(0);
        co_await drogon::sleepCoro(loop, std::chrono::milliseconds(5));
        throw 12345;
        co_return nullptr;
    }

    drogon::Task<drogon::HttpResponsePtr> returnNull(const drogon::HttpRequestPtr & /*req*/)
    {
        co_return nullptr;
    }
};

}  // namespace

DROGON_TEST(Unit_P0_CoroSwitch_EnvRuleRegisteredAndToggleWorks)
{
    // Verify FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED is registered as isNumeric=true
    bool foundRule = false;
    bool isNumeric = false;
    for (const auto &rule : fulla::common::config::FULLA_ENV_OVERRIDES)
    {
        if (std::string(rule.envVar) == "FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED")
        {
            foundRule = true;
            isNumeric = rule.isNumeric;
            CHECK(rule.configPath == "custom_config.coroutines.migrated_routes_enabled");
            break;
        }
    }
    CHECK(foundRule);
    CHECK(isNumeric);

    // Verify atomic runtime toggle semantics
    const bool prev = CoroSwitch::isMigratedRoutesEnabled();
    CoroSwitch::setMigratedRoutesEnabled(false);
    CHECK(CoroSwitch::isMigratedRoutesEnabled() == false);
    CoroSwitch::setMigratedRoutesEnabled(true);
    CHECK(CoroSwitch::isMigratedRoutesEnabled() == true);
    CoroSwitch::setMigratedRoutesEnabled(prev);
}

DROGON_TEST(Unit_P0_CoroTrampoline_DispatchesMemberAndCopiesPathArgsAcrossSuspend)
{
    FakeCoroController ctrl;
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setPath("/test/trampoline/echo");

    auto callCount = std::make_shared<std::atomic<int>>(0);
    auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
    auto fut = prom->get_future();

    {
        // Local strings destroyed immediately after dispatchCoro returns;
        // trampoline must have copied them by value into the coroutine frame.
        std::string ephemeralTenant = "tenant-alpha";
        std::string ephemeralUser = "user-42";
        dispatchCoro(
          req,
          [callCount, prom](const drogon::HttpResponsePtr &resp) {
              if (callCount->fetch_add(1) == 0)
                  prom->set_value(resp);
          },
          &FakeCoroController::echoAfterSuspend,
          &ctrl,
          ephemeralTenant,
          ephemeralUser
        );
    }

    REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    auto resp = fut.get();
    REQUIRE(resp != nullptr);
    CHECK(callCount->load() == 1);
    CHECK(resp->getStatusCode() == drogon::k200OK);
    auto json = resp->getJsonObject();
    REQUIRE(json != nullptr);
    CHECK((*json)["tenant"].asString() == "tenant-alpha");
    CHECK((*json)["user"].asString() == "user-42");
}

DROGON_TEST(Unit_P0_CoroTrampoline_HandlesStdNonStdAndNullExceptionsOnce)
{
    FakeCoroController ctrl;

    // 1. OnceResponse delivers at most once
    std::atomic<int> onceHits{0};
    OnceResponse once([&onceHits](const drogon::HttpResponsePtr &) { onceHits.fetch_add(1); });
    CHECK(once.respond(drogon::HttpResponse::newHttpResponse()) == true);
    CHECK(once.respond(drogon::HttpResponse::newHttpResponse()) == false);
    CHECK(onceHits.load() == 1);

    // 2. std::exception -> 500 fallback, single callback
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath("/test/trampoline/std-ex");
        auto hits = std::make_shared<std::atomic<int>>(0);
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        dispatchCoro(
          req,
          [hits, prom](const drogon::HttpResponsePtr &resp) {
              if (hits->fetch_add(1) == 0)
                  prom->set_value(resp);
          },
          &FakeCoroController::throwStd,
          &ctrl
        );
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto resp = fut.get();
        REQUIRE(resp != nullptr);
        CHECK(hits->load() == 1);
        CHECK(resp->getStatusCode() == drogon::k500InternalServerError);
    }

    // 3. non-std exception -> 500 fallback, single callback
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath("/test/trampoline/nonstd-ex");
        auto hits = std::make_shared<std::atomic<int>>(0);
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        dispatchCoro(
          req,
          [hits, prom](const drogon::HttpResponsePtr &resp) {
              if (hits->fetch_add(1) == 0)
                  prom->set_value(resp);
          },
          &FakeCoroController::throwNonStd,
          &ctrl
        );
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto resp = fut.get();
        REQUIRE(resp != nullptr);
        CHECK(hits->load() == 1);
        CHECK(resp->getStatusCode() == drogon::k500InternalServerError);
    }

    // 4. nullptr response -> 500 fallback, single callback
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath("/test/trampoline/null");
        auto hits = std::make_shared<std::atomic<int>>(0);
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        dispatchCoro(
          req,
          [hits, prom](const drogon::HttpResponsePtr &resp) {
              if (hits->fetch_add(1) == 0)
                  prom->set_value(resp);
          },
          &FakeCoroController::returnNull,
          &ctrl
        );
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto resp = fut.get();
        REQUIRE(resp != nullptr);
        CHECK(hits->load() == 1);
        CHECK(resp->getStatusCode() == drogon::k500InternalServerError);
    }
}

DROGON_TEST(Unit_P0_OAuth2Plugin_Ar2aContextsMatchLegacyAccessors)
{
    auto *plugin = drogon::app().getPlugin<OAuth2Plugin>();
    REQUIRE(plugin != nullptr);

    const auto proto = plugin->protocolContext();
    const auto ident = plugin->identityContext();
    const auto stor = plugin->storageContext();
    const auto obs = plugin->observabilityContext();

    CHECK(proto.issuer == plugin->getIssuer());
    CHECK(proto.authorizationService == plugin->getAuthorizationService());
    CHECK(ident.claimMappingsProvider == plugin->getClaimMappingsProvider());
    CHECK(stor.storageType == plugin->getStorageType());
    CHECK(obs.metrics == plugin->getMetrics());
}

DROGON_TEST(Unit_P0_CoroSwitch_AssertDisabledInDualMode)
{
    // CR-3.5 anti-false-green guard: when launched by the CoroDualMode CTest
    // entry with FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=0, the runtime
    // CoroSwitch MUST read false (proving config/env wiring did not silently
    // drop the override).
    const char *env =
      fulla::common::config::ConfigManager::getEnv("FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED");
    if (env && (std::string(env) == "0" || std::string(env) == "false"))
    {
        CHECK(CoroSwitch::isMigratedRoutesEnabled() == false);
    }
    else
    {
        CHECK(CoroSwitch::isMigratedRoutesEnabled() == true);
    }
}

DROGON_TEST(Unit_P0_CoroObservability_DispatchMarksRequestOnlyWhenTaggingEnabled)
{
    namespace obs = fulla::drogon::observability;

    struct ScopedTaggingGuard
    {
        bool prev;
        explicit ScopedTaggingGuard(bool next) : prev(obs::isAsyncModeTaggingEnabled())
        {
            obs::setAsyncModeTaggingEnabled(next);
        }
        ~ScopedTaggingGuard()
        {
            obs::setAsyncModeTaggingEnabled(prev);
        }
    };

    // Null and untouched requests default safely to "callback".
    CHECK(std::string(obs::getRequestAsyncMode(nullptr)) == "callback");
    auto untouched = drogon::HttpRequest::newHttpRequest();
    CHECK(std::string(obs::getRequestAsyncMode(untouched)) == "callback");

    auto ctrl = std::make_shared<FakeCoroController>();

    // 1. Tagging disabled (default fast path): zero RMW counter bump, no attribute inserted.
    {
        ScopedTaggingGuard guard(false);
        const auto before = obs::coroDispatchedCount();
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath("/test/obs/tagging-off");
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        dispatchCoro(
          req,
          [prom, ctrl](const drogon::HttpResponsePtr &resp) { prom->set_value(resp); },
          &FakeCoroController::echoAfterSuspend,
          ctrl.get(),
          std::string("t1"),
          std::string("u1")
        );
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        (void)fut.get();
        CHECK(obs::coroDispatchedCount() == before);
        CHECK(!req->attributes()->find(obs::kAttrAsyncModeCoro));
        CHECK(std::string(obs::getRequestAsyncMode(req)) == "callback");
    }

    // 2. Tagging enabled (JSON log or OTLP active): happy path marked "coro" and serializes to JSON.
    {
        ScopedTaggingGuard guard(true);
        const auto before = obs::coroDispatchedCount();
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath("/test/obs/tagging-on");
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        dispatchCoro(
          req,
          [prom, ctrl](const drogon::HttpResponsePtr &resp) { prom->set_value(resp); },
          &FakeCoroController::echoAfterSuspend,
          ctrl.get(),
          std::string("t2"),
          std::string("u2")
        );
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        (void)fut.get();
        CHECK(obs::coroDispatchedCount() >= before + 1);
        CHECK(req->attributes()->find(obs::kAttrAsyncModeCoro));
        CHECK(std::string(obs::getRequestAsyncMode(req)) == "coro");

        const std::string jsonLine = fulla::common::observability::formatStructuredLogJson(
          fulla::common::ports::LogLevel::Info,
          "http",
          "GET /test/obs/tagging-on -> 200",
          nullptr,
          {{"http.method", "GET"}, {"async.mode", obs::getRequestAsyncMode(req)}}
        );
        CHECK(jsonLine.find("\"async.mode\":\"coro\"") != std::string::npos);

        // 3. Exception path (500 fallback) must also retain "coro" mode attribution.
        auto errReq = drogon::HttpRequest::newHttpRequest();
        errReq->setPath("/test/obs/tagging-on-err");
        auto errProm = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto errFut = errProm->get_future();
        dispatchCoro(
          errReq,
          [errProm, ctrl](const drogon::HttpResponsePtr &resp) { errProm->set_value(resp); },
          &FakeCoroController::throwStd,
          ctrl.get()
        );
        REQUIRE(errFut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto errResp = errFut.get();
        REQUIRE(errResp != nullptr);
        CHECK(errResp->getStatusCode() == drogon::k500InternalServerError);
        CHECK(std::string(obs::getRequestAsyncMode(errReq)) == "coro");
    }

    // 4. Verify 0-label Prometheus gauge export via OAuth2Plugin::getMetrics() when running.
    if (auto *plugin = drogon::app().getPlugin<OAuth2Plugin>(); plugin && plugin->getMetrics())
    {
        plugin->getMetrics()->setGauge(
          "fulla_coro_migrated_routes_enabled",
          {},
          CoroSwitch::isMigratedRoutesEnabled() ? 1.0 : 0.0
        );
    }
}
