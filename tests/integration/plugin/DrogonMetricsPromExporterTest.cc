#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Counter.h>
#include <drogon/utils/monitoring/Gauge.h>
#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include "HttpTestClient.h"
#include "RequestLatencyAssertions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

// Regression for the S07 capacity harness cache-proof gate: the driver
// scrapes fulla_cache_total{repo="token",outcome=...} from /metrics to prove
// the introspection cache path ran. The IMetrics adapter used to be
// log-only, so the counters documented in
// docs/domains/token-refresh-and-revocation.md never reached PromExporter
// and the gate could never pass (row 013-introspect_reuse reported
// cache_path_not_proven despite 100% flow success).

DROGON_TEST(Integration_P2_Plugin_DrogonMetrics_PromExporterExport)
{
    auto plugin = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(plugin != nullptr);

    const auto suffix = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string counterName = "fulla_test_cache_total_" + suffix;
    const std::string gaugeName = "fulla_test_active_" + suffix;

    fulla::drogon::adapters::DrogonMetrics metrics;
    metrics.incrementCounter(
      counterName, {{"repo", "token"}, {"outcome", "hit"}});
    metrics.incrementCounter(
      counterName, {{"repo", "token"}, {"outcome", "hit"}});
    metrics.incrementCounter(
      counterName, {{"repo", "token"}, {"outcome", "miss"}});

    // A second adapter instance must reuse the registered collector rather
    // than trip PromExporter's duplicate-registration guard.
    fulla::drogon::adapters::DrogonMetrics second;
    second.incrementCounter(
      counterName, {{"repo", "token"}, {"outcome", "hit"}});

    std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
    try
    {
        collector = plugin->getCollector(counterName);
    }
    catch (const std::exception &e)
    {
        FAIL(std::string("counter collector not exported: ") + e.what());
        return;
    }
    REQUIRE(collector != nullptr);
    double hit = -1;
    double miss = -1;
    for (const auto &group : collector->collect())
    {
        std::string outcome;
        for (const auto &kv : group.metric->labels())
        {
            if (kv.first == "outcome")
                outcome = kv.second;
        }
        double sum = 0;
        for (const auto &sample : group.samples)
            sum += sample.value;
        if (outcome == "hit")
            hit = sum;
        if (outcome == "miss")
            miss = sum;
    }
    CHECK(hit == 3.0);
    CHECK(miss == 1.0);

    metrics.setGauge(gaugeName, {{"kind", "active"}}, 42.5);
    metrics.setGauge(gaugeName, {{"kind", "active"}}, 7.0);
    std::shared_ptr<::drogon::monitoring::CollectorBase> gaugeCollector;
    try
    {
        gaugeCollector = plugin->getCollector(gaugeName);
    }
    catch (const std::exception &e)
    {
        FAIL(std::string("gauge collector not exported: ") + e.what());
        return;
    }
    REQUIRE(gaugeCollector != nullptr);
    double gauge = -1;
    for (const auto &group : gaugeCollector->collect())
    {
        for (const auto &sample : group.samples)
            gauge = sample.value;
    }
    CHECK(gauge == 7.0);

    // Collector label order is independent of the caller's unordered map.
    using CounterCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;
    using GaugeCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Gauge>;
    const std::vector<std::string> registeredNames{"second", "first"};
    const fulla::common::ports::MetricLabels schemaLabels{{"first", "one"}, {"second", "two"}};
    const fulla::common::ports::MetricLabels wrongLabels{{"other", "one"}, {"second", "two"}};
    const std::string schemaCounterName = counterName + "_schema";
    const std::string schemaGaugeName = gaugeName + "_schema";
    auto schemaCounter = std::make_shared<CounterCollector>(schemaCounterName, "Schema", registeredNames);
    auto schemaGauge = std::make_shared<GaugeCollector>(schemaGaugeName, "Schema", registeredNames);
    plugin->registerCollector(schemaCounter);
    plugin->registerCollector(schemaGauge);
    metrics.incrementCounter(schemaCounterName, schemaLabels, 1);
    second.incrementCounter(schemaCounterName, schemaLabels, 2);
    metrics.setGauge(schemaGaugeName, schemaLabels, 7);
    second.setGauge(schemaGaugeName, schemaLabels, 11);
    metrics.incrementCounter(schemaCounterName, wrongLabels, 99);
    second.setGauge(schemaGaugeName, wrongLabels, 99);
    auto counterGroups = schemaCounter->collect();
    auto gaugeGroups = schemaGauge->collect();
    REQUIRE(counterGroups.size() == 1u);
    REQUIRE(gaugeGroups.size() == 1u);
    CHECK(counterGroups.front().samples.front().value == 3);
    CHECK(gaugeGroups.front().samples.front().value == 11);
    for (const auto &group : {counterGroups.front(), gaugeGroups.front()})
    {
        std::map<std::string, std::string> actualLabels;
        for (const auto &label : group.metric->labels())
            actualLabels[label.first] = label.second;
        CHECK(actualLabels.at("first") == "one");
        CHECK(actualLabels.at("second") == "two");
    }
    second.incrementCounter(schemaCounterName, schemaLabels, 1);
    metrics.setGauge(schemaGaugeName, schemaLabels, 5);
    counterGroups = schemaCounter->collect();
    gaugeGroups = schemaGauge->collect();
    REQUIRE(counterGroups.size() == 1u);
    REQUIRE(gaugeGroups.size() == 1u);
    CHECK(counterGroups.front().samples.front().value == 4);
    CHECK(gaugeGroups.front().samples.front().value == 5);

    const std::vector<std::string> duplicateNames{"first", "first"};
    auto duplicateCounter = std::make_shared<CounterCollector>(counterName + "_duplicate", "Schema", duplicateNames);
    auto duplicateGauge = std::make_shared<GaugeCollector>(gaugeName + "_duplicate", "Schema", duplicateNames);
    plugin->registerCollector(duplicateCounter);
    plugin->registerCollector(duplicateGauge);
    metrics.incrementCounter(duplicateCounter->name(), schemaLabels, 99);
    second.setGauge(duplicateGauge->name(), schemaLabels, 99);
    CHECK(duplicateCounter->collect().empty());
    CHECK(duplicateGauge->collect().empty());

    // End-to-end: the Prometheus exposition the S07 driver scrapes must
    // carry the counter with the labels the gate filters on.
    auto client = ::drogon::HttpClient::newHttpClient(
      "http://127.0.0.1:5555", ::drogon::app().getLoop());
    // A preceding metrics test can prime PromExporter's 5s response cache.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    std::string body;
    bool fresh = false;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setPath("/metrics");
        auto [result, resp] = client->sendRequest(req, (std::min)(remaining, 3.0));
        REQUIRE(result == ::drogon::ReqResult::Ok);
        REQUIRE(resp != nullptr);
        REQUIRE(resp->statusCode() == ::drogon::k200OK);
        body = std::string(resp->body());
        if (body.find(counterName + "{") != std::string::npos &&
            body.find("repo=\"token\"") != std::string::npos &&
            body.find("outcome=\"hit\"") != std::string::npos)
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
    CHECK(body.find(counterName + "{") != std::string::npos);
    CHECK(body.find("repo=\"token\"") != std::string::npos);
    CHECK(body.find("outcome=\"hit\"") != std::string::npos);
}

