#include <fulla/drogon/adapters/DrogonOAuthHttpClient.h>
#include <fulla/common/config/ConfigManager.h>
#include <fulla/identity/WebhookDeliveryService.h>

#include <drogon/HttpClient.h>
#include <drogon/drogon.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>

namespace fulla::drogon::adapters
{

namespace
{

// Split a full URL into (origin, path+query) so it can be passed to
// drogon::HttpClient::newHttpClient(origin) + HttpRequest::setPath(path).
// url must include a scheme (http:// or https://), matching how every
// caller of this port (Google/WeChat/GitHub auth services) constructs
// its URLs.
std::pair<std::string, std::string> splitUrl(const std::string &url)
{
    size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos)
        return {url, "/"};
    size_t pathStart = url.find('/', schemeEnd + 3);
    if (pathStart == std::string::npos)
        return {url, "/"};
    return {url.substr(0, pathStart), url.substr(pathStart)};
}

}  // namespace

namespace
{

// #57: HttpClient::newHttpClient / sendRequest can throw on degenerate URLs
// (e.g. an empty host from a stored "https://" URI). This port is invoked
// from inside async DB callbacks (backchannel logout dispatch); an exception
// escaping there reaches the Drogon event loop and terminates the process.
// Degrade to a transport-failure result instead -- callers treat it as a
// failed delivery and audit it.
::fulla::identity::OAuthHttpResult transportFailureResult()
{
    ::fulla::identity::OAuthHttpResult out;
    out.transportOk = false;
    return out;
}

bool isProductionEnv()
{
    const char *env = fulla::common::config::ConfigManager::getProcessEnv("FULLA_ENV");
    if (!env)
        return false;
    std::string val(env);
    std::transform(val.begin(), val.end(), val.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return val == "production" || val == "prod";
}

// #561: Delivery-time SSRF protection in production for outbound OAuth /
// Backchannel Logout HTTP requests. Rejects non-HTTPS targets and any host
// resolving to private, loopback, link-local/IMDS, CGNAT, or ULA addresses.
bool isAllowedOutboundUrl(const std::string &url)
{
    if (!isProductionEnv())
        return true;

    std::string host;
    if (!fulla::identity::WebhookDeliveryService::extractHostFromHttpsUrl(url, host) ||
        host.empty())
    {
        return false;
    }
    if (fulla::identity::WebhookDeliveryService::isPrivateOrReservedIp(host))
        return false;

    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return false;

    bool hasPublic = false;
    bool sawPrivate = false;
    for (struct addrinfo *p = res; p != nullptr; p = p->ai_next)
    {
        char buf[INET6_ADDRSTRLEN]{};
        const char *converted = nullptr;
        if (p->ai_family == AF_INET)
        {
            const auto *addr = reinterpret_cast<const struct sockaddr_in *>(p->ai_addr);
            converted = ::inet_ntop(AF_INET, &addr->sin_addr, buf, sizeof(buf));
        }
        else if (p->ai_family == AF_INET6)
        {
            const auto *addr = reinterpret_cast<const struct sockaddr_in6 *>(p->ai_addr);
            converted = ::inet_ntop(AF_INET6, &addr->sin6_addr, buf, sizeof(buf));
        }
        if (!converted)
            continue;
        const std::string ip(converted);
        if (fulla::identity::WebhookDeliveryService::isPrivateOrReservedIp(ip))
        {
            sawPrivate = true;
            break;
        }
        hasPublic = true;
    }
    ::freeaddrinfo(res);
    return hasPublic && !sawPrivate;
}

}  // namespace

void DrogonOAuthHttpClient::postForm(
  const std::string &url,
  const std::vector<std::pair<std::string, std::string>> &params,
  ResultCallback &&cb
)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    if (!isAllowedOutboundUrl(url))
    {
        LOG_WARN << "DrogonOAuthHttpClient::postForm: blocked disallowed outbound URL in production";
        (*sharedCb)(transportFailureResult());
        return;
    }
    try
    {
        auto [origin, path] = splitUrl(url);
        auto client = ::drogon::HttpClient::newHttpClient(origin);
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setMethod(::drogon::Post);
        req->setPath(path);
        // GitHub's token endpoint answers form-encoded unless the request
        // asks for JSON (the fallback path in GitHubController::exchangeCodeForToken
        // sends the same header); getJsonObject() below cannot parse the
        // form-encoded default. GitHub's REST API also rejects requests
        // without a User-Agent.
        req->setContentTypeCode(::drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Accept", "application/json");
        req->addHeader("User-Agent", "fulla-server");
        for (const auto &[key, value] : params)
            req->setParameter(key, value);

        // Enforce a bounded outbound timeout (10s) so unresponsive remote RPs
        // or upstream providers cannot pin sockets / HttpClient instances forever.
        client->sendRequest(
          req,
          [sharedCb, client](::drogon::ReqResult result, const ::drogon::HttpResponsePtr &response) {
              fulla::identity::OAuthHttpResult out;
              out.transportOk = result == ::drogon::ReqResult::Ok && response != nullptr;
              if (response)
              {
                  out.statusCode = response->getStatusCode();
                  auto json = response->getJsonObject();
                  if (json)
                      out.body = *json;
              }
              (*sharedCb)(out);
          },
          10.0
        );
    }
    catch (const std::exception &)
    {
        LOG_ERROR << "DrogonOAuthHttpClient::postForm: transport setup failed";
        (*sharedCb)(transportFailureResult());
    }
    catch (...)
    {
        LOG_ERROR << "DrogonOAuthHttpClient::postForm: unknown transport failure";
        (*sharedCb)(transportFailureResult());
    }
}

void DrogonOAuthHttpClient::getWithBearerToken(
  const std::string &url,
  const std::string &bearerToken,
  ResultCallback &&cb
)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    if (!isAllowedOutboundUrl(url))
    {
        LOG_WARN << "DrogonOAuthHttpClient::getWithBearerToken: blocked disallowed outbound URL in production";
        (*sharedCb)(transportFailureResult());
        return;
    }
    try
    {
        auto [origin, path] = splitUrl(url);
        auto client = ::drogon::HttpClient::newHttpClient(origin);
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setPath(path);
        if (!bearerToken.empty())
            req->addHeader("Authorization", "Bearer " + bearerToken);
        req->addHeader("Accept", "application/json");
        req->addHeader("User-Agent", "fulla-server");

        // Enforce a bounded outbound timeout (10s) to prevent slow-peer hangs.
        client->sendRequest(
          req,
          [sharedCb, client](::drogon::ReqResult result, const ::drogon::HttpResponsePtr &response) {
              fulla::identity::OAuthHttpResult out;
              out.transportOk = result == ::drogon::ReqResult::Ok && response != nullptr;
              if (response)
              {
                  out.statusCode = response->getStatusCode();
                  auto json = response->getJsonObject();
                  if (json)
                      out.body = *json;
              }
              (*sharedCb)(out);
          },
          10.0
        );
    }
    catch (const std::exception &)
    {
        LOG_ERROR << "DrogonOAuthHttpClient::getWithBearerToken: transport setup failed";
        (*sharedCb)(transportFailureResult());
    }
    catch (...)
    {
        LOG_ERROR << "DrogonOAuthHttpClient::getWithBearerToken: unknown transport failure";
        (*sharedCb)(transportFailureResult());
    }
}

}  // namespace fulla::drogon::adapters
