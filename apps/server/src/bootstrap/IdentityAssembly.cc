#include "IdentityAssembly.h"
#include "bootstrap/WebhookTransport.h"
#include <fulla/common/observability/AuditActions.h>

#include <fulla/common/observability/AuditEvent.h>
#include <fulla/drogon/adapters/BackchannelLogoutNotifier.h>
#include <fulla/drogon/adapters/DrogonOAuthHttpClient.h>
#include <fulla/drogon/observability/AuditLogger.h>
#include <fulla/drogon/controllers/AuthProvidersController.h>
#ifdef WITH_SOCIAL
#include <fulla/drogon/controllers/GitHubController.h>
#include <fulla/drogon/controllers/GoogleController.h>
#include <fulla/drogon/controllers/WeChatController.h>
#endif  // WITH_SOCIAL
#include <fulla/drogon/controllers/AuthorizationEndpointController.h>
#include <fulla/drogon/controllers/MfaController.h>
#include <fulla/drogon/controllers/PasswordResetController.h>
#include <fulla/drogon/controllers/SessionController.h>
#include <fulla/drogon/controllers/UserSelfServiceController.h>
#include <fulla/drogon/controllers/WebhookAdminController.h>
#include <fulla/drogon/controllers/ScimController.h>
#ifdef WITH_WEBAUTHN
#include <fulla/drogon/controllers/WebAuthnController.h>
#endif  // WITH_WEBAUTHN
#include <fulla/identity/AuthService.h>
#include <fulla/identity/IMfaRepository.h>
#include <fulla/identity/ISessionStore.h>
#include <fulla/identity/IWebAuthnRepository.h>
#include <fulla/identity/MemorySessionStore.h>
#include <fulla/identity/MfaService.h>
#include <fulla/identity/SessionManager.h>
#include <fulla/identity/SocialAuthService.h>
#include <fulla/identity/SocialLinkService.h>
#include <fulla/identity/WebAuthnService.h>
#include <fulla/identity/WebhookDeliveryService.h>
#include <fulla/identity/ScimService.h>
#include <fulla/drogon/adapters/RedisSessionStore.h>
#include <fulla/drogon/adapters/RedisSocialLinkStateStore.h>
#include <fulla/drogon/adapters/RedisSocialLoginStateStore.h>
#include <fulla/drogon/services/SocialLoginGuard.h>
#include <fulla/common/utils/SocialAuthConfig.h>
#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/storage/postgres/PostgresIdentityRepository.h>
#include <fulla/storage/postgres/PostgresMfaRepository.h>
#include <fulla/storage/postgres/PostgresSocialAccountRepository.h>
#include <fulla/storage/postgres/PostgresUpstreamProviderRepository.h>
#include <fulla/storage/postgres/PostgresWebAuthnRepository.h>
#include <fulla/storage/postgres/PostgresWebhookRepository.h>
#include <fulla/storage/postgres/PostgresScimRepository.h>
#include <drogon/DrClassMap.h>
#include <drogon/drogon.h>
#ifdef WITH_SOCIAL
// P2-1: OIDC-in upstream federation (registry runtime + controllers).
#include <fulla/drogon/controllers/UpstreamLoginController.h>
#include <fulla/drogon/controllers/UpstreamProviderAdminController.h>
#include <fulla/drogon/services/UpstreamProviderRuntime.h>
#include <fulla/identity/OidcUpstreamAuthService.h>
#endif  // WITH_SOCIAL

#include <string>
#include <vector>
#include <fulla/drogon/adapters/OpenSslCryptoProvider.h>
#include <fulla/drogon/adapters/OpenSslUuidGenerator.h>
#include <fulla/drogon/adapters/SystemClock.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/common/ports/IConsentChallengeStore.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>
#include <fulla/drogon/adapters/RedisConsentChallengeStore.h>
#include <fulla/drogon/adapters/RedisFailureRateLimiter.h>
#include <fulla/drogon/adapters/RedisSessionStateBridge.h>
#include <fulla/drogon/controllers/ConsentContextController.h>
#include <fulla/drogon/controllers/TokenEndpointController.h>
#include <fulla/drogon/services/EmailVerificationService.h>
#ifdef WITH_WEBAUTHN
#include <fulla/identity/IWebAuthnChallengeStore.h>
#include <fulla/drogon/adapters/RedisWebAuthnChallengeStore.h>
#endif  // WITH_WEBAUTHN

#include <curl/curl.h>
#include <trantor/utils/ConcurrentTaskQueue.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#endif

namespace bootstrap
{

namespace webhook
{

bool parseTargetUrl(const std::string &url, Target &target)
{
    target = {};
    std::string detail;
    if (!fulla::identity::WebhookDeliveryService::validateEndpointUrl(url, detail, true))
    {
        return false;
    }
    if (!fulla::identity::WebhookDeliveryService::extractHostFromHttpsUrl(url, target.host))
    {
        return false;
    }
    const auto authorityStart = url.find("://") + 3;
    const auto authorityEnd = url.find_first_of("/?#", authorityStart);
    const auto authority = url.substr(
      authorityStart, authorityEnd == std::string::npos ? std::string::npos
                                                        : authorityEnd - authorityStart);
    target.port = "443";
    if (!authority.empty() && authority.front() == '[')
    {
        const auto close = authority.find(']');
        if (close != std::string::npos && close + 1 < authority.size() &&
            authority[close + 1] == ':')
        {
            target.port = authority.substr(close + 2);
        }
    }
    else
    {
        const auto colon = authority.find(':');
        if (colon != std::string::npos)
        {
            target.port = authority.substr(colon + 1);
        }
    }
    if (target.port.empty() || target.port.size() > 5 ||
        !std::all_of(target.port.begin(), target.port.end(), [](unsigned char c) {
            return std::isdigit(c) != 0;
        }))
    {
        return false;
    }
    const auto port = std::stoul(target.port);
    if (port == 0 || port > 65535)
    {
        return false;
    }
    target.port = std::to_string(port);
    // A hostname becomes part of CURLOPT_RESOLVE's comma/colon-delimited grammar.
    std::array<uint8_t, 16> ipv6{};
    const bool ipv6Literal =
      ::inet_pton(AF_INET6, target.host.c_str(), ipv6.data()) == 1;
    if (target.host.empty() || target.host.size() > 253 ||
        (!ipv6Literal &&
         (target.host.find(':') != std::string::npos ||
          !std::all_of(target.host.begin(), target.host.end(), [](unsigned char c) {
              return std::isalnum(c) != 0 || c == '-' || c == '.' || c == '_';
          }))))
    {
        return false;
    }
    return true;
}

bool isPublicAddress(std::string_view address)
{
    if (address.size() >= 2 && address.front() == '[' && address.back() == ']')
    {
        address.remove_prefix(1);
        address.remove_suffix(1);
    }
    if (address.empty() || address.find('%') != std::string_view::npos ||
        address.find('\0') != std::string_view::npos)
    {
        return false;
    }

    std::array<uint8_t, 4> v4{};
    if (::inet_pton(AF_INET, std::string(address).c_str(), v4.data()) == 1)
    {
        if (fulla::identity::WebhookDeliveryService::isPrivateOrReservedIp(address))
        {
            return false;
        }
        // Documentation and deprecated relay ranges not covered by the domain helper.
        if ((v4[0] == 192 && v4[1] == 0 && v4[2] == 2) ||
            (v4[0] == 192 && v4[1] == 88 && v4[2] == 99) ||
            (v4[0] == 198 && v4[1] == 51 && v4[2] == 100) ||
            (v4[0] == 203 && v4[1] == 0 && v4[2] == 113))
        {
            return false;
        }
        return true;
    }

    std::array<uint8_t, 16> v6{};
    if (::inet_pton(AF_INET6, std::string(address).c_str(), v6.data()) != 1)
    {
        return false;
    }
    if (fulla::identity::WebhookDeliveryService::isPrivateOrReservedIp(address))
    {
        return false;
    }
    const auto word = [&v6](size_t index) {
        return static_cast<uint16_t>((v6[index * 2] << 8) | v6[index * 2 + 1]);
    };
    const uint16_t first = word(0);
    // Conservatively reject special-purpose 2001::/23, documentation,
    // deprecated 6to4, discard-only, site-local, and segment-routing prefixes.
    if ((first == 0x2001 && (word(1) < 0x0200 || word(1) == 0x0db8)) ||
        first == 0x0100 || first == 0x2002 || first == 0x3fff ||
        (first & 0xffc0) == 0xfec0 || (first & 0xff00) == 0x5f00)
    {
        return false;
    }
    // IPv4-compatible and mapped addresses are not global IPv6 destinations.
    if (word(0) == 0 && word(1) == 0 && word(2) == 0 && word(3) == 0 && word(4) == 0)
    {
        return false;
    }
    // IPv4-embedded NAT64 can reach a private v4 target through a translator.
    if (word(0) == 0x0064 && word(1) == 0xff9b && word(2) == 0 && word(3) == 0)
    {
        const std::array<uint8_t, 4> embedded = {v6[12], v6[13], v6[14], v6[15]};
        const std::string text = std::to_string(embedded[0]) + "." +
                                 std::to_string(embedded[1]) + "." +
                                 std::to_string(embedded[2]) + "." +
                                 std::to_string(embedded[3]);
        return isPublicAddress(text);
    }
    if (word(0) == 0x0064 && word(1) == 0xff9b && word(2) == 0x0001)
    {
        return false;  // Local-use NAT64 prefix 64:ff9b:1::/48.
    }
    return true;
}

bool buildResolveEntries(const Target &target, const std::vector<std::string> &addresses,
                         std::string &entries)
{
    entries.clear();
    if (target.host.empty() || target.host.size() > 253 ||
        target.host.find_first_of(",:[]") != std::string::npos ||
        !std::all_of(target.host.begin(), target.host.end(), [](unsigned char c) {
            return std::isalnum(c) != 0 || c == '-' || c == '.' || c == '_';
        }) ||
        target.port.empty() || target.port.size() > 5 ||
        !std::all_of(target.port.begin(), target.port.end(), [](unsigned char c) {
            return std::isdigit(c) != 0;
        }) || addresses.empty())
    {
        return false;
    }
    const auto port = std::stoul(target.port);
    if (port == 0 || port > 65535)
    {
        return false;
    }
    entries = target.host + ":" + target.port + ":";
    for (size_t i = 0; i < addresses.size(); ++i)
    {
        if (!isPublicAddress(addresses[i]))
        {
            entries.clear();
            return false;
        }
        if (i != 0)
        {
            entries.push_back(',');
        }
        if (addresses[i].find(':') != std::string::npos)
        {
            entries.push_back('[');
            entries += addresses[i];
            entries.push_back(']');
        }
        else
        {
            entries += addresses[i];
        }
    }
    return true;
}

}  // namespace webhook

namespace
{

bool resolveHostIps(const std::string &host, std::vector<std::string> &ips)
{
    ips.clear();
    if (host.empty())
    {
        return false;
    }
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
    {
        return false;
    }
    for (struct addrinfo *p = res; p != nullptr; p = p->ai_next)
    {
        char buf[INET6_ADDRSTRLEN]{};
        const char *converted = nullptr;
        if (p->ai_family == AF_INET)
        {
            const auto *sa = reinterpret_cast<const struct sockaddr_in *>(p->ai_addr);
            converted = ::inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf));
        }
        else if (p->ai_family == AF_INET6)
        {
            const auto *sa6 = reinterpret_cast<const struct sockaddr_in6 *>(p->ai_addr);
            converted = ::inet_ntop(AF_INET6, &sa6->sin6_addr, buf, sizeof(buf));
        }
        if (converted)
        {
            ips.emplace_back(converted);
        }
    }
    ::freeaddrinfo(res);
    return !ips.empty();
}

