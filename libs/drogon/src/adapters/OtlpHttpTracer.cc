#include <fulla/drogon/adapters/OtlpHttpTracer.h>
#include <fulla/common/observability/StructuredLogger.h>

#include <curl/curl.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace fulla::drogon::adapters
{

namespace
{
size_t discardCurlBody(char * /*ptr*/, size_t size, size_t nmemb, void * /*userdata*/)
{
    return size * nmemb;
}
}  // namespace

OtlpHttpTracer::OtlpHttpTracer(OtlpHttpTracerConfig config, OtlpHttpTransport transport)
    : config_(std::move(config)),
      transport_(transport ? std::move(transport) : defaultCurlTransport)
{
    if (config_.maxQueueSize == 0)
        config_.maxQueueSize = 2048;
    if (config_.maxBatchSize == 0)
        config_.maxBatchSize = 128;
    if (config_.batchIntervalMs <= 0)
        config_.batchIntervalMs = 2000;
    if (config_.timeoutMs <= 0)
        config_.timeoutMs = 3000;
    if (std::isnan(config_.sampleRatio) || config_.sampleRatio < 0.0)
        config_.sampleRatio = 0.0;
    if (config_.sampleRatio > 1.0)
        config_.sampleRatio = 1.0;

    if (config_.enabled)
    {
        worker_ = std::thread([this]() { workerLoop(); });
    }
}

OtlpHttpTracer::~OtlpHttpTracer()
{
    shutdown();
}

std::string OtlpHttpTracer::randomHexBytes(size_t numBytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::vector<unsigned char> buf(numBytes, 0);
    if (RAND_bytes(buf.data(), static_cast<int>(numBytes)) != 1)
    {
        // Deterministic fallback if CSPRNG transiently unavailable; ensure non-zero.
        const auto now = static_cast<uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count()
        );
        for (size_t i = 0; i < numBytes; ++i)
            buf[i] = static_cast<unsigned char>((now >> ((i % 8) * 8)) ^ (i * 31 + 7));
    }
    bool allZero = true;
    for (auto b : buf)
    {
        if (b != 0)
        {
            allZero = false;
            break;
        }
    }
    if (allZero && !buf.empty())
        buf.back() = 1;

    std::string out;
    out.reserve(numBytes * 2);
    for (unsigned char b : buf)
    {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

bool OtlpHttpTracer::shouldSample(const std::string &traceId) const
{
    if (!config_.enabled || config_.sampleRatio <= 0.0)
        return false;
    if (config_.sampleRatio >= 1.0)
        return true;
    // Deterministic head-sampling based on last 8 hex digits of traceId.
    uint32_t bucket = 0;
    const size_t start = traceId.size() >= 8 ? traceId.size() - 8 : 0;
    for (size_t i = start; i < traceId.size(); ++i)
    {
        const char c = traceId[i];
        uint32_t nib = (c >= '0' && c <= '9') ? static_cast<uint32_t>(c - '0')
                                              : static_cast<uint32_t>(10 + (c - 'a'));
        bucket = (bucket << 4) | (nib & 0x0Fu);
    }
    const double normalized = static_cast<double>(bucket) / static_cast<double>(0xFFFFFFFFu);
    return normalized < config_.sampleRatio;
}

fulla::common::observability::TraceContext OtlpHttpTracer::startRootContext(
  const std::optional<fulla::common::observability::TraceContext> &incomingParent
) const
{
    fulla::common::observability::TraceContext ctx;
    if (incomingParent && incomingParent->traceId.size() == 32 &&
        incomingParent->parentSpanId.size() == 16)
    {
        ctx.traceId = incomingParent->traceId;
        ctx.parentSpanId = incomingParent->parentSpanId;
        ctx.spanId = randomHexBytes(8);
        // Gate remote-parent sampling by configured sampleRatio so unauthenticated
        // clients cannot force 100% export when sampleRatio < 1.0.
        ctx.sampled = config_.enabled && shouldSample(ctx.traceId);
        ctx.traceFlags = ctx.sampled ? 0x01u : 0x00u;
        return ctx;
    }

    ctx.traceId = randomHexBytes(16);
    ctx.spanId = randomHexBytes(8);
    ctx.sampled = shouldSample(ctx.traceId);
    ctx.traceFlags = ctx.sampled ? 0x01u : 0x00u;
    return ctx;
}

fulla::common::observability::TraceContext OtlpHttpTracer::startChildContext(
  const fulla::common::observability::TraceContext &parent
) const
{
    fulla::common::observability::TraceContext child;
    child.traceId = parent.traceId.size() == 32 ? parent.traceId : randomHexBytes(16);
    child.parentSpanId = parent.spanId;
    child.spanId = randomHexBytes(8);
    child.sampled = config_.enabled && parent.sampled;
    child.traceFlags = child.sampled ? 0x01u : 0x00u;
    return child;
}

void OtlpHttpTracer::recordSpan(fulla::common::observability::SpanData span)
{
    if (!config_.enabled)
        return;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopRequested_)
            return;
        if (queue_.size() >= config_.maxQueueSize)
        {
            droppedSpans_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        queue_.push_back(std::move(span));
        notify = queue_.size() >= config_.maxBatchSize;
    }
    if (notify)
        cv_.notify_one();
}

Json::Value OtlpHttpTracer::buildOtlpPayload(
  const std::vector<fulla::common::observability::SpanData> &batch
) const
{
    Json::Value root(Json::objectValue);
    Json::Value resourceSpans(Json::arrayValue);
    Json::Value rs(Json::objectValue);

    Json::Value resource(Json::objectValue);
    Json::Value resAttrs(Json::arrayValue);
    auto addAttr = [](Json::Value &arr, const std::string &k, const std::string &v) {
        Json::Value attr(Json::objectValue);
        attr["key"] = k;
        attr["value"]["stringValue"] =
          fulla::common::observability::sanitizeLogMessage(v, 512);
        arr.append(attr);
    };
    addAttr(resAttrs, "service.name", config_.serviceName);
    addAttr(resAttrs, "service.version", config_.serviceVersion);
    resource["attributes"] = resAttrs;
    rs["resource"] = resource;

    Json::Value scopeSpans(Json::arrayValue);
    Json::Value ss(Json::objectValue);
    ss["scope"]["name"] = "fulla.observability";
    ss["scope"]["version"] = config_.serviceVersion;

    Json::Value spans(Json::arrayValue);
    for (const auto &s : batch)
    {
        Json::Value sp(Json::objectValue);
        sp["traceId"] = s.traceId;
        sp["spanId"] = s.spanId;
        if (!s.parentSpanId.empty())
            sp["parentSpanId"] = s.parentSpanId;
        sp["name"] = fulla::common::observability::sanitizeLogMessage(s.name, 128);
        sp["kind"] = static_cast<int>(s.kind);
        // OTLP/HTTP JSON protobuf 64-bit integer mapping uses decimal strings.
        sp["startTimeUnixNano"] = std::to_string(s.startTimeUnixNano);
        sp["endTimeUnixNano"] = std::to_string(s.endTimeUnixNano);

        Json::Value attrs(Json::arrayValue);
        for (const auto &[k, v] : s.attributes)
        {
            addAttr(attrs, k, v);
        }
        sp["attributes"] = attrs;

        Json::Value status(Json::objectValue);
        status["code"] = s.statusOk ? 1 : 2;  // 1=STATUS_CODE_OK, 2=STATUS_CODE_ERROR
        if (!s.statusMessage.empty())
        {
            status["message"] =
              fulla::common::observability::sanitizeLogMessage(s.statusMessage, 256);
        }
        sp["status"] = status;
        spans.append(sp);
    }
    ss["spans"] = spans;
    scopeSpans.append(ss);
    rs["scopeSpans"] = scopeSpans;
    resourceSpans.append(rs);
    root["resourceSpans"] = resourceSpans;
    return root;
}

OtlpHttpResponse OtlpHttpTracer::defaultCurlTransport(const OtlpHttpRequest &req)
{
    OtlpHttpResponse resp;
    CURL *curl = curl_easy_init();
    if (!curl)
    {
        resp.transportError = "curl_easy_init failed";
        return resp;
    }
    struct curl_slist *hdrs = nullptr;
    for (const auto &[k, v] : req.headers)
        hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());

    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.body.size()));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, req.timeoutMs);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, req.timeoutMs);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discardCurlBody);

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK)
        resp.transportError = curl_easy_strerror(rc);
    else
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);

    if (hdrs)
        curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return resp;
}

