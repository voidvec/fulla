#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <drogon/plugins/PromExporter.h>
#include <drogon/utils/Utilities.h>
#include <drogon/utils/monitoring/Collector.h>
#include <drogon/utils/monitoring/Counter.h>
#include <drogon/utils/monitoring/Gauge.h>
#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <json/json.h>

#include "bootstrap/ControllerRegistration.h"
#include "bootstrap/IdentityAssembly.h"

#include "../../libs/drogon/test/InProcessListenerGate.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{

using ::fulla::drogon::adapters::DrogonMetrics;
using Mode = DrogonMetrics::ClientCounterExportMode;
using CounterCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Counter>;
using GaugeCollector = ::drogon::monitoring::Collector<::drogon::monitoring::Gauge>;
using Labels = ::fulla::common::ports::MetricLabels;

constexpr std::array<const char *, 4> kRawClientFamilies{
  "oauth2_introspect_requests_total",
  "oauth2_introspect_errors_total",
  "oauth2_revocation_requests_total",
  "oauth2_revocation_errors_total"
};

bool hasCollector(::drogon::plugin::PromExporter &exporter, const std::string &name)
{
    try
    {
        return exporter.getCollector(name) != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

std::string makeBasicAuth(const std::string &id, const std::string &secret)
{
    return "Basic " + ::drogon::utils::base64Encode(
      ::drogon::utils::urlEncodeComponent(id) + ":" + ::drogon::utils::urlEncodeComponent(secret)
    );
}

Json::Value buildHostConfig(const std::string &mode)
{
    Json::Value root(Json::objectValue);
    root["app"]["number_of_threads"] = 1;
    root["app"]["log"]["log_level"] = "WARN";

    Json::Value listener(Json::objectValue);
    listener["address"] = "127.0.0.1";
    listener["port"] = 0;
    root["listeners"].append(listener);

    Json::Value prom(Json::objectValue);
    prom["name"] = "drogon::plugin::PromExporter";
    prom["config"]["path"] = "/metrics";
    Json::Value cacheCol(Json::objectValue);
    cacheCol["name"] = "fulla_cache_total";
    cacheCol["help"] = "Cache lookup outcomes";
    cacheCol["type"] = "counter";
    cacheCol["labels"].append("repo");
    cacheCol["labels"].append("outcome");
    prom["config"]["collectors"].append(cacheCol);
    root["plugins"].append(prom);

    Json::Value oauth(Json::objectValue);
    oauth["name"] = "OAuth2Plugin";
    oauth["config"]["storage_type"] = "memory";
    oauth["config"]["issuer"] = "http://127.0.0.1";

    Json::Value client(Json::objectValue);
    client["secret"] = "mode-test-secret-value";
    client["name"] = "Mode Test Confidential";
    client["client_type"] = "CONFIDENTIAL";
    client["token_endpoint_auth_method"] = "client_secret_basic";
    client["redirect_uri"].append("http://127.0.0.1:5173/callback");
    client["allowed_scopes"].append("openid");
    client["allowed_grant_types"].append("authorization_code");
    oauth["config"]["clients"]["mode-test-confidential"] = client;

    if (mode == "legacy")
    {
        oauth["config"]["metrics"]["client_counter_export"] = "legacy";
    }
    else if (mode == "bounded")
    {
        oauth["config"]["metrics"]["client_counter_export"] = "bounded";
    }
    else if (mode == "invalid")
    {
        oauth["config"]["metrics"]["client_counter_export"] = "INVALID_MODE";
    }

    root["plugins"].append(oauth);
    return root;
}

struct ParsedMetrics
{
    bool valid{true};
    std::map<std::string, std::map<std::string, double>> samples;
    std::map<std::string, std::string> types;
};

ParsedMetrics parseTargetFamilies(const std::string &body)
{
    ParsedMetrics out;
    auto isTarget = [](std::string_view name) {
        if (name == "oauth2_client_requests_total" || name == "oauth2_client_errors_total")
            return true;
        for (const auto *raw : kRawClientFamilies)
            if (name == raw)
                return true;
        return false;
    };
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("# TYPE ", 0) == 0)
        {
            std::istringstream ss(line.substr(7));
            std::string fam;
            std::string type;
            if (ss >> fam >> type && isTarget(fam))
                out.types[fam] = type;
            continue;
        }
        if (line.empty() || line[0] == '#')
            continue;
        const auto brace = line.find('{');
        if (brace == std::string::npos)
            continue;
        const std::string fam = line.substr(0, brace);
        if (!isTarget(fam))
            continue;
        const auto close = line.find('}', brace + 1);
        if (close == std::string::npos || close + 1 >= line.size() ||
            (line[close + 1] != ' ' && line[close + 1] != '\t'))
        {
            out.valid = false;
            return out;
        }
        const std::string labelText = line.substr(brace + 1, close - brace - 1);
        double value = 0;
        std::istringstream valStream(line.substr(close + 1));
        if (!(valStream >> value) || !std::isfinite(value))
        {
            out.valid = false;
            return out;
        }
        valStream >> std::ws;
        if (!valStream.eof())
        {
            out.valid = false;
            return out;
        }
        if (!out.samples[fam].emplace(labelText, value).second)
        {
            out.valid = false;
            return out;
        }
    }
    return out;
}

