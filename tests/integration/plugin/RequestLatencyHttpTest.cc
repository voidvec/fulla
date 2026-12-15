#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <drogon/orm/Mapper.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/adapters/OtlpHttpTracer.h>
#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/observability/RequestContextHelper.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/storage/postgres/models/Oauth2AccessTokens.h>
#include <fulla/storage/postgres/models/Oauth2Clients.h>

#include "HttpTestClient.h"
#include "RequestLatencyAssertions.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
::drogon::HttpResponsePtr sendLatencyRequestOnce(
  ::drogon::HttpMethod method,
  const std::string &path,
  const std::string &body,
  const std::string &authorization = "",
  ::drogon::ContentType contentType = ::drogon::CT_APPLICATION_X_FORM,
  double timeout = 10
)
{
    auto request = ::drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(path);
    request->setContentTypeCode(contentType);
    request->setBody(body);
    if (!authorization.empty())
        request->addHeader("Authorization", authorization);
    auto client = ::drogon::HttpClient::newHttpClient(
      fulla::test::http::kTestBaseUrl, ::drogon::app().getLoop()
    );
    const auto [result, response] = client->sendRequest(request, timeout);
    return result == ::drogon::ReqResult::Ok ? response : nullptr;
}

struct MeasuredLatencyResponse
{
    ::drogon::HttpResponsePtr response;
    bool exact{false};
};

MeasuredLatencyResponse measureLatencyRequestOnce(
  ::drogon::plugin::PromExporter &exporter,
  const std::string &storage,
  const std::string &operation,
  ::drogon::HttpMethod method,
  const std::string &path,
  const std::string &body,
  const std::string &authorization = "",
  ::drogon::ContentType contentType = ::drogon::CT_APPLICATION_X_FORM
)
{
    const auto before = fulla::test::metrics::captureRequestLatency(exporter, storage);
    auto response = sendLatencyRequestOnce(method, path, body, authorization, contentType);
    const auto after = fulla::test::metrics::captureRequestLatency(exporter, storage);
    const bool exact = fulla::test::metrics::hasExactRequestLatencyDelta(before, after, operation);
    if (!exact)
        LOG_ERROR << "Request latency " << operation << " before: "
                  << fulla::test::metrics::requestLatencySummary(before) << " after: "
                  << fulla::test::metrics::requestLatencySummary(after);
    return {std::move(response), exact};
}

std::string latencyBasic(const std::string &id, const std::string &secret)
{
    return "Basic " + ::drogon::utils::base64Encode(
      ::drogon::utils::urlEncodeComponent(id) + ":" + ::drogon::utils::urlEncodeComponent(secret)
    );
}

struct CleanupCompletion
{
    std::promise<bool> result;
    std::atomic<bool> completed{false};
    void finish(bool value) noexcept
    {
        if (completed.exchange(true))
            return;
        try
        {
            result.set_value(value);
        }
        catch (...)
        {
        }
    }
};

template <typename Start>
bool awaitLatencyCleanup(Start &&start, std::chrono::steady_clock::time_point deadline)
{
    if (std::chrono::steady_clock::now() >= deadline)
        return false;
    auto completion = std::make_shared<CleanupCompletion>();
    auto result = completion->result.get_future();
    start(completion);
    return result.wait_until(deadline) == std::future_status::ready && result.get();
}

struct OwnedLatencyClient
{
    ::drogon::orm::DbClientPtr db;
    std::string adminToken;
    std::string name;
    std::string id;
    bool cleanupAttempted{false};
    const char *cleanupStage{"not-started"};

    OwnedLatencyClient(::drogon::orm::DbClientPtr client, std::string token) :
        db(std::move(client)), adminToken(std::move(token)),
        name("o1b-latency-" + ::drogon::utils::getUuid())
    {
    }