std::shared_ptr<trantor::ConcurrentTaskQueue> webhookWorkerQueue()
{
    static std::once_flag initFlag;
    static std::shared_ptr<trantor::ConcurrentTaskQueue> queue;
    static bool initialized = false;
    std::call_once(initFlag, []() {
        // Global initialization stays on the caller/event-loop thread and
        // completes before any easy handle is used by a worker.
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        {
            return;
        }
        initialized = true;
        queue = std::make_shared<trantor::ConcurrentTaskQueue>(4, "webhook-http");
    });
    return initialized ? queue : nullptr;
}

bool appendCurlHeader(curl_slist **headers, const std::string &name,
                      const std::string &value)
{
    if (name.empty() ||
        !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return std::isalnum(c) != 0 ||
                   std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) !=
                     std::string_view::npos;
        }) ||
        value.find_first_of("\r\n") != std::string::npos || value.find('\0') != std::string::npos)
    {
        return false;
    }
    auto *next = curl_slist_append(*headers, (name + ": " + value).c_str());
    if (!next)
    {
        return false;
    }
    *headers = next;
    return true;
}

using CurlSlist = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;

bool buildWebhookCurlHeaders(
  const std::vector<std::pair<std::string, std::string>> &headers,
  CurlSlist &out)
{
    // N1 (P0) fix: accumulate into a raw curl_slist* and transfer ownership to
    // unique_ptr ONCE at the end. curl_slist_append returns the same head
    // pointer on non-empty lists, so calling unique_ptr::reset(head) per
    // iteration freed the list on every step and caused UAF/double-free.
    curl_slist *headerList = nullptr;
    auto freeAndFail = [&headerList]() {
        if (headerList)
        {
            curl_slist_free_all(headerList);
            headerList = nullptr;
        }
        return false;
    };
    if (!appendCurlHeader(&headerList, "Content-Type", "application/json"))
    {
        return freeAndFail();
    }
    for (const auto &[name, value] : headers)
    {
        if (!appendCurlHeader(&headerList, name, value))
        {
            return freeAndFail();
        }
    }
    out.reset(headerList);
    return true;
}

}  // namespace

namespace webhook
{

bool buildAndVerifyHeaderLines(
  const std::vector<std::pair<std::string, std::string>> &headers,
  std::vector<std::string> &outLines)
{
    outLines.clear();
    CurlSlist list(nullptr, &curl_slist_free_all);
    if (!buildWebhookCurlHeaders(headers, list))
    {
        return false;
    }
    for (const curl_slist *node = list.get(); node != nullptr; node = node->next)
    {
        outLines.emplace_back(node->data ? node->data : "");
    }
    return true;
}

}  // namespace webhook

namespace
{

size_t discardCurlResponse(char *, size_t size, size_t count, void *)
{
    return size * count;
}

struct WebhookHttpResult
{
    bool success = false;
    int status = 0;
    std::string error;
};

WebhookHttpResult postWebhookJsonBlocking(
  const std::string &url, const webhook::Target &target, const std::string &body,
  const std::vector<std::pair<std::string, std::string>> &headers, bool allowPrivateTargets)
{
    WebhookHttpResult result;
    std::string resolveEntries;
    if (!allowPrivateTargets)
    {
        std::array<uint8_t, 4> ipv4{};
        std::array<uint8_t, 16> ipv6{};
        const bool literal = ::inet_pton(AF_INET, target.host.c_str(), ipv4.data()) == 1 ||
                             ::inet_pton(AF_INET6, target.host.c_str(), ipv6.data()) == 1;
        if (literal)
        {
            if (!webhook::isPublicAddress(target.host))
            {
                result.error = "blocked target URL: private or reserved target address";
                return result;
            }
        }
        else
        {
            std::vector<std::string> addresses;
            if (!resolveHostIps(target.host, addresses))
            {
                result.error = "blocked target URL: DNS resolution failed";
                return result;
            }
            // Resolve exactly once, validate every answer, then bind the
            // original hostname and effective port to those exact addresses.
            if (!webhook::buildResolveEntries(target, addresses, resolveEntries))
            {
                result.error = "blocked target URL: private or reserved target address";
                return result;
            }
        }
    }

    using CurlHandle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    CurlHandle curl(curl_easy_init(), &curl_easy_cleanup);
    CurlSlist curlHeaders(nullptr, &curl_slist_free_all);
    CurlSlist curlResolve(nullptr, &curl_slist_free_all);
    if (!curl)
    {
        result.error = "webhook transport initialization failed";
        return result;
    }
    if (!resolveEntries.empty())
    {
        curl_slist *resolveList = curl_slist_append(nullptr, resolveEntries.c_str());
        if (!resolveList)
        {
            result.error = "webhook resolve configuration failed";
            return result;
        }
        curlResolve.reset(resolveList);
    }
    if (!buildWebhookCurlHeaders(headers, curlHeaders))
    {
        result.error = "webhook header configuration failed";
        return result;
    }

    const auto setOption = [&curl](auto option, auto value) {
        return curl_easy_setopt(curl.get(), option, value) == CURLE_OK;
    };
    // Keep the original URL: libcurl derives Host, TLS SNI, and certificate
    // hostname verification from it. CURLOPT_RESOLVE changes only the peer IP.
    bool protocolConfigured = false;
#if defined(LIBCURL_VERSION_NUM) && LIBCURL_VERSION_NUM >= 0x075500
    protocolConfigured =
      setOption(CURLOPT_PROTOCOLS_STR, allowPrivateTargets ? "http,https" : "https");
#else
    protocolConfigured = setOption(
      CURLOPT_PROTOCOLS,
      static_cast<long>(allowPrivateTargets ? (CURLPROTO_HTTP | CURLPROTO_HTTPS) : CURLPROTO_HTTPS)
    );
#endif
    if (!setOption(CURLOPT_URL, url.c_str()) ||
        (curlResolve && !setOption(CURLOPT_RESOLVE, curlResolve.get())) ||
        !protocolConfigured ||
        !setOption(CURLOPT_PROXY, "") ||
        !setOption(CURLOPT_FOLLOWLOCATION, 0L) ||
        !setOption(CURLOPT_SSL_VERIFYPEER, 1L) ||
        !setOption(CURLOPT_SSL_VERIFYHOST, 2L) ||
        !setOption(CURLOPT_TIMEOUT, 10L) ||
        !setOption(CURLOPT_CONNECTTIMEOUT, 10L) ||
        !setOption(CURLOPT_NOSIGNAL, 1L) ||
        !setOption(CURLOPT_POST, 1L) ||
        !setOption(CURLOPT_POSTFIELDS, body.c_str()) ||
        !setOption(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size())) ||
        !setOption(CURLOPT_HTTPHEADER, curlHeaders.get()) ||
        !setOption(CURLOPT_WRITEFUNCTION, discardCurlResponse))
    {
        result.error = "webhook transport configuration failed";
        return result;
    }

    const CURLcode code = curl_easy_perform(curl.get());
    if (code != CURLE_OK)
    {
        // curl_easy_strerror contains no URL, headers, or payload data.
        result.error = std::string("webhook transport error: ") + curl_easy_strerror(code);
        return result;
    }
    long status = 0;
    if (curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||
        status < 0 || status > INT_MAX)
    {
        result.error = "webhook response status unavailable";
        return result;
    }
    result.success = true;
    result.status = static_cast<int>(status);
    return result;
}

#ifdef WITH_SOCIAL
struct UpstreamBoundedBuffer
{
    std::string body;
    size_t maxBytes = 2 * 1024 * 1024;
    bool overflow = false;
};

size_t writeBoundedCurlResponse(char *ptr, size_t size, size_t count, void *userdata)
{
    auto *buf = static_cast<UpstreamBoundedBuffer *>(userdata);
    if (!buf || count == 0 || size == 0)
        return 0;
    if (size > (std::numeric_limits<size_t>::max)() / count)
    {
        buf->overflow = true;
        return 0;
    }
    const size_t total = size * count;
    if (buf->body.size() + total > buf->maxBytes)
    {
        buf->overflow = true;
        return 0;
    }
    buf->body.append(ptr, total);
    return total;
}

struct UpstreamOidcHttpResult
{
    bool ok = false;
    int status = 0;
    std::string body;
};