bool scrapeUntil(
  const std::string &baseUrl,
  const std::function<bool(const ParsedMetrics &, const std::string &)> &predicate,
  std::string &lastBody
)
{
    auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < deadline)
    {
        const double remaining =
          std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setPath("/metrics");
        const auto [res, resp] = client->sendRequest(req, (std::min)(remaining, 3.0));
        if (res != ::drogon::ReqResult::Ok || !resp || resp->statusCode() != ::drogon::k200OK)
            return false;
        lastBody = std::string(resp->body());
        const auto parsed = parseTargetFamilies(lastBody);
        if (parsed.valid && predicate(parsed, lastBody))
            return true;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds(50)));
    }
    return false;
}

bool runHttpScenario(const std::string &mode, const std::string &baseUrl)
{
    auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
      ::drogon::app().getPlugin("drogon::plugin::PromExporter")
    );
    if (!exporter)
        return false;

    std::string listenerError;
    if (!::fulla::drogon::test::waitForInProcessListener(baseUrl, listenerError))
    {
        std::cerr << "Listener not ready: " << listenerError << "\n";
        return false;
    }

    auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
    auto postForm = [&](const std::string &path, const std::string &auth, const std::string &body) {
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setMethod(::drogon::Post);
        req->setPath(path);
        req->setContentTypeCode(::drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Authorization", auth);
        req->setBody(body);
        return client->sendRequest(req, 5.0);
    };

    const std::string validAuth = makeBasicAuth("mode-test-confidential", "mode-test-secret-value");
    const std::string badAuth = makeBasicAuth("unknown-mode-client", "wrong-secret");

    const std::string unknownTokenBody = "token=nonexistent_token_value_0123456789abcdef";

    {
        const auto [r, resp] = postForm("/oauth2/introspect", validAuth, unknownTokenBody);
        if (r != ::drogon::ReqResult::Ok || !resp || resp->statusCode() != ::drogon::k200OK)
        {
            std::cerr << "introspect 200 failed: reqResult=" << static_cast<int>(r)
                      << " status=" << (resp ? static_cast<int>(resp->statusCode()) : -1)
                      << " body=" << (resp ? std::string(resp->body()) : std::string("<null>"))
                      << "\n";
            return false;
        }
        auto json = resp->getJsonObject();
        if (!json || (*json)["active"].asBool())
        {
            std::cerr << "introspect active!=false\n";
            return false;
        }
    }
    {
        const auto [r, resp] = postForm("/oauth2/revoke", validAuth, unknownTokenBody);
        if (r != ::drogon::ReqResult::Ok || !resp || resp->statusCode() != ::drogon::k200OK)
        {
            std::cerr << "revoke 200 failed\n";
            return false;
        }
    }
    {
        const auto [r, resp] = postForm("/oauth2/introspect", badAuth, unknownTokenBody);
        if (r != ::drogon::ReqResult::Ok || !resp || resp->statusCode() != ::drogon::k401Unauthorized)
        {
            std::cerr << "introspect 401 failed\n";
            return false;
        }
    }
    {
        const auto [r, resp] = postForm("/oauth2/revoke", badAuth, unknownTokenBody);
        if (r != ::drogon::ReqResult::Ok || !resp || resp->statusCode() != ::drogon::k401Unauthorized)
        {
            std::cerr << "revoke 401 failed\n";
            return false;
        }
    }

    const bool expectRaw = (mode != "bounded");
    for (const auto *raw : kRawClientFamilies)
    {
        if (hasCollector(*exporter, raw) != expectRaw)
        {
            std::cerr << "collector existence mismatch for " << raw << " expected=" << expectRaw
                      << "\n";
            return false;
        }
    }

    std::string lastBody;
    const bool ok = scrapeUntil(
      baseUrl,
      [expectRaw](const ParsedMetrics &m, const std::string &) {
          if (m.types.count("oauth2_client_requests_total") != 1 ||
              m.types.at("oauth2_client_requests_total") != "counter" ||
              m.types.count("oauth2_client_errors_total") != 1 ||
              m.types.at("oauth2_client_errors_total") != "counter")
              return false;
          const auto reqIt = m.samples.find("oauth2_client_requests_total");
          const auto errIt = m.samples.find("oauth2_client_errors_total");
          if (reqIt == m.samples.end() || errIt == m.samples.end())
              return false;
          if (reqIt->second.size() != 2 ||
              reqIt->second.count("operation=\"introspect\"") != 1 ||
              reqIt->second.at("operation=\"introspect\"") != 1.0 ||
              reqIt->second.count("operation=\"revoke\"") != 1 ||
              reqIt->second.at("operation=\"revoke\"") != 1.0)
              return false;
          if (errIt->second.size() != 2 ||
              errIt->second.count("operation=\"introspect\",error=\"invalid_client\"") != 1 ||
              errIt->second.at("operation=\"introspect\",error=\"invalid_client\"") != 1.0 ||
              errIt->second.count("operation=\"revoke\",error=\"invalid_client\"") != 1 ||
              errIt->second.at("operation=\"revoke\",error=\"invalid_client\"") != 1.0)
              return false;
          for (const auto *raw : kRawClientFamilies)
          {
              const bool present = m.samples.count(raw) == 1 || m.types.count(raw) == 1;
              if (present != expectRaw)
                  return false;
              if (expectRaw)
              {
                  if (m.samples.at(raw).size() != 1 ||
                      m.samples.at(raw).begin()->second != 1.0)
                      return false;
              }
          }
          return true;
      },
      lastBody
    );
    if (!ok)
    {
        std::cerr << "HTTP scrape verification failed. Last /metrics:\n" << lastBody << "\n";
        return false;
    }
    return true;
}