namespace
{
using EndpointStatusKey = std::pair<std::string, std::string>;
using OAuth2RequestMap = std::map<EndpointStatusKey, double>;

OAuth2RequestMap readCollectorOAuth2Requests(
  ::drogon::plugin::PromExporter &exporter
)
{
    OAuth2RequestMap counts;
    try
    {
        auto collector = exporter.getCollector("oauth2_requests_total");
        if (!collector)
            return counts;
        for (const auto &group : collector->collect())
        {
            std::string endpoint;
            std::string status;
            for (const auto &kv : group.metric->labels())
            {
                if (kv.first == "endpoint")
                    endpoint = kv.second;
                else if (kv.first == "status")
                    status = kv.second;
            }
            double sum = 0.0;
            for (const auto &sample : group.samples)
                sum += sample.value;
            counts[{endpoint, status}] += sum;
        }
    }
    catch (...)
    {
    }
    return counts;
}

bool extractLabelValue(
  const std::string &line,
  const std::string &label,
  std::string &out
)
{
    const std::string prefix = label + "=\"";
    const auto pos = line.find(prefix);
    if (pos == std::string::npos)
        return false;
    const auto start = pos + prefix.size();
    const auto end = line.find('"', start);
    if (end == std::string::npos)
        return false;
    out = line.substr(start, end - start);
    return true;
}

bool parseScrapedOAuth2Requests(
  const std::string &body,
  OAuth2RequestMap &out,
  bool &allHaveRequiredLabels
)
{
    out.clear();
    allHaveRequiredLabels = true;
    bool foundAny = false;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("oauth2_requests_total{", 0) != 0)
            continue;
        foundAny = true;
        std::string endpoint;
        std::string status;
        if (!extractLabelValue(line, "endpoint", endpoint) ||
            !extractLabelValue(line, "status", status))
        {
            allHaveRequiredLabels = false;
            continue;
        }
        const auto close = line.find('}');
        if (close == std::string::npos)
        {
            allHaveRequiredLabels = false;
            continue;
        }
        std::istringstream valStream(line.substr(close + 1));
        double val = 0.0;
        if (valStream >> val)
            out[{endpoint, status}] += val;
    }
    return foundAny;
}
}  // namespace