UpstreamOidcHttpResult fetchUpstreamOidcBlocking(
  const std::string &url,
  const webhook::Target &target,
  bool isPost,
  const std::string &bearer,
  const std::string &formBody,
  bool allowPrivateTargets)
{
    UpstreamOidcHttpResult result;
    std::string resolveEntries;
    if (!allowPrivateTargets)
    {
        std::array<uint8_t, 4> ipv4{};
        std::array<uint8_t, 16> ipv6{};
        const bool literal = ::inet_pton(AF_INET, target.host.c_str(), ipv4.data()) == 1 ||
                             ::inet_pton(AF_INET6, target.host.c_str(), ipv6.data()) == 1;
        if (literal)
        {
            if (!webhook::isPublicAddress(target.host))
            {
                LOG_WARN << "Upstream OIDC blocked private/reserved literal address";
                return result;
            }
        }
        else
        {
            std::vector<std::string> addresses;
            if (!resolveHostIps(target.host, addresses) ||
                !webhook::buildResolveEntries(target, addresses, resolveEntries))
            {
                LOG_WARN << "Upstream OIDC blocked private/unresolvable target host";
                return result;
            }
        }
    }

    using CurlHandle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    CurlHandle curl(curl_easy_init(), &curl_easy_cleanup);
    CurlSlist curlHeaders(nullptr, &curl_slist_free_all);
    CurlSlist curlResolve(nullptr, &curl_slist_free_all);
    if (!curl)
        return result;

    if (!resolveEntries.empty())
    {
        curl_slist *resolveList = curl_slist_append(nullptr, resolveEntries.c_str());
        if (!resolveList)
            return result;
        curlResolve.reset(resolveList);
    }

    curl_slist *hdrList = nullptr;
    if (!bearer.empty())
    {
        if (!appendCurlHeader(&hdrList, "Authorization", "Bearer " + bearer))
        {
            curl_slist_free_all(hdrList);
            return result;
        }
    }
    if (isPost)
    {
        if (!appendCurlHeader(&hdrList, "Content-Type", "application/x-www-form-urlencoded"))
        {
            curl_slist_free_all(hdrList);
            return result;
        }
    }
    if (hdrList)
        curlHeaders.reset(hdrList);

    const auto setOption = [&curl](auto option, auto value) {
        return curl_easy_setopt(curl.get(), option, value) == CURLE_OK;
    };
    bool protocolConfigured = false;
#if defined(LIBCURL_VERSION_NUM) && LIBCURL_VERSION_NUM >= 0x075500
    protocolConfigured =
      setOption(CURLOPT_PROTOCOLS_STR, allowPrivateTargets ? "http,https" : "https");
#else
    protocolConfigured = setOption(
      CURLOPT_PROTOCOLS,
      static_cast<long>(allowPrivateTargets ? (CURLPROTO_HTTP | CURLPROTO_HTTPS) : CURLPROTO_HTTPS)
    );
#endif

    UpstreamBoundedBuffer buf;
    bool okCfg = setOption(CURLOPT_URL, url.c_str()) &&
                 (!curlResolve || setOption(CURLOPT_RESOLVE, curlResolve.get())) &&
                 protocolConfigured &&
                 setOption(CURLOPT_PROXY, "") &&
                 setOption(CURLOPT_FOLLOWLOCATION, 0L) &&
                 setOption(CURLOPT_SSL_VERIFYPEER, 1L) &&
                 setOption(CURLOPT_SSL_VERIFYHOST, 2L) &&
                 setOption(CURLOPT_TIMEOUT, 10L) &&
                 setOption(CURLOPT_CONNECTTIMEOUT, 10L) &&
                 setOption(CURLOPT_NOSIGNAL, 1L) &&
                 setOption(CURLOPT_WRITEFUNCTION, writeBoundedCurlResponse) &&
                 setOption(CURLOPT_WRITEDATA, &buf);
    if (okCfg && curlHeaders)
        okCfg = setOption(CURLOPT_HTTPHEADER, curlHeaders.get());
    if (okCfg && isPost)
    {
        okCfg = setOption(CURLOPT_POST, 1L) &&
                setOption(CURLOPT_POSTFIELDS, formBody.c_str()) &&
                setOption(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(formBody.size()));
    }
    if (!okCfg)
        return result;

    const CURLcode code = curl_easy_perform(curl.get());
    if (code != CURLE_OK || buf.overflow)
    {
        LOG_WARN << "Upstream OIDC transport failed: "
                 << (buf.overflow ? "response exceeded 2 MiB limit" : curl_easy_strerror(code));
        return result;
    }
    long status = 0;
    if (curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||
        status < 0 || status > INT_MAX)
    {
        return result;
    }
    result.ok = true;
    result.status = static_cast<int>(status);
    result.body = std::move(buf.body);
    return result;
}
#endif  // WITH_SOCIAL

struct IdentityState
{
    std::shared_ptr<fulla::identity::AuthService> authService;
    std::shared_ptr<fulla::drogon::adapters::DrogonOAuthHttpClient> oauthHttpClient;
    std::shared_ptr<fulla::drogon::adapters::BackchannelLogoutNotifier> notifier;
    std::shared_ptr<fulla::identity::SessionManager> sessionManager;
    std::shared_ptr<fulla::identity::ISessionStore> sessionStore;
    std::shared_ptr<fulla::identity::MfaService> mfaService;
    std::shared_ptr<fulla::identity::WebhookDeliveryService> webhookService;
    std::shared_ptr<fulla::identity::ScimService> scimService;
    trantor::TimerId webhookRefreshTimerId = 0;
    trantor::TimerId webhookRetryTimerId = 0;
    trantor::TimerId webhookRetentionTimerId = 0;
#ifdef WITH_WEBAUTHN
    std::shared_ptr<fulla::identity::WebAuthnService> webAuthnService;
#endif  // WITH_WEBAUTHN
#ifdef WITH_SOCIAL
    std::shared_ptr<fulla::identity::GoogleAuthService> googleAuthService;
    std::shared_ptr<fulla::identity::WeChatAuthService> weChatAuthService;
    std::shared_ptr<fulla::identity::GitHubAuthService> gitHubAuthService;
    std::shared_ptr<fulla::identity::SocialLinkService> socialLinkService;
    std::shared_ptr<fulla::identity::OidcUpstreamAuthService> oidcUpstreamService;
    std::shared_ptr<fulla::drogon::services::UpstreamProviderRuntime> upstreamRuntime;
    trantor::TimerId upstreamRefreshTimerId = 0;
#endif  // WITH_SOCIAL
    std::shared_ptr<fulla::common::ports::IFailureRateLimiter> failureRateLimiter;
    std::shared_ptr<fulla::common::ports::IConsentChallengeStore> consentChallengeStore;
    std::shared_ptr<fulla::drogon::adapters::RedisSessionStateBridge> sessionStateBridge;
#ifdef WITH_WEBAUTHN
    std::shared_ptr<fulla::identity::IWebAuthnChallengeStore> webAuthnChallengeStore;
#endif  // WITH_WEBAUTHN
};

IdentityState &identityState()
{
    static IdentityState state;
    return state;
}

std::string resolveSharedStateBackend(
  const Json::Value &customConfig,
  const char *key,
  const char *envVar
)
{
    if (const char *specificEnv = fulla::common::config::ConfigManager::getEnv(envVar))
    {
        if (*specificEnv != '\0')
            return specificEnv;
    }
    if (customConfig.isMember("shared_state") && customConfig["shared_state"].isObject())
    {
        const auto &ss = customConfig["shared_state"];
        if (ss.isMember(key) && ss[key].isString() && !ss[key].asString().empty())
            return ss[key].asString();
    }
    if (const char *globalEnv =
          fulla::common::config::ConfigManager::getEnv("FULLA_SHARED_STATE_BACKEND"))
    {
        if (*globalEnv != '\0')
            return globalEnv;
    }
    if (customConfig.isMember("shared_state") && customConfig["shared_state"].isObject())
    {
        const auto &ss = customConfig["shared_state"];
        if (ss.isMember("backend") && ss["backend"].isString() && !ss["backend"].asString().empty())
            return ss["backend"].asString();
    }
    return "memory";
}

::drogon::nosql::RedisClientPtr getDefaultRedisClientOrNull(const Json::Value &runtimeConfig)
{
    if (!runtimeConfig.isMember("redis_clients") || !runtimeConfig["redis_clients"].isArray())
        return nullptr;
    for (const auto &client : runtimeConfig["redis_clients"])
    {
        if (client.get("name", "default").asString() == "default")
            return ::drogon::app().getRedisClient("default");
    }
    return nullptr;
}

void wireSharedStateStores(
  const Json::Value &runtimeConfig,
  const Json::Value &customConfig,
  IdentityState &state
)
{
    const std::string rlBackend =
      resolveSharedStateBackend(customConfig, "rate_limit", "FULLA_RATE_LIMIT_BACKEND");
    const std::string consentBackend =
      resolveSharedStateBackend(customConfig, "consent", "FULLA_CONSENT_CHALLENGE_BACKEND");
    const std::string sessionBackend =
      resolveSharedStateBackend(customConfig, "session", "FULLA_SESSION_STATE_BACKEND");
#ifdef WITH_WEBAUTHN
    const std::string webauthnBackend =
      resolveSharedStateBackend(customConfig, "webauthn", "FULLA_WEBAUTHN_CHALLENGE_BACKEND");
    const bool needRedis =
      (rlBackend == "redis" || consentBackend == "redis" || sessionBackend == "redis" ||
       webauthnBackend == "redis");
#else
    const bool needRedis =
      (rlBackend == "redis" || consentBackend == "redis" || sessionBackend == "redis");
#endif  // WITH_WEBAUTHN

    ::drogon::nosql::RedisClientPtr sharedRedis;
    if (needRedis)
    {
        sharedRedis = getDefaultRedisClientOrNull(runtimeConfig);
        if (!sharedRedis)
        {
            LOG_WARN << "wireSharedStateStores: redis backend requested but no 'default' Redis "
                        "client is configured; staying on legacy in-memory paths";
        }
    }

    auto clock = std::make_shared<fulla::drogon::adapters::SystemClock>();

    if (rlBackend == "redis" && sharedRedis)
    {
        fulla::common::utils::RateLimiterConfig rlCfg =
          fulla::common::utils::RateLimiterConfig::defaults();
        if (customConfig.isMember("auth") && customConfig["auth"].isMember("rate_limit") &&
            customConfig["auth"]["rate_limit"].isObject())
        {
            const auto &rl = customConfig["auth"]["rate_limit"];
            if (rl.isMember("max_failures") && rl["max_failures"].isUInt())
                rlCfg.maxFailures = static_cast<std::size_t>(rl["max_failures"].asUInt());
            if (rl.isMember("window_seconds") && rl["window_seconds"].isUInt())
                rlCfg.windowSeconds = std::chrono::seconds(rl["window_seconds"].asUInt());
        }
        state.failureRateLimiter =
          std::make_shared<fulla::drogon::adapters::RedisFailureRateLimiter>(
            sharedRedis, rlCfg, clock
          );
        LOG_INFO << "Shared state: failure rate limiter backend = redis";
    }
    else
    {
        state.failureRateLimiter.reset();
    }

    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::TokenEndpointController>())
    {
        ctrl->setFailureRateLimiter(state.failureRateLimiter);
    }
    fulla::drogon::services::EmailVerificationService::setFailureRateLimiter(
      state.failureRateLimiter
    );
    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::MfaController>())
    {
        ctrl->setFailureRateLimiter(state.failureRateLimiter);
    }
    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::AuthorizationEndpointController>())
    {
        ctrl->setFailureRateLimiter(state.failureRateLimiter);
    }

    if (consentBackend == "redis" && sharedRedis)
    {
        state.consentChallengeStore =
          std::make_shared<fulla::drogon::adapters::RedisConsentChallengeStore>(
            sharedRedis, clock
          );
        LOG_INFO << "Shared state: consent challenge store backend = redis";
    }
    else
    {
        state.consentChallengeStore.reset();
    }

    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::AuthorizationEndpointController>())
    {
        ctrl->setConsentChallengeStore(state.consentChallengeStore);
    }
    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::ConsentContextController>())
    {
        ctrl->setConsentChallengeStore(state.consentChallengeStore);
    }
    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::SessionController>())
    {
        ctrl->setConsentChallengeStore(state.consentChallengeStore);
    }