bool runAdapterScenario(const std::string &scenario)
{
    auto *exporter = dynamic_cast<::drogon::plugin::PromExporter *>(
      ::drogon::app().getPlugin("drogon::plugin::PromExporter")
    );
    if (!exporter)
        return false;

    if (scenario == "legacy_gauge")
    {
        DrogonMetrics legacy(Mode::Legacy);
        for (const auto *raw : kRawClientFamilies)
        {
            legacy.setGauge(raw, {{"client_id", "g1"}}, 7.0);
            if (!hasCollector(*exporter, raw))
                return false;
            auto col = exporter->getCollector(raw);
            if (col->type() != "gauge" || col->collect().front().samples.front().value != 7.0)
                return false;
            // Counter on existing gauge preserves gauge and still increments aggregate.
            Labels lbls = std::string(raw).find("errors") != std::string::npos
              ? Labels{{"client_id", "g1"}, {"error", "invalid_client"}}
              : Labels{{"client_id", "g1"}};
            legacy.incrementCounter(raw, lbls, 1.0);
            if (col->collect().front().samples.front().value != 7.0)
                return false;
        }
        return hasCollector(*exporter, "oauth2_client_requests_total") &&
               hasCollector(*exporter, "oauth2_client_errors_total");
    }

    if (scenario == "bounded_missing")
    {
        DrogonMetrics bounded(Mode::Bounded);
        std::vector<std::thread> workers;
        for (int t = 0; t < 8; ++t)
        {
            workers.emplace_back([&bounded, t] {
                for (int i = 0; i < 100; ++i)
                {
                    const std::string cid = "c-" + std::to_string(t) + "-" + std::to_string(i);
                    bounded.incrementCounter("oauth2_introspect_requests_total", {{"client_id", cid}}, 1);
                    bounded.incrementCounter("oauth2_revocation_requests_total", {{"client_id", cid}}, 1);
                    bounded.incrementCounter("oauth2_introspect_errors_total", {{"client_id", cid}, {"error", "invalid_client"}}, 1);
                    bounded.incrementCounter("oauth2_revocation_errors_total", {{"client_id", cid}, {"error", "weird"}}, 1);
                }
            });
        }
        for (auto &w : workers)
            w.join();

        for (const auto *raw : kRawClientFamilies)
        {
            bounded.setGauge(raw, {{"client_id", "g1"}}, 5);
            bounded.observeHistogram(raw, {{"operation", "token"}, {"storage", "memory"}, {"status_class", "2xx"}}, 0.1);
            if (hasCollector(*exporter, raw))
                return false;
        }
        // Unrelated generic counter, cache counter, and latency histogram still work.
        bounded.incrementCounter("fulla_cache_total", {{"repo", "token"}, {"outcome", "hit"}}, 1);
        bounded.incrementCounter("custom_other_total", {{"k", "v"}}, 2);
        bounded.observeHistogram(
          "oauth2_latency_seconds",
          {{"operation", "token"}, {"storage", "memory"}, {"status_class", "2xx"}},
          0.01
        );
        if (!hasCollector(*exporter, "custom_other_total") ||
            !hasCollector(*exporter, "oauth2_latency_seconds"))
            return false;

        const auto reqGroups = exporter->getCollector("oauth2_client_requests_total")->collect();
        const auto errGroups = exporter->getCollector("oauth2_client_errors_total")->collect();
        if (reqGroups.size() != 2 || errGroups.size() != 2)
            return false;
        for (const auto &g : reqGroups)
            if (g.samples.front().value != 800.0)
                return false;
        for (const auto &g : errGroups)
            if (g.samples.front().value != 800.0)
                return false;
        return true;
    }

    if (scenario == "bounded_counter" || scenario == "bounded_gauge")
    {
        const bool isGauge = (scenario == "bounded_gauge");
        std::map<std::string, std::shared_ptr<::drogon::monitoring::CollectorBase>> pre;
        for (const auto *raw : kRawClientFamilies)
        {
            const bool isErr = std::string(raw).find("errors") != std::string::npos;
            const std::vector<std::string> names = isErr
              ? std::vector<std::string>{"client_id", "error"}
              : std::vector<std::string>{"client_id"};
            const std::vector<std::string> vals = isErr
              ? std::vector<std::string>{"seed", "invalid_client"}
              : std::vector<std::string>{"seed"};
            if (isGauge)
            {
                auto col = std::make_shared<GaugeCollector>(raw, "SeedGauge", names);
                col->metric(vals)->set(10);
                exporter->registerCollector(col);
                pre[raw] = col;
            }
            else
            {
                auto col = std::make_shared<CounterCollector>(raw, "SeedCounter", names);
                col->metric(vals)->increment(10);
                exporter->registerCollector(col);
                pre[raw] = col;
            }
        }
        DrogonMetrics bounded(Mode::Bounded);
        for (const auto *raw : kRawClientFamilies)
        {
            const bool isErr = std::string(raw).find("errors") != std::string::npos;
            Labels lbls = isErr
              ? Labels{{"client_id", "other"}, {"error", "invalid_client"}}
              : Labels{{"client_id", "other"}};
            bounded.incrementCounter(raw, lbls, 1);
            bounded.setGauge(raw, lbls, 99);
            bounded.observeHistogram(raw, lbls, 0.5);
            auto current = exporter->getCollector(raw);
            if (current != pre[raw] || current->collect().size() != 1 ||
                current->collect().front().samples.front().value != 10.0)
                return false;
        }
        return exporter->getCollector("oauth2_client_requests_total")->collect().size() == 2 &&
               exporter->getCollector("oauth2_client_errors_total")->collect().size() == 2;
    }

    if (scenario == "mixed_instances")
    {
        DrogonMetrics legacyFirst(Mode::Legacy);
        legacyFirst.incrementCounter("oauth2_introspect_requests_total", {{"client_id", "c-old"}}, 1);
        auto rawCol = exporter->getCollector("oauth2_introspect_requests_total");
        if (!rawCol || rawCol->collect().size() != 1)
            return false;

        DrogonMetrics bounded(Mode::Bounded);
        bounded.incrementCounter("oauth2_introspect_requests_total", {{"client_id", "c-bounded"}}, 1);
        // Bounded skips raw (still 1 tuple = 1.0) while aggregate reaches 2.0.
        if (exporter->getCollector("oauth2_introspect_requests_total") != rawCol ||
            rawCol->collect().size() != 1 ||
            rawCol->collect().front().samples.front().value != 1.0)
            return false;
        const auto agg = exporter->getCollector("oauth2_client_requests_total")->collect();
        if (agg.size() != 1 || agg.front().samples.front().value != 2.0)
            return false;

        // Another default Legacy writer still writes raw (per-instance boundary, not global).
        DrogonMetrics legacySecond;
        legacySecond.incrementCounter("oauth2_introspect_requests_total", {{"client_id", "c-new"}}, 1);
        return rawCol->collect().size() == 2 &&
               exporter->getCollector("oauth2_client_requests_total")->collect().front().samples.front().value == 3.0;
    }

    std::cerr << "Unknown scenario: " << scenario << "\n";
    return false;
}

}  // namespace

