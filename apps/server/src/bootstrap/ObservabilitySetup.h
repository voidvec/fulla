#pragma once

#include <fulla/common/observability/ITracer.h>
#include <json/json.h>

#include <memory>

namespace bootstrap
{

/**
 * @brief Wire P3-7 O2/O3 observability advices:
 *   - Pre-routing: resolve & cache RequestContext (X-Request-ID + W3C traceparent).
 *   - Post-handling: echo X-Request-ID (+ traceparent when tracing enabled),
 *     emit HTTP server root span via OtlpHttpTracer, and emit structured JSON
 *     request-completion logs when `custom_config.observability.logging.format == "json"`.
 */
void setupObservability(const Json::Value &config);

/// Flush and join the background OTLP exporter thread cleanly during shutdown.
void shutdownObservability();

/// Access the process-wide tracer (nullptr when tracing is disabled).
std::shared_ptr<fulla::common::observability::ITracer> getGlobalTracer();

}  // namespace bootstrap
