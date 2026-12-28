#include <fulla/drogon/observability/RequestContextHelper.h>

#include <atomic>

namespace fulla::drogon::observability
{

namespace
{

// Separate read-mostly flag and write-heavy counter onto distinct cache lines
// to eliminate false sharing across IO threads, and keep storage in one TU to
// prevent DSO/DLL split-state across shared-library boundaries.
// Placing alignas(64) directly on the variables avoids MSVC C4324 struct
// padding warnings under /W4 /WX.
alignas(64) std::atomic<bool> gAsyncModeTaggingEnabled{false};
alignas(64) std::atomic<std::uint64_t> gCoroDispatchedCount{0};

}  // namespace

void setAsyncModeTaggingEnabled(bool enabled) noexcept
{
    gAsyncModeTaggingEnabled.store(enabled, std::memory_order_release);
}

bool isAsyncModeTaggingEnabled() noexcept
{
    return gAsyncModeTaggingEnabled.load(std::memory_order_acquire);
}

std::uint64_t coroDispatchedCount() noexcept
{
    return gCoroDispatchedCount.load(std::memory_order_relaxed);
}

void markRequestCoroDispatched(const ::drogon::HttpRequestPtr &req) noexcept
{
    // Zero-overhead fast path: when neither JSON logging nor OTLP tracing is
    // enabled, avoid both atomic RMW cache-line bouncing and Attributes alloc.
    if (!isAsyncModeTaggingEnabled() || !req)
        return;
    gCoroDispatchedCount.fetch_add(1, std::memory_order_relaxed);
    try
    {
        if (auto attrs = req->attributes())
            attrs->insert(kAttrAsyncModeCoro, true);
    }
    catch (...)
    {
    }
}

}  // namespace fulla::drogon::observability