DROGON_TEST(Integration_P2_Plugin_OAuth2RequestsTotal_ScrapeCountsByStatus)
{
    REQUIRE(fulla::test::http::serverReachable());

    auto plugin = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(plugin != nullptr);

    const OAuth2RequestMap before = readCollectorOAuth2Requests(*plugin);

    // 1. Failing /oauth2/authorize (missing state -> 400).
    {
        auto resp = fulla::test::http::sendGet(
          "/oauth2/authorize?response_type=code&client_id=fulla-portal"
          "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5173%2Fcallback"
        );
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == ::drogon::k400BadRequest);
    }

    // 2. Failing /oauth2/token (unsupported grant_type -> 400).
    {
        auto resp = fulla::test::http::sendPostForm(
          "/oauth2/token",
          "grant_type=unsupported_grant_type_for_metrics_test"
        );
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == ::drogon::k400BadRequest);
    }

    const bool hasDb = fulla::test::http::postgresAvailable();
    if (hasDb)
    {
        // 3. Successful /oauth2/token (200) + /oauth2/consent?json=true (authorize 200).
        auto token = fulla::test::http::loginAsAdmin();
        REQUIRE(token.has_value());
        auto *oauthPlugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
        REQUIRE(oauthPlugin != nullptr);
        const std::string latencyStorage = oauthPlugin->getStorageType();

        const std::string verifier = "F_TTxId01kOTYIcFSCqZnz9wQ-6F1aJ1vtm1YoBy8po";
        const std::string challenge =
          ::fulla::drogon::utils::computeCodeChallenge(verifier, "S256");
        const auto loginLatencyBefore = fulla::test::metrics::captureRequestLatency(*plugin, latencyStorage);
        auto loginResp = fulla::test::http::sendPostForm(
          "/oauth2/login?json=true",
          "username=admin&password=admin&client_id=fulla-admin-console"
          "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
          "&scope=openid&state=metrics_st_01&code_challenge=" +
            challenge + "&code_challenge_method=S256"
        );
        REQUIRE(loginResp != nullptr);
        REQUIRE(loginResp->getStatusCode() == ::drogon::k200OK);
        const auto loginLatencyAfter = fulla::test::metrics::captureRequestLatency(*plugin, latencyStorage);
        CHECK(fulla::test::metrics::hasExactRequestLatencyDelta(loginLatencyBefore, loginLatencyAfter, "login"));

        std::string cookie;
        for (const auto &entry : loginResp->getCookies())
        {
            if (!cookie.empty())
                cookie += "; ";
            cookie += entry.first + "=" + entry.second.value();
        }
        REQUIRE(!cookie.empty());

        auto client = ::drogon::HttpClient::newHttpClient(
          "http://127.0.0.1:5555", ::drogon::app().getLoop());
        auto authReq = ::drogon::HttpRequest::newHttpRequest();
        authReq->setMethod(::drogon::Get);
        authReq->setPath("/oauth2/authorize");
        authReq->setParameter("response_type", "code");
        authReq->setParameter("client_id", "fulla-admin-console");
        authReq->setParameter("redirect_uri", "http://127.0.0.1:5174/admin/callback");
        authReq->setParameter("scope", "openid");
        authReq->setParameter("state", "metrics_st_01");
        authReq->setParameter("prompt", "consent");
        authReq->setParameter("code_challenge", challenge);
        authReq->setParameter("code_challenge_method", "S256");
        authReq->addHeader("Cookie", cookie);
        const auto authorizeLatencyBefore = fulla::test::metrics::captureRequestLatency(*plugin, latencyStorage);
        auto [authRes, authResp] = client->sendRequest(authReq, 10.0);
        REQUIRE(authRes == ::drogon::ReqResult::Ok);
        REQUIRE(authResp != nullptr);
        REQUIRE(authResp->getStatusCode() == ::drogon::k302Found);
        const auto authorizeLatencyAfter = fulla::test::metrics::captureRequestLatency(*plugin, latencyStorage);
        CHECK(fulla::test::metrics::hasExactRequestLatencyDelta(authorizeLatencyBefore, authorizeLatencyAfter, "authorize"));
        for (const auto &entry : authResp->getCookies())
        {
            const std::string prefix = entry.first + "=";
            if (cookie.find(prefix) == std::string::npos)
                cookie += "; " + prefix + entry.second.value();
        }

        const std::string location = authResp->getHeader("Location");
        const auto csrfPos = location.find("consent_csrf=");
        const auto uidPos = location.find("user_id=");
        REQUIRE(csrfPos != std::string::npos);
        REQUIRE(uidPos != std::string::npos);
        const auto csrfEnd = location.find('&', csrfPos);
        const std::string csrf = location.substr(
          csrfPos + 13,
          (csrfEnd == std::string::npos ? location.size() : csrfEnd) - csrfPos - 13);
        const auto uidEnd = location.find('&', uidPos);
        const std::string userId = location.substr(
          uidPos + 8,
          (uidEnd == std::string::npos ? location.size() : uidEnd) - uidPos - 8);

        auto consentReq = ::drogon::HttpRequest::newHttpRequest();
        consentReq->setMethod(::drogon::Post);
        consentReq->setPath("/oauth2/consent?json=true");
        consentReq->setContentTypeCode(::drogon::CT_APPLICATION_X_FORM);
        consentReq->addHeader("Cookie", cookie);
        consentReq->setBody(
          "client_id=fulla-admin-console&user_id=" + userId +
          "&scope=openid&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
          "&state=metrics_st_01&code_challenge=" +
          challenge + "&code_challenge_method=S256&consent_csrf=" + csrf +
          "&action=approve"
        );
        auto [cRes, cResp] = client->sendRequest(consentReq, 10.0);
        REQUIRE(cRes == ::drogon::ReqResult::Ok);
        REQUIRE(cResp != nullptr);
        CHECK(cResp->getStatusCode() == ::drogon::k200OK);
    }

    auto valueOf = [](const OAuth2RequestMap &m, const std::string &ep, const std::string &st) {
        auto it = m.find({ep, st});
        return it == m.end() ? 0.0 : it->second;
    };

    // PromExporter caches /metrics HTTP responses for 5s; poll within one 8s
    // deadline until the fresh snapshot reflects the emitted counts.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    auto scrapeClient = ::drogon::HttpClient::newHttpClient(
      "http://127.0.0.1:5555", ::drogon::app().getLoop());
    OAuth2RequestMap after;
    bool allLabelsOk = false;
    bool ready = false;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0.0)
            break;
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setPath("/metrics");
        auto [res, resp] = scrapeClient->sendRequest(req, (std::min)(remaining, 3.0));
        REQUIRE(res == ::drogon::ReqResult::Ok);
        REQUIRE(resp != nullptr);
        REQUIRE(resp->getStatusCode() == ::drogon::k200OK);
        const std::string body(resp->getBody());
        if (parseScrapedOAuth2Requests(body, after, allLabelsOk))
        {
            const bool failReady =
              (valueOf(after, "authorize", "400") - valueOf(before, "authorize", "400") >= 1.0) &&
              (valueOf(after, "token", "400") - valueOf(before, "token", "400") >= 1.0);
            const bool okReady =
              !hasDb ||
              ((valueOf(after, "authorize", "200") - valueOf(before, "authorize", "200") >= 1.0) &&
               (valueOf(after, "token", "200") - valueOf(before, "token", "200") >= 1.0));
            if (failReady && okReady)
            {
                ready = true;
                break;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }

    CHECK(ready);
    CHECK(allLabelsOk);
    CHECK((valueOf(after, "authorize", "400") - valueOf(before, "authorize", "400")) == 1.0);
    CHECK((valueOf(after, "token", "400") - valueOf(before, "token", "400")) == 1.0);
    if (hasDb)
    {
        CHECK((valueOf(after, "authorize", "200") - valueOf(before, "authorize", "200")) == 1.0);
        CHECK((valueOf(after, "token", "200") - valueOf(before, "token", "200")) == 1.0);
    }
}