#ifdef WITH_WEBAUTHN
    if (webauthnBackend == "redis" && sharedRedis)
    {
        state.webAuthnChallengeStore =
          std::make_shared<fulla::drogon::adapters::RedisWebAuthnChallengeStore>(sharedRedis);
        LOG_INFO << "Shared state: WebAuthn challenge store backend = redis";
    }
    else
    {
        state.webAuthnChallengeStore.reset();
    }

    if (auto ctrl = ::drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::WebAuthnController>())
    {
        ctrl->setChallengeStore(state.webAuthnChallengeStore);
    }
#endif  // WITH_WEBAUTHN

    if (sessionBackend == "redis" && sharedRedis)
    {
        int64_t sessionTtl = 3600;
        std::string cookieKey = "JSESSIONID";
        if (runtimeConfig.isMember("app") && runtimeConfig["app"].isObject())
        {
            const auto &appCfg = runtimeConfig["app"];
            if (appCfg.isMember("session_timeout") && appCfg["session_timeout"].isIntegral())
            {
                const int64_t configured = appCfg["session_timeout"].asInt64();
                if (configured > 0)
                    sessionTtl = configured;
            }
            if (appCfg.isMember("session_cookie_key") &&
                appCfg["session_cookie_key"].isString() &&
                !appCfg["session_cookie_key"].asString().empty())
            {
                cookieKey = appCfg["session_cookie_key"].asString();
            }
        }
        state.sessionStateBridge =
          std::make_shared<fulla::drogon::adapters::RedisSessionStateBridge>(
            sharedRedis, sessionTtl, cookieKey
          );

        static bool sessionBridgeAdvicesRegistered = false;
        if (!sessionBridgeAdvicesRegistered)
        {
            sessionBridgeAdvicesRegistered = true;
            ::drogon::app().registerPreHandlingAdvice(
              [](const ::drogon::HttpRequestPtr &req,
                 ::drogon::AdviceCallback &&acb,
                 ::drogon::AdviceChainCallback &&accb) {
                  auto bridge = identityState().sessionStateBridge;
                  if (bridge)
                  {
                      bridge->hydrateRequest(req, std::move(acb), std::move(accb));
                  }
                  else
                  {
                      accb();
                  }
              }
            );
            ::drogon::app().registerPreSendingAdvice(
              [](const ::drogon::HttpRequestPtr &req, const ::drogon::HttpResponsePtr &resp) {
                  auto bridge = identityState().sessionStateBridge;
                  if (bridge)
                  {
                      bridge->persistResponse(req, resp);
                  }
              }
            );
        }
        LOG_INFO << "Shared state: session state bridge backend = redis (ttl=" << sessionTtl
                 << "s)";
    }
    else
    {
        state.sessionStateBridge.reset();
    }
}

}  // namespace

