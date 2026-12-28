#include "ObservabilitySetup.h"

#include <drogon/drogon.h>
#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/observability/StructuredLogger.h>
#include <fulla/common/observability/TraceContext.h>
#include <fulla/drogon/adapters/OtlpHttpTracer.h>
#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/observability/RequestContextHelper.h>

#include <atomic>
#include <iostream>
#include <mutex>
#include <string>

namespace bootstrap
{

namespace
{

struct ObservabilityState
{
    std::mutex mutex;
    std::shared_ptr<fulla::drogon::adapters::OtlpHttpTracer> tracer;
    // Non-owning atomic pointer valid from setupObservability() until
    // shutdownObservability() (after drogon::app().run() exits), removing
    // per-request mutex acquisitions in PreRouting/PostHandling (#564).
    std::atomic<fulla::drogon::adapters::OtlpHttpTracer *> activeTracer{nullptr};
    std::atomic<int> logFormat{
      static_cast<int>(fulla::common::observability::LogFormat::Text)
    };
    std::atomic<bool> tracingEnabled{false};
};

ObservabilityState &obsState()
{
    static ObservabilityState state;
    return state;
}

void writeAtomicJsonLine(std::string line)
{
    line.push_back('\n');
    static std::mutex jsonStdoutMutex;
    std::lock_guard<std::mutex> lock(jsonStdoutMutex);
    std::cout.write(line.data(), static_cast<std::streamsize>(line.size()));
}

}  // namespace

void setupObservability(const Json::Value &config)
{
    fulla::drogon::adapters::OtlpHttpTracerConfig tcfg;
    auto logFmt = fulla::common::observability::LogFormat::Text;

    if (config.isMember("custom_config") && config["custom_config"].isObject() &&
        config["custom_config"].isMember("observability") &&
        config["custom_config"]["observability"].isObject())
    {
        const auto &obs = config["custom_config"]["observability"];
        if (obs.isMember("logging") && obs["logging"].isObject())
        {
            logFmt = fulla::common::observability::parseLogFormat(
              obs["logging"].get("format", "text").asString()
            );
        }
        if (obs.isMember("tracing") && obs["tracing"].isObject())
        {
            const auto &tr = obs["tracing"];
            if (tr.isMember("enabled") && tr["enabled"].isBool())
                tcfg.enabled = tr["enabled"].asBool();
            if (tr.isMember("endpoint") && tr["endpoint"].isString() &&
                !tr["endpoint"].asString().empty())
                tcfg.endpoint = tr["endpoint"].asString();
            if (tr.isMember("service_name") && tr["service_name"].isString() &&
                !tr["service_name"].asString().empty())
                tcfg.serviceName = tr["service_name"].asString();
            if (tr.isMember("sample_ratio") && tr["sample_ratio"].isNumeric())
                tcfg.sampleRatio = tr["sample_ratio"].asDouble();
            if (tr.isMember("max_queue_size") && tr["max_queue_size"].isUInt64())
                tcfg.maxQueueSize = static_cast<size_t>(tr["max_queue_size"].asUInt64());
            if (tr.isMember("timeout_ms") && tr["timeout_ms"].isInt64())
                tcfg.timeoutMs = static_cast<long>(tr["timeout_ms"].asInt64());
        }
    }

    if (const char *envFmt =
          fulla::common::config::ConfigManager::getEnv("FULLA_LOG_FORMAT");
        envFmt && *envFmt != '\0')
    {
        logFmt = fulla::common::observability::parseLogFormat(envFmt);
    }
    if (const char *envOtel =
          fulla::common::config::ConfigManager::getEnv("FULLA_OTEL_ENABLED");
        envOtel && (std::string(envOtel) == "true" || std::string(envOtel) == "1"))
    {
        tcfg.enabled = true;
    }
    if (const char *envEndpoint =
          fulla::common::config::ConfigManager::getEnv("FULLA_OTEL_ENDPOINT");
        envEndpoint && *envEndpoint != '\0')
    {
        tcfg.endpoint = envEndpoint;
    }

    if (logFmt == fulla::common::observability::LogFormat::Json)
    {
        // Route all trantor LOG_* application logs through the sanitized
        // structured JSON formatter with atomic per-line writes, preserving
        // the real severity emitted in trantor's header prefix.
        trantor::Logger::setOutputFunction(
          [](const char *msg, const uint64_t len) {
              std::string raw(msg, static_cast<size_t>(len));
              while (!raw.empty() && (raw.back() == '\n' || raw.back() == '\r'))
                  raw.pop_back();
              auto level = fulla::common::ports::LogLevel::Info;
              const std::string_view head(raw.data(), std::min<size_t>(raw.size(), 64));
              if (head.find(" FATAL ") != std::string_view::npos)
                  level = fulla::common::ports::LogLevel::Fatal;
              else if (head.find(" ERROR ") != std::string_view::npos)
                  level = fulla::common::ports::LogLevel::Error;
              else if (head.find(" WARN ") != std::string_view::npos ||
                       head.find(" WARN  ") != std::string_view::npos)
                  level = fulla::common::ports::LogLevel::Warn;
              else if (head.find(" DEBUG ") != std::string_view::npos)
                  level = fulla::common::ports::LogLevel::Debug;
              else if (head.find(" TRACE ") != std::string_view::npos)
                  level = fulla::common::ports::LogLevel::Trace;
              writeAtomicJsonLine(
                fulla::common::observability::formatStructuredLogJson(
                  level, "app", raw, nullptr, {}
                )
              );
          },
          []() { std::cout.flush(); }
        );
    }

    std::shared_ptr<fulla::drogon::adapters::OtlpHttpTracer> tracer;
    if (tcfg.enabled)
    {
        tracer = std::make_shared<fulla::drogon::adapters::OtlpHttpTracer>(tcfg);
        LOG_INFO << "ObservabilitySetup: OTLP/HTTP tracer enabled (endpoint=" << tcfg.endpoint
                 << ", sample_ratio=" << tcfg.sampleRatio << ")";
    }

    {
        std::lock_guard<std::mutex> lock(obsState().mutex);
        obsState().tracer = tracer;
        obsState().activeTracer.store(tracer.get(), std::memory_order_release);
        obsState().logFormat.store(static_cast<int>(logFmt), std::memory_order_release);
        obsState().tracingEnabled.store(tcfg.enabled, std::memory_order_release);
    }
    fulla::drogon::observability::setAsyncModeTaggingEnabled(
      tcfg.enabled || logFmt == fulla::common::observability::LogFormat::Json
    );

    ::drogon::app().registerPreRoutingAdvice([](const ::drogon::HttpRequestPtr &req) {
        if (!req)
            return;
        const bool tracing = obsState().tracingEnabled.load(std::memory_order_acquire);
        const auto fmt = static_cast<fulla::common::observability::LogFormat>(
          obsState().logFormat.load(std::memory_order_acquire)
        );
        // Zero-overhead fast path when neither OTLP tracing nor JSON access
        // logging is enabled: avoid per-request global mutex locks, OpenSSL
        // CSPRNG UUID generation, and attribute-map allocations on hot paths.
        if (!tracing && fmt != fulla::common::observability::LogFormat::Json)
            return;

        fulla::common::observability::RequestContext ctx;
        ctx.requestId = fulla::common::error::RequestId::resolve(req);

        auto *activeTracer =
          tracing ? obsState().activeTracer.load(std::memory_order_acquire) : nullptr;
        if (activeTracer)
        {
            const auto incoming =
              fulla::common::observability::parseTraceparent(req->getHeader("traceparent"));
            ctx.trace = activeTracer->startRootContext(incoming);
        }

        fulla::drogon::observability::storeRequestContext(
          req, ctx, fulla::common::observability::nowUnixNano()
        );
    });

    ::drogon::app().registerPreSendingAdvice(
      [](const ::drogon::HttpRequestPtr &req, const ::drogon::HttpResponsePtr &resp) {
          if (!req || !resp)
              return;
          constexpr const char *kRequestIdHeader = "X-Request-ID";
          const bool tracing = obsState().tracingEnabled.load(std::memory_order_acquire);
          const auto fmt = static_cast<fulla::common::observability::LogFormat>(
            obsState().logFormat.load(std::memory_order_acquire)
          );
          if (!tracing && fmt != fulla::common::observability::LogFormat::Json)
          {
              // Fast path: echo a valid caller-supplied X-Request-ID without
              // touching RNG, mutexes, or route normalization.
              const std::string &incomingId = req->getHeader(kRequestIdHeader);
              if (!incomingId.empty() &&
                  fulla::common::error::RequestId::isValid(incomingId) &&
                  resp->getHeader(kRequestIdHeader).empty())
              {
                  resp->addHeader(kRequestIdHeader, incomingId);
              }
              return;
          }

          const auto ctx = fulla::drogon::observability::loadRequestContext(req);
          if (!ctx.requestId.empty() && resp->getHeader(kRequestIdHeader).empty())
          {
              resp->addHeader(kRequestIdHeader, ctx.requestId);
          }

          auto *activeTracer =
            tracing ? obsState().activeTracer.load(std::memory_order_acquire) : nullptr;

          const std::string route =
            fulla::common::observability::normalizeHttpRouteTemplate(req->path());
          const int status = static_cast<int>(resp->getStatusCode());
          const char *asyncMode = fulla::drogon::observability::getRequestAsyncMode(req);

          if (activeTracer && ctx.trace.isValid())
          {
              const std::string tp = fulla::common::observability::formatTraceparent(ctx.trace);
              if (!tp.empty() && resp->getHeader("traceparent").empty())
                  resp->addHeader("traceparent", tp);

              if (ctx.trace.sampled)
              {
                  const int64_t startNs = fulla::drogon::observability::loadRequestStartNs(req);
                  const int64_t endNs = fulla::common::observability::nowUnixNano();
                  fulla::common::observability::SpanData span;
                  span.traceId = ctx.trace.traceId;
                  span.spanId = ctx.trace.spanId;
                  span.parentSpanId = ctx.trace.parentSpanId;
                  span.name = std::string(req->methodString()) + " " + route;
                  span.kind = fulla::common::observability::SpanKind::Server;
                  span.startTimeUnixNano = startNs > 0 ? startNs : endNs;
                  span.endTimeUnixNano = endNs >= span.startTimeUnixNano ? endNs : span.startTimeUnixNano;
                  span.statusOk = status < 500;
                  span.attributes.emplace_back("http.method", std::string(req->methodString()));
                  span.attributes.emplace_back("http.route", route);
                  span.attributes.emplace_back("http.status_code", std::to_string(status));
                  span.attributes.emplace_back("request_id", ctx.requestId);
                  span.attributes.emplace_back("async.mode", asyncMode);
                  activeTracer->recordSpan(std::move(span));
              }
          }

          if (fmt == fulla::common::observability::LogFormat::Json)
          {
              const auto level = status >= 500 ? fulla::common::ports::LogLevel::Error
                                 : status >= 400 ? fulla::common::ports::LogLevel::Warn
                                                 : fulla::common::ports::LogLevel::Info;
              std::string line = fulla::common::observability::formatStructuredLogJson(
                level,
                "http",
                std::string(req->methodString()) + " " + route + " -> " + std::to_string(status),
                &ctx,
                {{"http.method", std::string(req->methodString())},
                 {"http.route", route},
                 {"http.status_code", std::to_string(status)},
                 {"async.mode", asyncMode}}
              );
              writeAtomicJsonLine(std::move(line));
          }
      }
    );
}

void shutdownObservability()
{
    fulla::drogon::observability::setAsyncModeTaggingEnabled(false);
    std::shared_ptr<fulla::drogon::adapters::OtlpHttpTracer> tracer;
    {
        std::lock_guard<std::mutex> lock(obsState().mutex);
        obsState().activeTracer.store(nullptr, std::memory_order_release);
        tracer = std::move(obsState().tracer);
        obsState().logFormat.store(
          static_cast<int>(fulla::common::observability::LogFormat::Text),
          std::memory_order_release
        );
        obsState().tracingEnabled.store(false, std::memory_order_release);
    }
    if (tracer)
        tracer->shutdown();
}

std::shared_ptr<fulla::common::observability::ITracer> getGlobalTracer()
{
    std::lock_guard<std::mutex> lock(obsState().mutex);
    return obsState().tracer;
}

}  // namespace bootstrap