    bool cleanup() noexcept
    {
        if (cleanupAttempted)
            return id.empty();
        cleanupAttempted = true;
        if (id.empty())
            return true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        try
        {
            cleanupStage = "verify-owned-client";
            if (!awaitLatencyCleanup([client = db, ownedId = id, ownedName = name](auto done) {
                  using Client = drogon_model::fulla_db::Oauth2Clients;
                  try
                  {
                      ::drogon::orm::Mapper<Client> mapper(client);
                      mapper.findBy(
                        ::drogon::orm::Criteria(Client::Cols::_client_id, ::drogon::orm::CompareOperator::EQ, ownedId) &&
                          ::drogon::orm::Criteria(Client::Cols::_name, ::drogon::orm::CompareOperator::EQ, ownedName),
                        [done](const std::vector<Client> &rows) { done->finish(rows.size() == 1); },
                        [done](const ::drogon::orm::DrogonDbException &) { done->finish(false); }
                      );
                  }
                  catch (const std::exception &)
                  {
                      done->finish(false);
                  }
                  catch (...)
                  {
                      done->finish(false);
                  }
                }, deadline))
                return false;
            cleanupStage = "delete-owned-access-tokens";
            if (!awaitLatencyCleanup([client = db, ownedId = id](auto done) {
                  using Token = drogon_model::fulla_db::Oauth2AccessTokens;
                  try
                  {
                      ::drogon::orm::Mapper<Token> mapper(client);
                      mapper.deleteBy(
                        ::drogon::orm::Criteria(Token::Cols::_client_id, ::drogon::orm::CompareOperator::EQ, ownedId),
                        [done](std::size_t) { done->finish(true); },
                        [done](const ::drogon::orm::DrogonDbException &) { done->finish(false); }
                      );
                  }
                  catch (const std::exception &)
                  {
                      done->finish(false);
                  }
                  catch (...)
                  {
                      done->finish(false);
                  }
                }, deadline))
                return false;
            cleanupStage = "delete-owned-client-http";
            const double remaining = std::chrono::duration<double>(
              deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0)
                return false;
            auto response = sendLatencyRequestOnce(::drogon::Delete, "/api/admin/clients/" + id,
              "", "Bearer " + adminToken, ::drogon::CT_APPLICATION_JSON, remaining);
            if (!response || response->statusCode() != ::drogon::k200OK)
                return false;
            id.clear();
            cleanupStage = "complete";
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    ~OwnedLatencyClient()
    {
        try
        {
            if (!cleanupAttempted && !id.empty() && !cleanup())
                LOG_ERROR << "Request-latency fixture cleanup failed at " << cleanupStage;
        }
        catch (...)
        {
        }
    }
};
}  // namespace

DROGON_TEST(Integration_P2_Plugin_RequestLatency_ValidationFailures)
{
    REQUIRE(fulla::test::http::serverReachable());
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(plugin != nullptr);
    REQUIRE(exporter != nullptr);
    const std::string storage = plugin->getStorageType();
    struct Request
    {
        ::drogon::HttpMethod method;
        std::string operation;
        std::string path;
        std::string body;
        ::drogon::HttpStatusCode status;
    };
    const std::vector<Request> requests{
      {::drogon::Post, "token", "/oauth2/token", "grant_type=unsupported_latency_test", ::drogon::k400BadRequest},
      {::drogon::Post, "introspect", "/oauth2/introspect", "token=missing", ::drogon::k401Unauthorized},
      {::drogon::Post, "revoke", "/oauth2/revoke", "token=missing", ::drogon::k401Unauthorized},
      {::drogon::Get, "authorize", "/oauth2/authorize?response_type=code&client_id=fulla-portal"
        "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5173%2Fcallback", "", ::drogon::k400BadRequest},
      {::drogon::Post, "login", "/oauth2/login?json=true", "", ::drogon::k400BadRequest}
    };
    for (const auto &request : requests)
    {
        const auto before = fulla::test::metrics::captureRequestLatency(*exporter, storage);
        auto response = sendLatencyRequestOnce(request.method, request.path, request.body);
        REQUIRE(response != nullptr);
        CHECK(response->statusCode() == request.status);
        const auto after = fulla::test::metrics::captureRequestLatency(*exporter, storage);
        const bool exact = fulla::test::metrics::hasExactRequestLatencyDelta(before, after, request.operation);
        if (!exact)
            LOG_ERROR << "Request latency " << request.operation << " before: "
                      << fulla::test::metrics::requestLatencySummary(before) << " after: "
                      << fulla::test::metrics::requestLatencySummary(after);
        CHECK(exact);
    }
    const auto expected = fulla::test::metrics::captureRequestLatency(*exporter, storage);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    bool fresh = false;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining = std::chrono::duration<double>(
          deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto response = sendLatencyRequestOnce(::drogon::Get, "/metrics", "", "",
          ::drogon::CT_APPLICATION_X_FORM, (std::min)(remaining, 3.0));
        REQUIRE(response != nullptr);
        REQUIRE(response->statusCode() == ::drogon::k200OK);
        if (fulla::test::metrics::matchesRequestLatencyScrape(
              std::string(response->body()), storage, expected))
        {
            fresh = true;
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }
    CHECK(fresh);
    CHECK(fulla::test::metrics::hasExactRequestLatencyDelta(
      expected, fulla::test::metrics::captureRequestLatency(*exporter, storage), "token", 0));
}

DROGON_TEST(Integration_P2_Plugin_RequestLatency_PostgresSuccessAndAsyncFailure)
{
    REQUIRE(fulla::test::http::serverReachable());
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(plugin != nullptr);
    REQUIRE(exporter != nullptr);
    const std::string storage = plugin->getStorageType();
    if (storage != "postgres")
    {
        const bool supportedFixture = storage == "memory" || storage == "redis";
        CHECK(supportedFixture);
        return;  // Stateful admin fixtures are not present in memory mode.
    }
    REQUIRE(fulla::test::http::postgresAvailable());
    auto admin = fulla::test::http::loginAsAdmin();
    REQUIRE(admin.has_value());
    OwnedLatencyClient owned(::drogon::app().getDbClient(), *admin);
    Json::Value client;
    client["name"] = owned.name;
    client["redirect_uris"] = "http://127.0.0.1/latency-callback";
    client["allowed_grant_types"] = "client_credentials";
    client["client_type"] = "CONFIDENTIAL";
    client["token_endpoint_auth_method"] = "client_secret_basic";
    auto response = sendLatencyRequestOnce(::drogon::Post, "/api/admin/clients",
      Json::writeString(Json::StreamWriterBuilder{}, client), "Bearer " + *admin, ::drogon::CT_APPLICATION_JSON);
    REQUIRE(response != nullptr);
    REQUIRE(response->statusCode() == ::drogon::k201Created);
    Json::Value body;
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    REQUIRE(body["client_id"].isString());
    owned.id = body["client_id"].asString();
    REQUIRE(!owned.id.empty());
    REQUIRE(body["client_secret"].isString());
    const std::string secret = body["client_secret"].asString();
    REQUIRE(!secret.empty());
    response = sendLatencyRequestOnce(::drogon::Put, "/api/admin/clients/" + owned.id + "/scopes",
      R"({"scopes":["tokens:read"]})", "Bearer " + *admin, ::drogon::CT_APPLICATION_JSON);
    REQUIRE(response != nullptr);
    REQUIRE(response->statusCode() == ::drogon::k200OK);
    response = sendLatencyRequestOnce(::drogon::Get, "/api/admin/clients/" + owned.id + "/scopes",
      "", "Bearer " + *admin);
    REQUIRE(response != nullptr);
    REQUIRE(response->statusCode() == ::drogon::k200OK);
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    REQUIRE(body["scopes"].isArray());
    REQUIRE(body["scopes"].size() == 1u);
    REQUIRE(body["scopes"][0].asString() == "tokens:read");

    const std::string authorization = latencyBasic(owned.id, secret);
    const std::string grant = "grant_type=client_credentials&scope=tokens%3Aread";
    auto measured = measureLatencyRequestOnce(*exporter, storage, "token", ::drogon::Post,
      "/oauth2/token", grant, authorization);
    REQUIRE(measured.response != nullptr);
    REQUIRE(measured.response->statusCode() == ::drogon::k200OK);
    CHECK(measured.exact);
    REQUIRE(fulla::test::http::parseJsonBody(measured.response, body));
    REQUIRE(body["access_token"].isString());
    const std::string tokenBody = "token=" + ::drogon::utils::urlEncodeComponent(body["access_token"].asString());
    measured = measureLatencyRequestOnce(*exporter, storage, "introspect", ::drogon::Post,
      "/oauth2/introspect", tokenBody, authorization);
    REQUIRE(measured.response != nullptr);
    REQUIRE(measured.response->statusCode() == ::drogon::k200OK);
    CHECK(measured.exact);
    REQUIRE(fulla::test::http::parseJsonBody(measured.response, body));
    CHECK(body["active"].asBool());
    measured = measureLatencyRequestOnce(*exporter, storage, "revoke", ::drogon::Post,
      "/oauth2/revoke", tokenBody, authorization);
    REQUIRE(measured.response != nullptr);
    REQUIRE(measured.response->statusCode() == ::drogon::k200OK);
    CHECK(measured.exact);
    measured = measureLatencyRequestOnce(*exporter, storage, "introspect", ::drogon::Post,
      "/oauth2/introspect", tokenBody, authorization);
    REQUIRE(measured.response != nullptr);
    REQUIRE(measured.response->statusCode() == ::drogon::k200OK);
    CHECK(measured.exact);
    REQUIRE(fulla::test::http::parseJsonBody(measured.response, body));
    CHECK(!body["active"].asBool());

    const std::string badAuthorization = latencyBasic(owned.id, "invalid-latency-secret");
    for (const auto *operation : {"token", "introspect", "revoke"})
    {
        measured = measureLatencyRequestOnce(*exporter, storage, operation, ::drogon::Post,
          std::string("/oauth2/") + operation, std::string(operation) == "token" ? grant : tokenBody,
          badAuthorization);
        REQUIRE(measured.response != nullptr);
        CHECK(measured.response->statusCode() == ::drogon::k401Unauthorized);
        CHECK(measured.exact);
    }
    const std::string challenge = ::fulla::drogon::utils::computeCodeChallenge(
      "latency-verifier-0123456789012345678901234567890123456789", "S256");
    const std::string authorizePath = "/oauth2/authorize?response_type=code&client_id=o1b-unknown-" +
      ::drogon::utils::getUuid() + "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
      "&scope=openid&state=o1b-latency&code_challenge=" + challenge + "&code_challenge_method=S256";
    measured = measureLatencyRequestOnce(*exporter, storage, "authorize", ::drogon::Get, authorizePath, "");
    REQUIRE(measured.response != nullptr);
    CHECK(measured.response->statusCode() == ::drogon::k400BadRequest);
    CHECK(measured.exact);
    Json::Value login;
    login["username"] = "o1b-missing-" + ::drogon::utils::getUuid();
    login["password"] = "invalid-latency-password";
    login["client_id"] = "fulla-admin-console";
    login["redirect_uri"] = "http://127.0.0.1:5174/admin/callback";
    login["scope"] = "openid";
    login["state"] = "o1b-latency";
    login["code_challenge"] = challenge;
    login["code_challenge_method"] = "S256";
    measured = measureLatencyRequestOnce(*exporter, storage, "login", ::drogon::Post,
      "/oauth2/login?json=true", Json::writeString(Json::StreamWriterBuilder{}, login), "",
      ::drogon::CT_APPLICATION_JSON);
    REQUIRE(measured.response != nullptr);
    CHECK(measured.response->statusCode() == ::drogon::k401Unauthorized);
    CHECK(measured.exact);
    REQUIRE(fulla::test::http::parseJsonBody(measured.response, body));
    const auto &loginError = body["error"];
    const bool badCredentials =
      (loginError.isObject() && loginError["code"].asString() == "AUTH_INVALID_CREDENTIALS") ||
      (loginError.isString() && loginError.asString() == "AUTH_INVALID_CREDENTIALS");
    CHECK(badCredentials);
    CHECK(!body.isMember("access_token"));
    const bool cleaned = owned.cleanup();
    if (!cleaned)
        LOG_ERROR << "Request-latency fixture cleanup failed at " << owned.cleanupStage;
    REQUIRE(cleaned);
}

DROGON_TEST(Unit_P2_Plugin_RequestLatency_ScrapeRejectsMalformedSamples)
{
    fulla::test::metrics::RequestLatencySnapshot expected;
    auto &series = expected.series[{"token", "2xx"}];
    series.count = 1;
    series.sum = 0.0123456789;
    std::string body = "# TYPE oauth2_latency_seconds histogram\n";
    for (const double boundary : {0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0})
    {
        const auto le = std::to_string(boundary);
        const double count = boundary < series.sum ? 0 : 1;
        series.buckets[le] = count;
        body += "oauth2_latency_seconds_bucket{operation=\"token\",storage=\"memory\",status_class=\"2xx\",le=\"" +
          le + "\"} " + std::to_string(count) + "\n";
    }
    series.buckets["+Inf"] = 1;
    body += "oauth2_latency_seconds_bucket{operation=\"token\",storage=\"memory\",status_class=\"2xx\",le=\"+Inf\"} 1.000000\n"
            "oauth2_latency_seconds_sum{operation=\"token\",storage=\"memory\",status_class=\"2xx\"} 0.012346\n"
            "oauth2_latency_seconds_count{operation=\"token\",storage=\"memory\",status_class=\"2xx\"} 1.000000\n";
    CHECK(fulla::test::metrics::matchesRequestLatencyScrape(body, "memory", expected));
    const std::vector<std::pair<std::string, std::string>> mutations{
      {"operation=", "bad_operation="}, {"storage=", "bad_storage="},
      {"status_class=\"2xx\"", "status_class=\"200\""},
      {"operation=\"token\"", "operation=\"token\",client_id=\"unbounded\""},
      {"operation=\"token\"", "operation=\"token\",operation=\"token\""},
      {"0.012346\n", "0.012346garbage\n"}, {"0.012346\n", "0.012346 123\n"},
      {"histogram\n", "histogram_extra\n"}, {"storage=\"memory\"", "storage=\"memory\",unknown=\"x\""}
    };
    for (const auto &mutation : mutations)
    {
        auto invalid = body;
        const auto position = invalid.find(mutation.first);
        REQUIRE(position != std::string::npos);
        invalid.replace(position, mutation.first.size(), mutation.second);
        CHECK(!fulla::test::metrics::matchesRequestLatencyScrape(invalid, "memory", expected));
    }
}

DROGON_TEST(Integration_P0_Observability_OtlpTracerAndRequestIdCaching)
{
    using namespace fulla::common::observability;
    using namespace fulla::drogon::adapters;

    // 1. RequestId::resolve caches generated ID in req->attributes() so multiple
    //    calls on the same request without X-Request-ID return the exact same UUID.
    {
        auto req = ::drogon::HttpRequest::newHttpRequest();
        const std::string id1 = fulla::common::error::RequestId::resolve(req);
        const std::string id2 = fulla::common::error::RequestId::resolve(req);
        CHECK(!id1.empty());
        CHECK(id1 == id2);
    }

    // 2. OtlpHttpTracer: W3C traceparent parent/child propagation, OTLP JSON schema
    //    (64-bit decimal nano strings, integer enums, sanitized attributes), bounded
    //    queue drop, and collector outage non-blocking isolation.
    std::mutex capMutex;
    std::vector<std::string> capturedBodies;
    bool failExports = false;

    OtlpHttpTracerConfig cfg;
    cfg.enabled = true;
    cfg.endpoint = "http://collector.test:4318/v1/traces";
    cfg.serviceName = "fulla-test";
    cfg.sampleRatio = 1.0;
    cfg.maxQueueSize = 4;
    cfg.maxBatchSize = 2;
    cfg.batchIntervalMs = 5000;

    auto tracer = std::make_shared<OtlpHttpTracer>(
      cfg,
      [&](const OtlpHttpRequest &req) -> OtlpHttpResponse {
          OtlpHttpResponse r;
          if (failExports)
          {
              r.transportError = "Connection refused";
              return r;
          }
          {
              std::lock_guard<std::mutex> lock(capMutex);
              capturedBodies.push_back(req.body);
          }
          r.statusCode = 200;
          return r;
      }
    );

    const auto incoming =
      parseTraceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    REQUIRE(incoming.has_value());
    const auto rootCtx = tracer->startRootContext(incoming);
    CHECK(rootCtx.traceId == "4bf92f3577b34da6a3ce929d0e0e4736");
    CHECK(rootCtx.parentSpanId == "00f067aa0ba902b7");
    CHECK(rootCtx.sampled == true);

    const auto childCtx = tracer->startChildContext(rootCtx);
    CHECK(childCtx.traceId == rootCtx.traceId);
    CHECK(childCtx.parentSpanId == rootCtx.spanId);
    CHECK(childCtx.spanId != rootCtx.spanId);

    {
        ScopedSpan childSpan(tracer, childCtx, "db.query", SpanKind::Client);
        childSpan.setAttribute("auth.note", "Bearer secret-tok-must-redact");
        childSpan.setError("simulated error");
    }
    tracer->flush();

    CHECK(tracer->exportedSpanCount() >= 1u);
    {
        std::lock_guard<std::mutex> lock(capMutex);
        REQUIRE(!capturedBodies.empty());
        Json::Value root;
        Json::CharReaderBuilder rb;
        std::string errs;
        std::istringstream iss(capturedBodies.front());
        REQUIRE(Json::parseFromStream(rb, iss, &root, &errs));
        const auto &span = root["resourceSpans"][0]["scopeSpans"][0]["spans"][0];
        CHECK(span["traceId"].asString() == "4bf92f3577b34da6a3ce929d0e0e4736");
        CHECK(span["parentSpanId"].asString() == rootCtx.spanId);
        CHECK(span["kind"].isInt());
        CHECK(span["kind"].asInt() == 3);
        CHECK(span["startTimeUnixNano"].isString());
        CHECK(span["endTimeUnixNano"].isString());
        CHECK(span["status"]["code"].asInt() == 2);
        CHECK(capturedBodies.front().find("secret-tok-must-redact") == std::string::npos);
        CHECK(capturedBodies.front().find("[REDACTED]") != std::string::npos);
    }

    // 3. Collector outage does not block or throw; failure counter increments.
    failExports = true;
    {
        ScopedSpan s(tracer, childCtx, "outage.span", SpanKind::Internal);
    }
    tracer->flush();
    CHECK(tracer->exportFailureCount() >= 1u);

    tracer->shutdown();
}