void wireIdentityServices([[maybe_unused]] const Json::Value &runtimeConfig)
{
    auto &state = identityState();

    wireSharedStateStores(runtimeConfig, ::drogon::app().getCustomConfig(), state);

    // P2-3a: wire ISessionStore BEFORE the memory-storage early return so
    // session governance (/api/me/sessions*) and external Redis session
    // storage work in both memory and postgres modes.
    {
        auto sessionClock = std::make_shared<fulla::drogon::adapters::SystemClock>();
        int64_t sessionTtl = 3600;
        if (runtimeConfig.isMember("app") && runtimeConfig["app"].isObject() &&
            runtimeConfig["app"].isMember("session_timeout"))
        {
            const int64_t configured = runtimeConfig["app"]["session_timeout"].asInt64();
            if (configured > 0)
            {
                sessionTtl = configured;
            }
        }
        const auto &cfg = ::drogon::app().getCustomConfig();
        std::string storeBackend = "memory";
        if (cfg.isMember("session") && cfg["session"].isObject() && cfg["session"].isMember("store"))
        {
            storeBackend = cfg["session"]["store"].asString();
        }
        if (const char *envBackend =
              fulla::common::config::ConfigManager::getEnv("FULLA_SESSION_STORE");
            envBackend && *envBackend != '\0')
        {
            storeBackend = envBackend;
        }
        if (storeBackend == "redis")
        {
            ::drogon::nosql::RedisClientPtr sessionRedis;
            if (runtimeConfig.isMember("redis_clients") && runtimeConfig["redis_clients"].isArray())
            {
                for (const auto &client : runtimeConfig["redis_clients"])
                {
                    if (client.get("name", "default").asString() == "default")
                    {
                        sessionRedis = ::drogon::app().getRedisClient("default");
                        break;
                    }
                }
            }
            if (sessionRedis)
            {
                state.sessionStore =
                  std::make_shared<fulla::drogon::adapters::RedisSessionStore>(
                    sessionRedis, sessionClock);
                LOG_INFO << "IdentityAssembly: ISessionStore wired with Redis backend (ttl="
                         << sessionTtl << "s)";
            }
            else
            {
                LOG_WARN << "IdentityAssembly: session.store=redis requested but no Redis client "
                            "configured; falling back to MemorySessionStore";
                state.sessionStore =
                  std::make_shared<fulla::identity::MemorySessionStore>(sessionClock);
            }
        }
        else
        {
            state.sessionStore =
              std::make_shared<fulla::identity::MemorySessionStore>(sessionClock);
            LOG_INFO << "IdentityAssembly: ISessionStore wired with Memory backend (ttl="
                     << sessionTtl << "s)";
        }

        if (state.sessionStateBridge &&
            std::dynamic_pointer_cast<fulla::identity::MemorySessionStore>(state.sessionStore))
        {
            LOG_WARN << "IdentityAssembly: session state bridge is Redis-backed but ISessionStore "
                        "is in-memory -- tracked sessions will be rejected on other replicas. "
                        "Set session.store=redis (or FULLA_SESSION_STORE=redis) for "
                        "multi-replica deployments.";
        }

        if (auto ctrl =
              drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::SessionController>())
        {
            ctrl->setSessionStore(state.sessionStore, sessionTtl);
        }
        if (auto ctrl =
              drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::MfaController>())
        {
            ctrl->setSessionStore(state.sessionStore, sessionTtl);
        }
#ifdef WITH_WEBAUTHN
        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::WebAuthnController>())
        {
            ctrl->setSessionStore(state.sessionStore, sessionTtl);
        }
#endif  // WITH_WEBAUTHN
        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::AuthorizationEndpointController>())
        {
            ctrl->setSessionStore(state.sessionStore);
        }
        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::ConsentContextController>())
        {
            ctrl->setSessionStore(state.sessionStore);
        }
        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::UserSelfServiceController>())
        {
            ctrl->setSessionStore(state.sessionStore);
        }
        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::PasswordResetController>())
        {
            ctrl->setSessionStore(state.sessionStore);
        }
    }

    // Memory-only config (e.g. config.ci.json: "storage_type":"memory",
    // "db_clients":[]) has NO default DbClient. Drogon's
    // DbClientManager::getDbClient() hits a hard `assert(dbClientsMap_.find(
    // name) != dbClientsMap_.end())` -- a process-terminating assert, NOT a
    // catchable throw -- so the `if (!dbClient)` check below would never be
    // reached. Guard with the storage-type check BEFORE the getDbClient()
    // call (same pattern as ContractFixtures.h::getPostgresClientOrNull()).
    // SessionController/Mfa/WebAuthn/Social then stay on their legacy
    // (non-injected) fallback paths, as already documented for the no-DB
    // case. This also fixes a real memory-storage server startup crash, not
    // just the test leg.
    auto plugin = drogon::app().getPlugin<::OAuth2Plugin>();
    if (plugin && plugin->getStorageType() == "memory")
    {
        LOG_WARN << "wireIdentityServices: memory storage (no DB client) -- "
                    "SessionController/Mfa/WebAuthn/Social stay on legacy paths";
        return;
    }

    auto dbClient = drogon::app().getDbClient();
    if (!dbClient)
    {
        LOG_WARN << "wireIdentityServices: no default DB client configured; "
                    "SessionController falls back to the legacy "
                    "fulla::drogon::services::AuthService path";
        return;
    }

    auto userRepo =
      std::make_shared<fulla::storage::postgres::PostgresIdentityRepository>(dbClient);
    auto crypto = std::make_shared<fulla::drogon::adapters::OpenSslCryptoProvider>();
    auto clock = std::make_shared<fulla::drogon::adapters::SystemClock>();

    // Task 24 slice 5: MfaService, sharing the same IUserRepository/
    // ICryptoProvider/IClock instances constructed above (MfaService only
    // needs its own IMfaRepository -- a distinct interface/table-column
    // scope, see IMfaRepository.h's header comment -- not a new crypto/
    // clock).
    auto mfaRepo = std::make_shared<fulla::storage::postgres::PostgresMfaRepository>(dbClient);

    // P3-8 C2: optional field-level AEAD key ring (FULLA_DATA_ENCRYPTION_KEYS="k1:<hex64>,k2:<hex64>")
    // and email blind index key (FULLA_EMAIL_BLIND_INDEX_KEY="<hex64>").
    if (const char *rawKeys =
          fulla::common::config::ConfigManager::getProcessEnv("FULLA_DATA_ENCRYPTION_KEYS");
        rawKeys && *rawKeys != '\0')
    {
        std::map<std::string, std::string> hexKeys;
        std::string firstKid;
        std::string s(rawKeys);
        size_t pos = 0;
        while (pos < s.size())
        {
            size_t comma = s.find(',', pos);
            std::string item =
              (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
            size_t colon = item.find(':');
            if (colon != std::string::npos && colon > 0 && colon + 1 < item.size())
            {
                std::string kid = item.substr(0, colon);
                std::string hex = item.substr(colon + 1);
                if (firstKid.empty())
                    firstKid = kid;
                hexKeys[kid] = hex;
            }
            if (comma == std::string::npos)
                break;
            pos = comma + 1;
        }
        std::string activeKid = firstKid;
        if (const char *envActive = fulla::common::config::ConfigManager::getProcessEnv(
              "FULLA_DATA_ENCRYPTION_ACTIVE_KID"
            );
            envActive && *envActive != '\0')
        {
            activeKid = envActive;
        }
        auto enc = fulla::common::crypto::AesGcmDataEncryptor::fromHexKeys(activeKid, hexKeys);
        if (enc)
        {
            mfaRepo->setDataEncryptor(enc);
            LOG_INFO << "IdentityAssembly: C2 field encryption enabled for users.mfa_secret (active_kid="
                     << activeKid << ", ring_size=" << hexKeys.size() << ")";
        }
        else
        {
            LOG_FATAL << "IdentityAssembly: invalid FULLA_DATA_ENCRYPTION_KEYS / "
                         "FULLA_DATA_ENCRYPTION_ACTIVE_KID; refusing to start with MFA encryption disabled";
            std::exit(1);
        }
    }
    if (const char *rawBlindKey =
          fulla::common::config::ConfigManager::getProcessEnv("FULLA_EMAIL_BLIND_INDEX_KEY");
        rawBlindKey && *rawBlindKey != '\0')
    {
        auto decoded = fulla::common::crypto::decodeHexKey32(rawBlindKey);
        if (decoded.has_value())
        {
            userRepo->setEmailBlindIndexKey(decoded);
            LOG_INFO << "IdentityAssembly: C2 email blind index enabled for users.email_blind_index";
        }
        else
        {
            LOG_FATAL << "IdentityAssembly: invalid FULLA_EMAIL_BLIND_INDEX_KEY (expected 64 hex chars); "
                         "refusing to start with blind index disabled";
            std::exit(1);
        }
    }

    // custom_config is read by both WebAuthn (rp_id/rp_name) and Social
    // (external_auth.*) config below; read it once here (only the
    // feature-specific sub-blocks are guarded).
    const auto &customConfig = ::drogon::app().getCustomConfig();

    // Task 24 slice 5: WebAuthnService. rp_id/rp_name mirror
    // WebAuthnController.cc's own getRpId()/getRpName() config reads
    // (custom_config "webauthn" block, defaulting to "localhost"/"Fulla")
    // -- read once here at startup instead of per-request, same
    // pattern as OAuth2Plugin.cc's own issuer/TTL config reads.
#ifdef WITH_WEBAUTHN
    auto webAuthnRepo =
      std::make_shared<fulla::storage::postgres::PostgresWebAuthnRepository>(dbClient);
    std::string rpId = "localhost";
    std::string rpName = "Fulla";
    std::vector<std::string> rpOrigins;  // #142: strict origin allowlist
    if (customConfig.isMember("webauthn"))
    {
        rpId = customConfig["webauthn"].get("rp_id", rpId).asString();
        rpName = customConfig["webauthn"].get("rp_name", rpName).asString();
        if (customConfig["webauthn"].isMember("rp_origins") &&
            customConfig["webauthn"]["rp_origins"].isArray())
        {
            for (const auto &o : customConfig["webauthn"]["rp_origins"])
                if (o.isString() && !o.asString().empty())
                    rpOrigins.push_back(o.asString());
        }
    }
#endif  // WITH_WEBAUTHN

    // Owned via IdentityState for explicit teardown in shutdownIdentityServices()
    // -- controllers hold non-owning raw pointers to these services during
    // server execution, and wireIdentityServices() runs once at startup.
    state.authService =
      std::make_shared<fulla::identity::AuthService>(userRepo, crypto, clock);
    // #103: auth.allow_legacy_hash — legacy unsalted-SHA256 verification
    // window, CLOSED by default: a missing key explicitly disables the
    // gate here (AuthService.h's field initializer stays true only for
    // the api-diff SDK baseline; assembly semantics are authoritative).
    // Operators reopen the window explicitly to let legacy users log in
    // and be transparently rehashed to PBKDF2 (docs/operate/
    // configuration-guide.md, "legacy hash migration window").
    {
        const auto &custom = ::drogon::app().getCustomConfig();
        bool allowLegacy = false;
        if (custom.isMember("auth") && custom["auth"].isMember("allow_legacy_hash"))
            allowLegacy = custom["auth"]["allow_legacy_hash"].asBool();
        state.authService->setAllowLegacyHash(allowLegacy);
        // Observability (#103): surface legacy-format rejections to the
        // server log (the domain layer stays logging-free). Response body
        // stays the generic AUTH_INVALID_CREDENTIALS — no oracle.
        state.authService->setLegacyHashRejectionNotifier([](int32_t internalUserId) {
            LOG_WARN << "AUTH_LEGACY_HASH_REJECTED: login denied for user "
                     << internalUserId
                     << " (stored hash is legacy-format and auth.allow_legacy_hash is "
                        "false; migrate via password reset or reopen the window — see "
                        "docs/operate/configuration-guide.md)";
        });
    }
    // B1: shared outbound-HTTP client (Drogon-backed) used by both the
    // backchannel-logout notifier and, when built, the social auth services.
    state.oauthHttpClient =
      std::make_shared<fulla::drogon::adapters::DrogonOAuthHttpClient>();
    // B1 (OIDC Back-Channel Logout 1.0): real notifier -- finds each relying
    // party with an active session + a registered backchannel_logout_uri and
    // POSTs a signed logout_token, fire-and-forget. If the plugin's signing
    // key / audit sink is unavailable, notify() degrades to a no-op fan-out
    // (the logout flow is never blocked). plugin is initialized by the time
    // this runs (getStorageType() above already relied on initAndStart()).
    state.notifier =
      std::make_shared<fulla::drogon::adapters::BackchannelLogoutNotifier>(
        dbClient,
        plugin ? plugin->getJwkManager() : nullptr,
        plugin ? plugin->getIssuer() : std::string{},
        state.oauthHttpClient,
        plugin ? plugin->getAuditSink() : nullptr);
    state.sessionManager = std::make_shared<fulla::identity::SessionManager>(state.notifier);
    // TOTP issuer shown by authenticator apps (custom_config.mfa.totp_issuer,
    // env override FULLA_MFA_TOTP_ISSUER); "Fulla" instead of the historical
    // "OAuth2Server" default, which is what users saw in their authenticator.
    std::string totpIssuer = "Fulla";
    if (customConfig.isMember("mfa") && customConfig["mfa"].isMember("totp_issuer"))
    {
        const std::string configured = customConfig["mfa"]["totp_issuer"].asString();
        if (!configured.empty())
            totpIssuer = configured;
    }
    state.mfaService =
      std::make_shared<fulla::identity::MfaService>(mfaRepo, crypto, clock, totpIssuer);
    // #561: HA multi-replica TOTP replay protection (RFC 6238 §5.2).
    // When Redis is configured, atomically claim (userId, timeStep) via SET NX EX 120
    // so a code consumed on Replica A cannot be replayed on Replica B.
    ::drogon::nosql::RedisClientPtr totpRedis;
    try
    {
        totpRedis = ::drogon::app().getRedisClient("default");
    }
    catch (...)
    {
        totpRedis.reset();
    }
    if (totpRedis)
    {
        state.mfaService->setSharedReplayClaimForSecret(
          [totpRedis](
            int32_t userId,
            const std::string &secretFingerprint,
            uint64_t step,
            std::function<void(bool)> &&cb) {
              auto done = std::make_shared<std::atomic<bool>>(false);
              auto sharedCb = std::make_shared<std::function<void(bool)>>(std::move(cb));
              auto finish = [done, sharedCb](bool claimed) {
                  if (!done->exchange(true) && *sharedCb)
                  {
                      auto fn = std::move(*sharedCb);
                      fn(claimed);
                  }
              };
              if (auto *loop = ::drogon::app().getLoop())
              {
                  loop->runAfter(2.0, [finish]() {
                      LOG_WARN << "HA TOTP replay Redis claim timed out (falling back to local)";
                      finish(true);
                  });
              }
              const std::string key =
                "fulla:mfa:totp_step:" + std::to_string(userId) + ":" + secretFingerprint + ":" +
                std::to_string(step);
              try
              {
                  totpRedis->execCommandAsync(
                    [finish](const ::drogon::nosql::RedisResult &res) {
                        // SET ... NX returns "OK" (kString) when newly claimed, kNil on replay.
                        finish(res.type() != ::drogon::nosql::RedisResultType::kNil);
                    },
                    [finish](const ::drogon::nosql::RedisException &e) {
                        LOG_WARN << "HA TOTP replay Redis claim failed (falling back to local): "
                                 << e.what();
                        finish(true);
                    },
                    "SET %s 1 EX 120 NX",
                    key.c_str()
                  );
              }
              catch (...)
              {
                  finish(true);
              }
          }
        );
    }
#ifdef WITH_WEBAUTHN
    state.webAuthnService =
      std::make_shared<fulla::identity::WebAuthnService>(webAuthnRepo, crypto, rpId, rpName);
    // #142: strict origin allowlist — verification fails closed while
    // empty (an unconfigured deployment must not accept assertions from
    // ANY origin). Clone detection surfaces as an audit action (the
    // domain service stays logging-free).
    state.webAuthnService->setRpOrigins(rpOrigins);
    state.webAuthnService->setCloneDetectorNotifier([](int32_t userId, const std::string &credentialId) {
        LOG_WARN << "WEBAUTHN_CLONE_DETECTED: user " << userId << " credential "
                 << credentialId
                 << " presented a non-increasing signCount — assertion rejected "
                    "(possible cloned authenticator)";
        fulla::common::observability::AuditEvent event;
        event.action = ::fulla::common::observability::audit_events::kWebauthnCloneDetected;
        event.outcome = "failure";
        event.actorType = "user";
        event.actorId = std::to_string(userId);
        event.targetType = "credential";
        event.targetId = credentialId;
        ::fulla::drogon::observability::AuditLogger::log(event);
    });
    if (rpOrigins.empty())
        LOG_WARN << "IdentityAssembly: webauthn.rp_origins is empty — WebAuthn "
                    "registration/authentication finish will fail closed until it "
                    "is configured (see docs/operate/configuration-guide.md)";
#endif  // WITH_WEBAUTHN

#ifdef WITH_SOCIAL
    // Task 24 slice 5: Social auth services (Google/WeChat/GitHub). Config
    // keys mirror each pre-Task-24 controller's own getXxxConfig() reads
    // (custom_config "external_auth.{google,wechat,github}" blocks) --
    // read once here at startup instead of per-request.
    // #111: a provider whose required credentials are absent or still carry
    // the legacy YOUR_* template placeholders is DISABLED at startup (its
    // service is not injected): misconfigured providers fail at request time
    // with a clear NotConfigured error instead of phoning an upstream that
    // can never accept them.
    const auto credentialConfigured = [](const std::string &value) {
        return fulla::common::utils::socialCredentialConfigured(value);
    };
    std::string googleClientId, googleClientSecret, googleRedirectUri;
    std::string wechatAppId, wechatSecret;
    std::string githubClientId, githubClientSecret;
    // v1.4.0 provider tiers (external_auth.tiers.*): domestic gates WeChat,
    // international gates GitHub/Google. Defaults true so a config without
    // the block (or without external_auth at all) keeps every configured
    // provider enabled — upgrade compatibility; only an explicit false
    // turns a tier off.
    bool domesticTier = true;
    bool internationalTier = true;
    if (customConfig.isMember("external_auth"))
    {
        const auto &externalAuth = customConfig["external_auth"];
        if (externalAuth.isMember("google"))
        {
            googleClientId = externalAuth["google"].get("client_id", "").asString();
            googleClientSecret = externalAuth["google"].get("client_secret", "").asString();
            googleRedirectUri = externalAuth["google"].get("redirect_uri", "").asString();
        }
        if (externalAuth.isMember("wechat"))
        {
            wechatAppId = externalAuth["wechat"].get("appid", "").asString();
            wechatSecret = externalAuth["wechat"].get("secret", "").asString();
        }
        if (externalAuth.isMember("github"))
        {
            githubClientId = externalAuth["github"].get("client_id", "").asString();
            githubClientSecret = externalAuth["github"].get("client_secret", "").asString();
        }
        if (externalAuth.isMember("tiers"))
        {
            const auto &tiers = externalAuth["tiers"];
            domesticTier = tiers.get("domestic", true).asBool();
            internationalTier = tiers.get("international", true).asBool();
        }
    }
    const bool googleConfigured =
      credentialConfigured(googleClientId) && credentialConfigured(googleClientSecret);
    const bool wechatConfigured =
      credentialConfigured(wechatAppId) && credentialConfigured(wechatSecret);
    const bool githubConfigured =
      credentialConfigured(githubClientId) && credentialConfigured(githubClientSecret);
    // Effective enablement = tier on AND credentials set (#111): a tier
    // switch composes with the credential gate instead of replacing it, and
    // login/link endpoints inherit tier behavior through the same
    // nullptr-injection surface — no new error paths.
    const bool googleEnabled = googleConfigured && internationalTier;
    const bool wechatEnabled = wechatConfigured && domesticTier;
    const bool githubEnabled = githubConfigured && internationalTier;
    // Resolve once with the same policy used by authorization URLs and state.
    googleRedirectUri = fulla::common::utils::socialRedirectUri(customConfig, "google");
    if (!googleEnabled)
        LOG_INFO << "IdentityAssembly: social provider 'google' disabled ("
                 << (internationalTier ? "external_auth.google credentials not configured"
                                       : "external_auth.tiers.international=false")
                 << ")";
    if (!wechatEnabled)
        LOG_INFO << "IdentityAssembly: social provider 'wechat' disabled ("
                 << (domesticTier ? "external_auth.wechat credentials not configured"
                                  : "external_auth.tiers.domestic=false")
                 << ")";
    if (!githubEnabled)
        LOG_INFO << "IdentityAssembly: social provider 'github' disabled ("
                 << (internationalTier ? "external_auth.github credentials not configured"
                                       : "external_auth.tiers.international=false")
                 << ")";
    auto socialAccountRepo =
      std::make_shared<fulla::storage::postgres::PostgresSocialAccountRepository>(dbClient);

    state.googleAuthService = std::make_shared<fulla::identity::GoogleAuthService>(
      state.oauthHttpClient, googleClientId, googleClientSecret, googleRedirectUri
    );
    state.weChatAuthService = std::make_shared<fulla::identity::WeChatAuthService>(
      state.oauthHttpClient, wechatAppId, wechatSecret
    );
    state.gitHubAuthService = std::make_shared<fulla::identity::GitHubAuthService>(
      state.oauthHttpClient, socialAccountRepo, githubClientId, githubClientSecret
    );
    // #70: Google/WeChat get the same account-linking repository GitHub was
    // constructed with (additive setter seam — their constructors and the
    // SocialLinkService wiring below stay untouched), plus the global
    // first-login auto-create gate. One switch for all three providers: a
    // social policy, not a per-provider toggle.
    {
        bool autoCreate = true;  // default keeps GitHub's historical behavior
        if (customConfig.isMember("external_auth") &&
            customConfig["external_auth"].isMember("auto_create_on_first_login"))
        {
            autoCreate =
              customConfig["external_auth"]["auto_create_on_first_login"].asBool();
        }
        state.googleAuthService->setAccountRepository(socialAccountRepo);
        state.googleAuthService->setAutoCreate(autoCreate);
        state.weChatAuthService->setAccountRepository(socialAccountRepo);
        state.weChatAuthService->setAutoCreate(autoCreate);
        state.gitHubAuthService->setAutoCreate(autoCreate);
        if (!autoCreate)
            LOG_INFO << "IdentityAssembly: social first-login auto-create disabled "
                        "(external_auth.auto_create_on_first_login=false; unlinked "
                        "provider logins will answer AUTH_SOCIAL_ACCOUNT_NOT_LINKED)";
    }
    // B2 social link/unlink: the same provider services + mapping repository
    // back the self-service /api/me/social/links* routes. Owned via
    // IdentityState and cleared by shutdownIdentityServices().
    // #73b: the last-credential guard also counts WebAuthn credentials when
    // built with WebAuthn support (passkey-only users may unlink their last
    // social link). cryptoProvider is wired for the server-side link-state
    // flow (#71).
#if defined(WITH_WEBAUTHN)
    std::shared_ptr<fulla::identity::IWebAuthnRepository> linkGuardWebAuthnRepo = webAuthnRepo;
#else
    std::shared_ptr<fulla::identity::IWebAuthnRepository> linkGuardWebAuthnRepo = nullptr;
#endif
    // #71: Redis-backed one-time link state (fail-closed when Redis is not
    // configured -- linking then answers NotConfigured rather than running
    // stateless, which is the exact surface this flow closes).
    // Drogon asserts when getRedisClient names an unconfigured client;
    // inspect the loaded top-level configuration before accessing it.
    ::drogon::nosql::RedisClientPtr socialRedis;
    for (const auto &client : runtimeConfig["redis_clients"])
    {
        if (client.get("name", "default").asString() == "default")
        {
            socialRedis = ::drogon::app().getRedisClient("default");
            break;
        }
    }
    std::shared_ptr<fulla::identity::ISocialLinkStateStore> linkStateStore;
    if (socialRedis)
        linkStateStore = std::make_shared<fulla::drogon::adapters::RedisSocialLinkStateStore>(socialRedis, crypto);
    else
        LOG_WARN << "Social state storage unconfigured; login and linking fail closed";
    state.socialLinkService = std::make_shared<fulla::identity::SocialLinkService>(
      // #111: disabled providers enter as nullptr -> NotConfigured at the
      // link endpoints (same error surface as the login controllers). The
      // tier flags fold into the same effective-enablement booleans.
      githubEnabled ? state.gitHubAuthService : nullptr,
      googleEnabled ? state.googleAuthService : nullptr,
      wechatEnabled ? state.weChatAuthService : nullptr,
      socialAccountRepo,
      linkGuardWebAuthnRepo,
      crypto,
      linkStateStore
    );
#endif  // WITH_SOCIAL

    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::SessionController>()
      ->setIdentityAuthService(state.authService.get());
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::SessionController>()
      ->setSessionManager(state.sessionManager.get());
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::MfaController>()
      ->setMfaService(state.mfaService.get());
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::MfaController>()
      ->setUserRepository(userRepo.get());
#ifdef WITH_WEBAUTHN
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WebAuthnController>()
      ->setWebAuthnService(state.webAuthnService.get());
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WebAuthnController>()
      ->setUserRepository(userRepo.get());
#endif  // WITH_WEBAUTHN
#ifdef WITH_SOCIAL
    // #111: inject nullptr for disabled providers (envelope NotConfigured at
    // request time instead of a doomed upstream call). Effective enablement
    // includes the v1.4.0 tier flags.
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GoogleController>()
      ->setGoogleAuthService(googleEnabled ? state.googleAuthService.get() : nullptr);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WeChatController>()
      ->setWeChatAuthService(wechatEnabled ? state.weChatAuthService.get() : nullptr);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GitHubController>()
      ->setGitHubAuthService(githubEnabled ? state.gitHubAuthService.get() : nullptr);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::UserSelfServiceController>()
      ->setSocialLinkService(state.socialLinkService.get());
#endif  // WITH_SOCIAL

    // v1.4.0 provider discovery: the login SPA renders its external-login
    // buttons from GET /api/auth/providers instead of build-time VITE_* env
    // vars. Only the ENABLED provider names are pushed here — computed from
    // the SAME effective-enablement gate as the service injections above —
    // and the transaction issuer uses the shared redirect resolution, so
    // the buttons and the server-side enforcement
    // can never disagree (single source of truth). Wired unconditionally
    // (outside WITH_SOCIAL): without social support the list is simply
    // empty. Memory-storage deployments returned early at the top of this
    // function, so they also serve an empty list — social login needs the
    // account repository anyway.
#ifdef WITH_SOCIAL
    std::vector<std::string> enabledProviderNames;
    if (githubEnabled)
        enabledProviderNames.push_back("github");
    if (googleEnabled)
        enabledProviderNames.push_back("google");
    if (wechatEnabled)
        enabledProviderNames.push_back("wechat");
    std::shared_ptr<fulla::identity::ISocialLoginStateStore> loginStateStore;
    if (socialRedis)
        loginStateStore = std::make_shared<fulla::drogon::adapters::RedisSocialLoginStateStore>(socialRedis);
    auto loginStates = std::make_shared<fulla::identity::SocialLoginStateService>(loginStateStore, crypto);
    const char *loginEnvironment = fulla::common::config::ConfigManager::getEnv("FULLA_ENV");
    const bool allowInsecureLoopback = !loginEnvironment || std::string(loginEnvironment) != "production";
    auto loginGuard = std::make_shared<fulla::drogon::services::SocialLoginGuard>(
      loginStates, customConfig, enabledProviderNames, allowInsecureLoopback);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::AuthProvidersController>()
      ->setSocialLoginGuard(loginGuard);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GoogleController>()
      ->setSocialLoginGuard(loginGuard);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WeChatController>()
      ->setSocialLoginGuard(loginGuard);
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GitHubController>()
      ->setSocialLoginGuard(loginGuard);

    // ------------------------------------------------------------------
    // P2-1: OIDC-in upstream registry (upstream_providers). The runtime
    // snapshots enabled rows, pre-resolves endpoints and pushes them into
    // the guard as DynamicProviders -- registry keys then ride the exact
    // same state/cookie/origin machinery as the three social providers.
    // Memory deployments returned at the top of wireIdentityServices, so
    // this block only runs with a real dbClient.
    // ------------------------------------------------------------------
    {
        auto upstreamRepo =
          std::make_shared<fulla::storage::postgres::PostgresUpstreamProviderRepository>(dbClient);
        bool upstreamAutoCreate = true;
        if (customConfig.isMember("external_auth") &&
            customConfig["external_auth"].isMember("auto_create_on_first_login"))
        {
            upstreamAutoCreate =
              customConfig["external_auth"]["auto_create_on_first_login"].asBool();
        }
        // Hardened libcurl transport for upstream OIDC (F-07 / N7): enforces
        // URL validation, 10s timeout, no-redirect, 2 MiB response cap, and in
        // production strict HTTPS + public IP pinning (CURLOPT_RESOLVE) against
        // SSRF / DNS rebinding. Non-production permits loopback for local IdP E2E.
        const char *fullaEnvRaw = fulla::common::config::ConfigManager::getEnv("FULLA_ENV");
        const bool allowPrivateUpstream =
          !(fullaEnvRaw && std::string_view(fullaEnvRaw) == "production");

        auto dispatchUpstream = [allowPrivateUpstream](
          const std::string &url,
          bool isPost,
          const std::string &bearer,
          std::string formBody,
          fulla::identity::OidcUpstreamAuthService::FetchCallback &&cb) {
            auto sharedCb =
              std::make_shared<fulla::identity::OidcUpstreamAuthService::FetchCallback>(
                std::move(cb));
            auto *loop = ::drogon::app().getLoop();
            const auto complete = [loop, sharedCb](bool ok, int status, std::string respBody) {
                auto finish = [sharedCb, ok, status, body = std::move(respBody)]() mutable {
                    if (*sharedCb)
                        (*sharedCb)(ok, status, body);
                };
                if (loop)
                    loop->queueInLoop(std::move(finish));
                else
                    finish();
            };
            try
            {
                webhook::Target target;
                bool targetOk = false;
                if (!allowPrivateUpstream)
                {
                    targetOk = webhook::parseTargetUrl(url, target);
                }
                else
                {
                    const auto schemeEnd = url.find("://");
                    if (schemeEnd != std::string::npos)
                    {
                        std::string scheme = url.substr(0, schemeEnd);
                        std::transform(
                          scheme.begin(), scheme.end(), scheme.begin(),
                          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (scheme == "http" || scheme == "https")
                        {
                            const auto authorityStart = schemeEnd + 3;
                            const auto authorityEnd = url.find_first_of("/?#", authorityStart);
                            const auto authority = url.substr(
                              authorityStart, authorityEnd == std::string::npos
                                                ? std::string::npos
                                                : authorityEnd - authorityStart);
                            target.port = (scheme == "http") ? "80" : "443";
                            if (!authority.empty() && authority.front() == '[')
                            {
                                const auto close = authority.find(']');
                                if (close != std::string::npos)
                                {
                                    target.host = authority.substr(1, close - 1);
                                    if (close + 1 < authority.size() && authority[close + 1] == ':')
                                        target.port = authority.substr(close + 2);
                                }
                            }
                            else
                            {
                                const auto colon = authority.find(':');
                                if (colon != std::string::npos)
                                {
                                    target.host = authority.substr(0, colon);
                                    target.port = authority.substr(colon + 1);
                                }
                                else
                                {
                                    target.host = authority;
                                }
                            }
                            targetOk = !target.host.empty();
                        }
                    }
                }
                if (!targetOk)
                {
                    complete(false, 0, "");
                    return;
                }
                auto workers = webhookWorkerQueue();
                if (!workers)
                {
                    complete(false, 0, "");
                    return;
                }
                workers->runTaskInQueue(
                  [url, target, isPost, bearer, body = std::move(formBody),
                   allowPrivateUpstream, complete]() {
                      UpstreamOidcHttpResult res;
                      try
                      {
                          res = fetchUpstreamOidcBlocking(
                            url, target, isPost, bearer, body, allowPrivateUpstream);
                      }
                      catch (...)
                      {
                          res.ok = false;
                      }
                      complete(res.ok, res.status, std::move(res.body));
                  });
            }
            catch (...)
            {
                complete(false, 0, "");
            }
        };

        auto httpGet = [dispatchUpstream](const std::string &url, const std::string &bearer,
                                          fulla::identity::OidcUpstreamAuthService::FetchCallback &&cb) {
            dispatchUpstream(url, false, bearer, "", std::move(cb));
        };
        auto httpPostForm = [dispatchUpstream](
                              const std::string &url,
                              const std::vector<std::pair<std::string, std::string>> &form,
                              fulla::identity::OidcUpstreamAuthService::FetchCallback &&cb) {
            std::string body;
            for (const auto &[key, value] : form)
            {
                if (!body.empty())
                    body += '&';
                body += ::drogon::utils::urlEncodeComponent(key) + "=" +
                        ::drogon::utils::urlEncodeComponent(value);
            }
            dispatchUpstream(url, true, "", std::move(body), std::move(cb));
        };
        state.oidcUpstreamService = std::make_shared<fulla::identity::OidcUpstreamAuthService>(
          socialAccountRepo, upstreamAutoCreate, httpGet, httpPostForm);
        state.upstreamRuntime =
          std::make_shared<fulla::drogon::services::UpstreamProviderRuntime>(
            upstreamRepo,
            state.oidcUpstreamService,
            loginGuard,
            [customConfig](const std::string &key) {
                // Same per-key override convention as the social providers
                // (external_auth.{key}.redirect_uri, else frontend/callback).
                return fulla::common::utils::socialRedirectUri(customConfig, key);
            });

        // --------------------------------------------------------------
        // P2-1c: the three legacy social providers migrate ONTO the
        // registry. Config stays the FIRST-BOOT seed (INSERT-only: admin
        // edits to the row win and survive restarts); after that the row
        // is the runtime source of truth -- admin credential rotation or
        // an enabled toggle takes effect on the next refresh (60s loop or
        // any registry mutation) WITHOUT a restart:
        //   * service credentials (token/userinfo exchanges)
        //   * the guard's static entry (authorize URL + state binding + 404
        //     on disabled)
        //   * the login-page listing (no advertising a 404ing provider)
        // Rows are only seeded while config credentials are configured; a
        // deployment that never configured google/wechat/github keeps the
        // exact pre-P2-1c behavior (nothing seeded, everything disabled).
        // --------------------------------------------------------------
        struct LegacySeed
        {
            const char *key;
            const char *displayName;
            const char *issuer;
            const char *authorizeEndpoint;
            const char *scopes;
        };
        const std::vector<LegacySeed> legacySeeds = {
            {"google", "Google", "https://accounts.google.com",
             "https://accounts.google.com/o/oauth2/v2/auth", "openid email profile"},
            {"wechat", "WeChat", "https://open.weixin.qq.com",
             "https://open.weixin.qq.com/connect/qrconnect", "snsapi_login"},
            {"github", "GitHub", "https://github.com",
             "https://github.com/login/oauth/authorize", "user:email"},
        };
        const bool legacyEnabled[3] = {googleEnabled, wechatEnabled, githubEnabled};
        const std::string legacyCreds[3][2] = {
            {googleClientId, googleClientSecret},
            {wechatAppId, wechatSecret},
            {githubClientId, githubClientSecret}};
        for (size_t i = 0; i < legacySeeds.size(); ++i)
        {
            const auto &seed = legacySeeds[i];
            // Reuses the enclosing credentialConfigured lambda (line ~223);
            // MSVC C4456 shadows it if redeclared here.
            if (!credentialConfigured(legacyCreds[i][0]) ||
                !credentialConfigured(legacyCreds[i][1]))
            {
                continue;  // never configured: no row, legacy behavior
            }
            fulla::identity::UpstreamProviderRecord record;
            record.providerKey = seed.key;
            record.displayName = seed.displayName;
            record.issuer = seed.issuer;
            record.clientId = legacyCreds[i][0];
            record.clientSecret = legacyCreds[i][1];
            record.scopes = seed.scopes;
            // The legacy authorize shapes are pinned verbatim; the row
            // carries the endpoint for documentation/audit only (the
            // static guard surface builds URLs from its own table).
            record.endpointOverrides =
              std::string("{\"authorize\":\"") + seed.authorizeEndpoint + "\"}";
            record.enabled = legacyEnabled[i];
            upstreamRepo->insertRecord(
              record,
              [key = std::string(seed.key)](bool ok, const std::string &error, auto) {
                  // duplicate_key = the admin already owns this row: the
                  // seed must NOT override admin decisions.
                  if (!ok && error != "duplicate_key")
                  {
                      LOG_WARN << "IdentityAssembly: legacy seed for '" << key
                               << "' failed (" << error << "); config-derived "
                                            "behavior stays in effect";
                  }
              });
        }
        // The applier routes guard updates through the RUNTIME's current
        // guard (the social mock fixture swaps guards mid-test-process) and
        // holds only a weak runtime reference (the runtime owns the applier
        // -- a strong capture would be a self-cycle). The three services
        // live in IdentityState and are cleared by shutdownIdentityServices().
        std::weak_ptr<fulla::drogon::services::UpstreamProviderRuntime> weakRuntime =
          state.upstreamRuntime;
        state.upstreamRuntime->setLegacyApplier(
          [weakRuntime](
            const std::string &key, const std::string &clientId,
            const std::string &clientSecret, bool enabled) {
              if (auto runtime = weakRuntime.lock())
              {
                  runtime->updateLegacyGuardEntry(key, clientId, clientSecret, enabled);
              }
              auto &s = identityState();
              if (key == "google" && s.googleAuthService)
                  s.googleAuthService->setCredentials(clientId, clientSecret);
              else if (key == "wechat" && s.weChatAuthService)
                  s.weChatAuthService->setCredentials(clientId, clientSecret);
              else if (key == "github" && s.gitHubAuthService)
                  s.gitHubAuthService->setCredentials(clientId, clientSecret);
              ::drogon::DrClassMap::getSingleInstance<
                fulla::drogon::controllers::AuthProvidersController>()
                ->setStaticProviderEnabled(key, enabled);
          });

        state.upstreamRuntime->refresh();
        if (auto *loop = ::drogon::app().getLoop())
        {
            state.upstreamRefreshTimerId = loop->runEvery(
              60.0, [weakRuntime]() {
                  if (auto runtime = weakRuntime.lock())
                      runtime->refresh();
              });
        }
        drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::UpstreamLoginController>()
          ->setRuntime(state.upstreamRuntime);
        drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::UpstreamLoginController>()
          ->setSocialLoginGuard(loginGuard);
        drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::UpstreamProviderAdminController>()
          ->setRuntime(state.upstreamRuntime);
        drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::AuthProvidersController>()
          ->setUpstreamRuntime(state.upstreamRuntime);
    }
#else
    // No social support compiled in: no provider is ever offered.
    std::vector<std::string> enabledProviderNames;
#endif
    drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::AuthProvidersController>()
      ->setProviders(std::move(enabledProviderNames));

    // P2-2b: Webhook subscription management and asynchronous audit-event delivery.
    {
        bool allowPrivateWebhookTargets = false;
        int32_t deliveryRetentionDays = 30;
        if (customConfig.isMember("webhooks") && customConfig["webhooks"].isObject())
        {
            const auto &whCfg = customConfig["webhooks"];
            if (whCfg.isMember("allow_private_targets") &&
                whCfg["allow_private_targets"].isBool())
            {
                allowPrivateWebhookTargets = whCfg["allow_private_targets"].asBool();
            }
            if (whCfg.isMember("delivery_retention_days") &&
                whCfg["delivery_retention_days"].isInt())
            {
                deliveryRetentionDays = whCfg["delivery_retention_days"].asInt();
                if (deliveryRetentionDays < 0)
                {
                    deliveryRetentionDays = 0;
                }
            }
        }

        auto webhookRepo =
          std::make_shared<fulla::storage::postgres::PostgresWebhookRepository>(dbClient);
        auto uuidGen = std::make_shared<fulla::drogon::adapters::OpenSslUuidGenerator>();
        auto webhookPostJson = [allowPrivateWebhookTargets](
          const std::string &url,
          const std::string &body,
          const std::vector<std::pair<std::string, std::string>> &headers,
          fulla::identity::WebhookDeliveryService::PostCallback &&cb) {
            auto sharedCb =
              std::make_shared<fulla::identity::WebhookDeliveryService::PostCallback>(
                std::move(cb));
            auto *loop = ::drogon::app().getLoop();
            const auto complete = [loop, sharedCb](bool success, int status,
                                                   const std::string &error) {
                const auto finish = [sharedCb, success, status, error]() {
                    if (*sharedCb)
                    {
                        (*sharedCb)(success, status, error);
                    }
                };
                if (loop)
                {
                    loop->queueInLoop(finish);
                }
                else
                {
                    finish();
                }
            };
            try
            {
                webhook::Target target;
                if (!webhook::parseTargetUrl(url, target))
                {
                    complete(false, 0, "blocked target URL: invalid endpoint");
                    return;
                }
                auto workers = webhookWorkerQueue();
                if (!workers)
                {
                    complete(false, 0, "webhook transport initialization failed");
                    return;
                }
                const auto requestBody = body;
                const auto requestHeaders = headers;
                workers->runTaskInQueue(
                  [url, target, requestBody, requestHeaders, allowPrivateWebhookTargets,
                   complete]() {
                      WebhookHttpResult result;
                      try
                      {
                          result = postWebhookJsonBlocking(
                            url, target, requestBody, requestHeaders, allowPrivateWebhookTargets);
                      }
                      catch (...)
                      {
                          result.error = "webhook transport error";
                      }
                      complete(result.success, result.status, result.error);
                  });
            }
            catch (...)
            {
                // Never expose exception text: it may contain request secrets.
                complete(false, 0, "webhook transport error");
            }
        };

        state.webhookService = std::make_shared<fulla::identity::WebhookDeliveryService>(
          webhookRepo,
          crypto,
          clock,
          std::move(webhookPostJson),
          [uuidGen]() { return uuidGen->generate(); },
          [](const std::string &msg) { LOG_WARN << msg; },
          allowPrivateWebhookTargets,
          [](const std::string &host, std::vector<std::string> &ips) {
              return resolveHostIps(host, ips);
          });

        drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WebhookAdminController>()
          ->setService(state.webhookService);
        state.webhookService->refreshSubscriptions();

        std::weak_ptr<fulla::identity::WebhookDeliveryService> weakWebhook =
          state.webhookService;
        ::fulla::drogon::observability::AuditLogger::setRecordedListener(
          [weakWebhook](const fulla::common::observability::AuditEvent &event) {
              if (auto svc = weakWebhook.lock())
              {
                  svc->dispatchEvent(event);
              }
          });

        if (auto *loop = ::drogon::app().getLoop())
        {
            state.webhookRefreshTimerId = loop->runEvery(60.0, [weakWebhook]() {
                if (auto svc = weakWebhook.lock())
                    svc->refreshSubscriptions();
            });
            state.webhookRetryTimerId = loop->runEvery(30.0, [weakWebhook]() {
                if (auto svc = weakWebhook.lock())
                    svc->processDueRetries();
            });
            if (deliveryRetentionDays > 0)
            {
                state.webhookRetentionTimerId =
                  loop->runEvery(3600.0, [weakWebhook, deliveryRetentionDays]() {
                      if (auto svc = weakWebhook.lock())
                          svc->purgeExpiredDeliveries(deliveryRetentionDays);
                  });
            }
        }
    }

    // P2-6: SCIM 2.0 provisioning service (/scim/v2/Users & /scim/v2/Groups).
    {
        auto scimRepo =
          std::make_shared<fulla::storage::postgres::PostgresScimRepository>(dbClient);
        auto sessionStoreWeak = std::weak_ptr<fulla::identity::ISessionStore>(state.sessionStore);
        auto scimRepoWeak =
          std::weak_ptr<fulla::storage::postgres::PostgresScimRepository>(scimRepo);
        auto onDeprovision =
          [scimRepoWeak, sessionStoreWeak](int32_t internalUserId, const std::string &publicSub) {
              fulla::drogon::controllers::ScimController::invalidateUserCache(
                internalUserId, publicSub);
              if (auto ss = sessionStoreWeak.lock())
              {
                  ss->revokeAllForUser(
                    publicSub, "", [](fulla::identity::SessionStoreStatus, size_t) {});
              }
              if (auto repo = scimRepoWeak.lock())
              {
                  repo->revokeTokensForUser(publicSub);
              }
          };

        auto onAudit = [](const fulla::common::observability::AuditEvent &ev) {
            ::fulla::drogon::observability::AuditLogger::log(ev);
        };

        auto scimUuidGen = std::make_shared<fulla::drogon::adapters::OpenSslUuidGenerator>();
        state.scimService = std::make_shared<fulla::identity::ScimService>(
          scimRepo, crypto, scimUuidGen, std::move(onDeprovision), std::move(onAudit));

        if (auto ctrl = drogon::DrClassMap::getSingleInstance<
              fulla::drogon::controllers::ScimController>())
        {
            ctrl->setService(state.scimService);
        }
    }

    LOG_INFO << "Identity services wired into SessionController/MfaController/"
                "WebAuthnController/Google|WeChat|GitHubController "
                "(fulla::identity::AuthService + SessionManager + MfaService + "
                "WebAuthnService + Social auth services)";
}

void shutdownIdentityServices()
{
    auto &state = identityState();

    ::fulla::drogon::observability::AuditLogger::setRecordedListener(nullptr);
    if (state.webhookRefreshTimerId != 0)
    {
        if (auto *loop = ::drogon::app().getLoop(); loop && loop->isRunning())
        {
            loop->invalidateTimer(state.webhookRefreshTimerId);
        }
        state.webhookRefreshTimerId = 0;
    }
    if (state.webhookRetryTimerId != 0)
    {
        if (auto *loop = ::drogon::app().getLoop(); loop && loop->isRunning())
        {
            loop->invalidateTimer(state.webhookRetryTimerId);
        }
        state.webhookRetryTimerId = 0;
    }
    if (state.webhookRetentionTimerId != 0)
    {
        if (auto *loop = ::drogon::app().getLoop(); loop && loop->isRunning())
        {
            loop->invalidateTimer(state.webhookRetentionTimerId);
        }
        state.webhookRetentionTimerId = 0;
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::WebhookAdminController>())
    {
        ctrl->setService(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::ScimController>())
    {
        ctrl->setService(nullptr);
    }

#ifdef WITH_SOCIAL
    if (state.upstreamRefreshTimerId != 0)
    {
        if (auto *loop = ::drogon::app().getLoop(); loop && loop->isRunning())
        {
            loop->invalidateTimer(state.upstreamRefreshTimerId);
        }
        state.upstreamRefreshTimerId = 0;
    }
#endif  // WITH_SOCIAL

    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::SessionController>())
    {
        ctrl->setIdentityAuthService(nullptr);
        ctrl->setSessionManager(nullptr);
        ctrl->setSessionStore(nullptr);
        ctrl->setConsentChallengeStore(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::AuthorizationEndpointController>())
    {
        ctrl->setConsentChallengeStore(nullptr);
        ctrl->setFailureRateLimiter(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::ConsentContextController>())
    {
        ctrl->setConsentChallengeStore(nullptr);
        ctrl->setSessionStore(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::TokenEndpointController>())
    {
        ctrl->setFailureRateLimiter(nullptr);
    }
    fulla::drogon::services::EmailVerificationService::setFailureRateLimiter(nullptr);
    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::MfaController>())
    {
        ctrl->setMfaService(nullptr);
        ctrl->setUserRepository(nullptr);
        ctrl->setSessionStore(nullptr);
        ctrl->setFailureRateLimiter(nullptr);
    }
#ifdef WITH_WEBAUTHN
    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WebAuthnController>())
    {
        ctrl->setWebAuthnService(nullptr);
        ctrl->setUserRepository(nullptr);
        ctrl->setSessionStore(nullptr);
        ctrl->setChallengeStore(nullptr);
    }
#endif  // WITH_WEBAUTHN
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::AuthorizationEndpointController>())
    {
        ctrl->setSessionStore(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::UserSelfServiceController>())
    {
        ctrl->setSessionStore(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::PasswordResetController>())
    {
        ctrl->setSessionStore(nullptr);
    }
#ifdef WITH_SOCIAL
    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GoogleController>())
    {
        ctrl->setGoogleAuthService(nullptr);
        ctrl->setSocialLoginGuard(nullptr);
    }
    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::WeChatController>())
    {
        ctrl->setWeChatAuthService(nullptr);
        ctrl->setSocialLoginGuard(nullptr);
    }
    if (auto ctrl =
          drogon::DrClassMap::getSingleInstance<fulla::drogon::controllers::GitHubController>())
    {
        ctrl->setGitHubAuthService(nullptr);
        ctrl->setSocialLoginGuard(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::UserSelfServiceController>())
    {
        ctrl->setSocialLinkService(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::UpstreamLoginController>())
    {
        ctrl->setRuntime(nullptr);
        ctrl->setSocialLoginGuard(nullptr);
    }
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::UpstreamProviderAdminController>())
    {
        ctrl->setRuntime(nullptr);
    }
#endif  // WITH_SOCIAL
    if (auto ctrl = drogon::DrClassMap::getSingleInstance<
          fulla::drogon::controllers::AuthProvidersController>())
    {
        ctrl->setSocialLoginGuard(nullptr);
        ctrl->setUpstreamRuntime(nullptr);
    }

#ifdef WITH_SOCIAL
    if (state.upstreamRuntime)
    {
        state.upstreamRuntime->setLegacyApplier(nullptr);
    }
    state.upstreamRuntime.reset();
    state.oidcUpstreamService.reset();
    state.socialLinkService.reset();
    state.gitHubAuthService.reset();
    state.weChatAuthService.reset();
    state.googleAuthService.reset();
#endif  // WITH_SOCIAL
#ifdef WITH_WEBAUTHN
    state.webAuthnChallengeStore.reset();
    state.webAuthnService.reset();
#endif  // WITH_WEBAUTHN
    state.sessionStateBridge.reset();
    state.consentChallengeStore.reset();
    state.failureRateLimiter.reset();
    state.mfaService.reset();
    state.webhookService.reset();
    state.scimService.reset();
    state.sessionStore.reset();
    state.sessionManager.reset();
    state.notifier.reset();
    state.oauthHttpClient.reset();
    state.authService.reset();
}

}  // namespace bootstrap
