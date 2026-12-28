#pragma once

#include <drogon/HttpRequest.h>
#include <fulla/common/observability/TraceContext.h>

#include <cstdint>
#include <string>

namespace fulla::drogon::observability
{

// Scalar attribute keys stored in drogon::HttpRequest::attributes() to avoid
// custom-struct std::any cross-TU type-identity issues (P3-7 R2 review).
inline constexpr const char *kAttrRequestId = "fulla.request_id";
inline constexpr const char *kAttrTraceId = "fulla.trace_id";
inline constexpr const char *kAttrSpanId = "fulla.span_id";
inline constexpr const char *kAttrParentSpanId = "fulla.parent_span_id";
inline constexpr const char *kAttrTraceSampled = "fulla.trace_sampled";
inline constexpr const char *kAttrReqStartNs = "fulla.req_start_ns";
// H-5: 10-byte key fits SSO on MSVC/libstdc++/libc++; marks requests
// dispatched through CoroTrampoline::dispatchCoro() when tagging is enabled.
inline constexpr const char *kAttrAsyncModeCoro = "fulla.coro";

void setAsyncModeTaggingEnabled(bool enabled) noexcept;
bool isAsyncModeTaggingEnabled() noexcept;
std::uint64_t coroDispatchedCount() noexcept;
void markRequestCoroDispatched(const ::drogon::HttpRequestPtr &req) noexcept;

inline const char *getRequestAsyncMode(const ::drogon::HttpRequestPtr &req) noexcept
{
    if (!req)
        return "callback";
    try
    {
        // Drogon Attributes::get<bool>() returns false when the key is absent,
        // avoiding a redundant std::map lookup on the hot path.
        if (auto attrs = req->attributes(); attrs && attrs->get<bool>(kAttrAsyncModeCoro))
            return "coro";
    }
    catch (...)
    {
    }
    return "callback";
}

inline void storeRequestContext(
  const ::drogon::HttpRequestPtr &req,
  const fulla::common::observability::RequestContext &ctx,
  int64_t startTimeUnixNano
)
{
    if (!req || !req->attributes())
        return;
    auto attrs = req->attributes();
    attrs->insert(kAttrRequestId, ctx.requestId);
    attrs->insert(kAttrTraceId, ctx.trace.traceId);
    attrs->insert(kAttrSpanId, ctx.trace.spanId);
    attrs->insert(kAttrParentSpanId, ctx.trace.parentSpanId);
    attrs->insert(kAttrTraceSampled, ctx.trace.sampled);
    attrs->insert(kAttrReqStartNs, startTimeUnixNano);
}

inline fulla::common::observability::RequestContext loadRequestContext(
  const ::drogon::HttpRequestPtr &req
)
{
    fulla::common::observability::RequestContext ctx;
    if (!req || !req->attributes())
        return ctx;
    auto attrs = req->attributes();
    try
    {
        if (attrs->find(kAttrRequestId))
            ctx.requestId = attrs->get<std::string>(kAttrRequestId);
        if (attrs->find(kAttrTraceId))
            ctx.trace.traceId = attrs->get<std::string>(kAttrTraceId);
        if (attrs->find(kAttrSpanId))
            ctx.trace.spanId = attrs->get<std::string>(kAttrSpanId);
        if (attrs->find(kAttrParentSpanId))
            ctx.trace.parentSpanId = attrs->get<std::string>(kAttrParentSpanId);
        if (attrs->find(kAttrTraceSampled))
        {
            ctx.trace.sampled = attrs->get<bool>(kAttrTraceSampled);
            ctx.trace.traceFlags = ctx.trace.sampled ? 0x01u : 0x00u;
        }
    }
    catch (...)
    {
    }
    return ctx;
}

inline int64_t loadRequestStartNs(const ::drogon::HttpRequestPtr &req)
{
    if (!req || !req->attributes())
        return 0;
    try
    {
        if (req->attributes()->find(kAttrReqStartNs))
            return req->attributes()->get<int64_t>(kAttrReqStartNs);
    }
    catch (...)
    {
    }
    return 0;
}

}  // namespace fulla::drogon::observability