void OtlpHttpTracer::exportBatch(
  const std::vector<fulla::common::observability::SpanData> &batch
)
{
    if (batch.empty() || !transport_)
        return;
    const Json::Value payload = buildOtlpPayload(batch);
    Json::StreamWriterBuilder sw;
    sw["indentation"] = "";

    OtlpHttpRequest req;
    req.url = config_.endpoint;
    req.headers = config_.headers;
    req.headers.emplace_back("Content-Type", "application/json");
    req.body = Json::writeString(sw, payload);
    req.timeoutMs = config_.timeoutMs;

    const auto resp = transport_(req);
    if (resp.transportError.empty() && resp.statusCode >= 200 && resp.statusCode < 300)
    {
        exportedSpans_.fetch_add(batch.size(), std::memory_order_relaxed);
    }
    else
    {
        exportFailures_.fetch_add(1, std::memory_order_relaxed);
    }
}

void OtlpHttpTracer::workerLoop()
{
    constexpr auto kMaxShutdownDrain = std::chrono::milliseconds(5000);
    std::optional<std::chrono::steady_clock::time_point> shutdownDeadline;
    while (true)
    {
        std::vector<fulla::common::observability::SpanData> batch;
        bool exiting = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(
              lock,
              std::chrono::milliseconds(config_.batchIntervalMs),
              [this]() { return stopRequested_ || queue_.size() >= config_.maxBatchSize; }
            );
            if (stopRequested_ && !shutdownDeadline.has_value())
                shutdownDeadline = std::chrono::steady_clock::now() + kMaxShutdownDrain;
            if (shutdownDeadline.has_value() &&
                std::chrono::steady_clock::now() >= *shutdownDeadline)
            {
                droppedSpans_.fetch_add(queue_.size(), std::memory_order_relaxed);
                queue_.clear();
                return;
            }
            const size_t n = (std::min)(queue_.size(), config_.maxBatchSize);
            batch.reserve(n);
            for (size_t i = 0; i < n; ++i)
            {
                batch.push_back(std::move(queue_.front()));
                queue_.pop_front();
            }
            exiting = stopRequested_ && queue_.empty();
        }
        if (!batch.empty())
            exportBatch(batch);
        if (exiting)
            return;
    }
}

void OtlpHttpTracer::flush()
{
    if (!config_.enabled)
        return;
    while (true)
    {
        std::vector<fulla::common::observability::SpanData> batch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.empty())
                break;
            const size_t n = (std::min)(queue_.size(), config_.maxBatchSize);
            batch.reserve(n);
            for (size_t i = 0; i < n; ++i)
            {
                batch.push_back(std::move(queue_.front()));
                queue_.pop_front();
            }
        }
        exportBatch(batch);
    }
}

void OtlpHttpTracer::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopRequested_)
            return;
        stopRequested_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
}

}  // namespace fulla::drogon::adapters