namespace
{
using LatencyKey = std::pair<std::string, std::string>;
using LatencySamples = std::map<LatencyKey, double>;

std::shared_ptr<::drogon::monitoring::CollectorBase> findMetricCollector(
  ::drogon::plugin::PromExporter &exporter,
  const std::string &name
)
{
    try
    {
        return exporter.getCollector(name);
    }
    catch (...)
    {
        return nullptr;
    }
}

LatencySamples readLatencyTuple(::drogon::plugin::PromExporter &exporter)
{
    LatencySamples samples;
    const auto collector = findMetricCollector(exporter, "oauth2_latency_seconds");
    if (!collector)
        return samples;
    for (const auto &group : collector->collect())
    {
        bool operation = false;
        bool storage = false;
        bool statusClass = false;
        for (const auto &label : group.metric->labels())
        {
            operation = operation || (label.first == "operation" && label.second == "introspect");
            storage = storage || (label.first == "storage" && label.second == "unknown");
            statusClass = statusClass || (label.first == "status_class" && label.second == "na");
        }
        if (!operation || !storage || !statusClass)
            continue;
        for (const auto &sample : group.samples)
        {
            std::string le;
            for (const auto &label : sample.exLabels)
                if (label.first == "le")
                    le = label.second;
            samples[{sample.name, le}] = sample.value;
        }
    }
    return samples;
}

bool scrapeMatchesLatencyTuple(const std::string &body, const LatencySamples &expected)
{
    if (body.find("# TYPE oauth2_latency_seconds histogram") == std::string::npos)
        return false;
    LatencySamples actual;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("oauth2_latency_seconds_", 0) != 0)
            continue;
        std::string operation;
        std::string storage;
        std::string statusClass;
        if (!extractLabelValue(line, "operation", operation) ||
            !extractLabelValue(line, "storage", storage) ||
            !extractLabelValue(line, "status_class", statusClass))
            return false;
        if (operation != "introspect" || storage != "unknown" || statusClass != "na")
            continue;
        const auto open = line.find('{');
        const auto close = line.find('}');
        if (open == std::string::npos || close == std::string::npos)
            return false;
        std::string le;
        extractLabelValue(line, "le", le);
        double value = 0;
        std::istringstream valueStream(line.substr(close + 1));
        if (!(valueStream >> value) || !std::isfinite(value) ||
            !actual.emplace(LatencyKey{line.substr(0, open), le}, value).second)
            return false;
    }
    if (actual.size() != expected.size())
        return false;
    for (const auto &sample : expected)
    {
        const auto found = actual.find(sample.first);
        if (found == actual.end() || std::abs(found->second - sample.second) > 1e-9)
            return false;
    }
    return true;
}

}  // namespace

