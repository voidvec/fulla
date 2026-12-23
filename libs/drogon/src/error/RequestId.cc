#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/adapters/OpenSslUuidGenerator.h>
#include <fulla/drogon/observability/RequestContextHelper.h>

#include <array>
#include <functional>
#include <mutex>

namespace fulla::common::error
{

bool RequestId::isValid(const std::string &v)
{
    // Must be non-empty and at most 128 characters (Requirement 6.3 / 6.5).
    if (v.empty() || v.size() > 128)
    {
        return false;
    }

    // Only ASCII alphanumerics and `-`/`_` are permitted.
    for (const unsigned char c : v)
    {
        const bool isAlnum =
          (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!isAlnum && c != '-' && c != '_')
        {
            return false;
        }
    }
    return true;
}

std::string RequestId::generate()
{
    // Task 14 (design.md §5.6): migrated off ::drogon::utils::getUuid() onto
    // the fulla::common::ports::IUuidGenerator Adapter implementation
    // (OpenSslUuidGenerator), same convention as observability/AuditLogger.
    // generate() yields a 36-char hyphenated UUID, which is non-empty,
    // within 1..128 and unique across requests on the same instance --
    // identical contract to the ::drogon::utils::getUuid() call it replaces.
    static fulla::drogon::adapters::OpenSslUuidGenerator uuidGenerator;
    return uuidGenerator.generate();
}

namespace
{
// Striped mutex table keyed by the HttpRequest Attributes pointer so concurrent
// async callbacks on the SAME request are synchronized without serializing
// unrelated requests behind a single global mutex (#564).
constexpr size_t kAttrMutexStripes = 64;

std::mutex &requestIdAttrMutexFor(const void *attrsPtr)
{
    static std::array<std::mutex, kAttrMutexStripes> stripes;
    const size_t idx = std::hash<const void *>{}(attrsPtr) & (kAttrMutexStripes - 1);
    return stripes[idx];
}
}  // namespace

std::string RequestId::resolve(const ::drogon::HttpRequestPtr &req)
{
    if (req)
    {
        if (auto attrs = req->attributes())
        {
            auto &stripe = requestIdAttrMutexFor(attrs.get());
            {
                std::lock_guard<std::mutex> lock(stripe);
                try
                {
                    if (attrs->find(fulla::drogon::observability::kAttrRequestId))
                    {
                        const auto cached =
                          attrs->get<std::string>(fulla::drogon::observability::kAttrRequestId);
                        if (!cached.empty())
                            return cached;
                    }
                }
                catch (...)
                {
                }
            }
            const std::string header = req->getHeader(kHeader);
            const std::string candidate = isValid(header) ? header : generate();
            {
                std::lock_guard<std::mutex> lock(stripe);
                try
                {
                    if (attrs->find(fulla::drogon::observability::kAttrRequestId))
                    {
                        const auto existing =
                          attrs->get<std::string>(fulla::drogon::observability::kAttrRequestId);
                        if (!existing.empty())
                            return existing;
                    }
                }
                catch (...)
                {
                }
                attrs->insert(fulla::drogon::observability::kAttrRequestId, candidate);
            }
            return candidate;
        }
        const std::string header = req->getHeader(kHeader);
        return isValid(header) ? header : generate();
    }
    return generate();
}

}  // namespace fulla::common::error