int main(int argc, char **argv)
{
    std::string mode = "default";
    std::string scenario = "http";
    for (int i = 1; i < argc; ++i)
    {
        std::string arg(argv[i]);
        if (arg.rfind("--mode=", 0) == 0)
            mode = arg.substr(7);
        else if (arg.rfind("--scenario=", 0) == 0)
            scenario = arg.substr(11);
    }

    const Json::Value config = buildHostConfig(mode);
    ::trantor::Logger::setLogLevel(::trantor::Logger::kWarn);

    if (mode == "invalid")
    {
        // Invoke the production OAuth2Plugin startup path through Drogon's
        // DrClassMap reflection factory (avoiding Drogon <= 1.9.14's #300 static
        // teardown abort when a plugin throws mid-app().run()).
        Json::Value oauthConfig;
        for (const auto &entry : config["plugins"])
        {
            if (entry.isObject() && entry["name"].asString() == "OAuth2Plugin")
            {
                oauthConfig = entry["config"];
                break;
            }
        }
        std::unique_ptr<::drogon::DrObjectBase> obj(
          ::drogon::DrClassMap::newObject("OAuth2Plugin")
        );
        auto *plugin = dynamic_cast<::OAuth2Plugin *>(obj.get());
        if (!plugin)
        {
            std::cerr << "Failed to instantiate OAuth2Plugin via DrClassMap\n";
            return 1;
        }
        try
        {
            plugin->initAndStart(oauthConfig);
            std::cerr << "Expected startup failure for invalid mode, but initAndStart succeeded\n";
            return 1;
        }
        catch (const std::invalid_argument &ex)
        {
            const std::string msg = ex.what();
            if (msg.find("OAuth2Plugin.config.metrics.client_counter_export") == std::string::npos)
            {
                std::cerr << "Invalid mode threw unexpected message: " << msg << "\n";
                return 1;
            }
            if (plugin->getMetrics() != nullptr || ::drogon::app().isRunning())
            {
                std::cerr << "Plugin left partial metrics or running app after invalid config\n";
                return 1;
            }
            return 0;
        }
        catch (const std::exception &ex)
        {
            std::cerr << "Invalid mode threw wrong exception type: " << ex.what() << "\n";
            return 1;
        }
    }

    auto ready = std::make_shared<std::promise<uint16_t>>();
    auto readyFuture = ready->get_future();
    auto signaled = std::make_shared<std::atomic<bool>>(false);
    auto serverExited = std::make_shared<std::atomic<bool>>(false);
    auto startupError = std::make_shared<std::string>();

    std::thread serverThread([config, ready, signaled, serverExited, startupError] {
        try
        {
            ::drogon::app().setLogLevel(::trantor::Logger::kWarn);
            ::drogon::app().loadConfigJson(config);
            bootstrap::registerAllControllers();
            ::drogon::app().registerBeginningAdvice([ready, signaled, config] {
                bootstrap::wireControllerPluginDependencies();
                bootstrap::wireIdentityServices(config);
                ::drogon::app().getLoop()->queueInLoop([ready, signaled] {
                    bool expected = false;
                    if (signaled->compare_exchange_strong(expected, true))
                    {
                        const auto listeners = ::drogon::app().getListeners();
                        ready->set_value(listeners.empty() ? 0 : listeners.front().toPort());
                    }
                });
            });
            ::drogon::app().run();
        }
        catch (const std::exception &ex)
        {
            *startupError = ex.what();
            bool expected = false;
            if (signaled->compare_exchange_strong(expected, true))
                ready->set_exception(std::current_exception());
        }
        catch (...)
        {
            *startupError = "unknown startup error";
            bool expected = false;
            if (signaled->compare_exchange_strong(expected, true))
                ready->set_exception(std::current_exception());
        }
        serverExited->store(true);
    });

    int exitCode = 1;
    try
    {
        if (readyFuture.wait_for(std::chrono::seconds(15)) != std::future_status::ready)
            throw std::runtime_error("Host startup deadline exceeded");
        const uint16_t port = readyFuture.get();
        if (mode == "invalid")
        {
            std::cerr << "Expected startup failure for invalid mode, but server started\n";
            exitCode = 1;
        }
        else if (port == 0)
        {
            std::cerr << "Host did not bind ephemeral port\n";
            exitCode = 1;
        }
        else
        {
            const std::string baseUrl = "http://127.0.0.1:" + std::to_string(port);
            bool passed = (scenario == "http") ? runHttpScenario(mode, baseUrl)
                                               : runAdapterScenario(scenario);
            exitCode = passed ? 0 : 1;
        }
    }
    catch (const std::exception &ex)
    {
        if (mode == "invalid")
        {
            const std::string msg = ex.what();
            if (msg.find("OAuth2Plugin.config.metrics.client_counter_export") != std::string::npos)
            {
                exitCode = 0;
            }
            else
            {
                std::cerr << "Invalid mode threw unexpected message: " << msg << "\n";
                exitCode = 1;
            }
        }
        else
        {
            std::cerr << "Host failed: " << ex.what() << "\n";
            exitCode = 1;
        }
    }

    if (serverThread.joinable())
    {
        if (!serverExited->load())
        {
            if (auto *loop = ::drogon::app().getLoop())
                loop->queueInLoop([] { ::drogon::app().quit(); });
            else
                ::drogon::app().quit();
        }
        serverThread.join();
    }
    return exitCode;
}