DROGON_TEST(Integration_P2_Plugin_LatencyHistogram_ScrapeCumulativeDeltas)
{
    REQUIRE(fulla::test::http::serverReachable());
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(exporter != nullptr);
    fulla::drogon::adapters::DrogonMetrics first;
    fulla::drogon::adapters::DrogonMetrics second;
    const fulla::common::ports::MetricLabels labels{
      {"operation", "introspect"}, {"storage", "unknown"}, {"status_class", "na"}
    };
    const auto before = readLatencyTuple(*exporter);
    const auto baseBefore = findMetricCollector(*exporter, "oauth2_latency_seconds");
    for (const auto *name : {"oauth2_latency_seconds", "oauth2_latency_seconds_bucket",
                             "oauth2_latency_seconds_sum", "oauth2_latency_seconds_count"})
    {
        first.incrementCounter(name, labels, 99);
        second.setGauge(name, labels, 99);
        if (std::string(name) != "oauth2_latency_seconds")
            CHECK(findMetricCollector(*exporter, name) == nullptr);
    }
    CHECK(findMetricCollector(*exporter, "oauth2_latency_seconds") == baseBefore);
    CHECK(readLatencyTuple(*exporter) == before);
    first.observeHistogram("oauth2_latency_seconds", labels, 0.001);
    second.observeHistogram("oauth2_latency_seconds", labels, 11);
    const auto collector = findMetricCollector(*exporter, "oauth2_latency_seconds");
    REQUIRE(collector != nullptr);
    CHECK(collector->type() == "histogram");
    const auto expected = readLatencyTuple(*exporter);
    REQUIRE(expected.size() == 15u);
    for (const auto &sample : expected)
    {
        const auto old = before.find(sample.first);
        const double delta = sample.second - (old == before.end() ? 0 : old->second);
        const bool sum = sample.first.first == "oauth2_latency_seconds_sum";
        const double wanted = sum ? 11.001 : (sample.first.second == "+Inf" ||
          sample.first.first == "oauth2_latency_seconds_count" ? 2 : 1);
        CHECK(std::abs(delta - wanted) < 1e-9);
    }
    // Wrong API calls must also leave an already-created histogram unchanged.
    first.incrementCounter("oauth2_latency_seconds", labels, 99);
    second.setGauge("oauth2_latency_seconds", labels, 99);
    first.observeHistogram("oauth2_latency_seconds",
      {{"operation", "user-123"}, {"storage", "unknown"}, {"status_class", "na"}}, 1);
    CHECK(readLatencyTuple(*exporter) == expected);

    // Match the native snapshot within PromExporter's existing 5s cache cycle.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    auto client = ::drogon::HttpClient::newHttpClient(
      "http://127.0.0.1:5555", ::drogon::app().getLoop());
    bool ready = false;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setPath("/metrics");
        auto [result, response] = client->sendRequest(request, (std::min)(remaining, 3.0));
        REQUIRE(result == ::drogon::ReqResult::Ok);
        REQUIRE(response != nullptr);
        REQUIRE(response->statusCode() == ::drogon::k200OK);
        if (scrapeMatchesLatencyTuple(std::string(response->body()), expected))
        {
            ready = true;
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }
    CHECK(ready);
    CHECK(readLatencyTuple(*exporter) == expected);
}
