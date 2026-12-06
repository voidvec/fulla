#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <drogon/HttpClient.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include "HttpTestClient.h"
#include "RequestLatencyAssertions.h"

#include <string>
#include <vector>

namespace
{
::drogon::HttpResponsePtr sendLatencyRequestOnce(
  ::drogon::HttpMethod method,
  const std::string &path,
  const std::string &body,
  const std::string &authorization = "",
  ::drogon::ContentType contentType = ::drogon::CT_APPLICATION_X_FORM,
  double timeout = 10
)
{
    auto request = ::drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(path);
    request->setContentTypeCode(contentType);
    request->setBody(body);
    if (!authorization.empty())
        request->addHeader("Authorization", authorization);
    auto client = ::drogon::HttpClient::newHttpClient(
      fulla::test::http::kTestBaseUrl, ::drogon::app().getLoop()
    );
    const auto [result, response] = client->sendRequest(request, timeout);
    return result == ::drogon::ReqResult::Ok ? response : nullptr;
}
}  // namespace

DROGON_TEST(Integration_P2_Plugin_RequestLatency_ValidationFailures)
{
    REQUIRE(fulla::test::http::serverReachable());
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    auto *exporter = ::drogon::app().getPlugin<::drogon::plugin::PromExporter>();
    REQUIRE(plugin != nullptr);
    REQUIRE(exporter != nullptr);
    const std::string storage = plugin->getStorageType();
    struct Request
    {
        ::drogon::HttpMethod method;
        std::string operation;
        std::string path;
        std::string body;
        ::drogon::HttpStatusCode status;
    };
    const std::vector<Request> requests{
      {::drogon::Post, "token", "/oauth2/token", "grant_type=unsupported_latency_test", ::drogon::k400BadRequest},
      {::drogon::Post, "introspect", "/oauth2/introspect", "token=missing", ::drogon::k401Unauthorized},
      {::drogon::Post, "revoke", "/oauth2/revoke", "token=missing", ::drogon::k401Unauthorized},
      {::drogon::Get, "authorize", "/oauth2/authorize?response_type=code&client_id=fulla-portal"
        "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5173%2Fcallback", "", ::drogon::k400BadRequest},
      {::drogon::Post, "login", "/oauth2/login?json=true", "", ::drogon::k400BadRequest}
    };
    for (const auto &request : requests)
    {
        const auto before = fulla::test::metrics::captureRequestLatency(*exporter, storage);
        auto response = sendLatencyRequestOnce(request.method, request.path, request.body);
        REQUIRE(response != nullptr);
        CHECK(response->statusCode() == request.status);
        const auto after = fulla::test::metrics::captureRequestLatency(*exporter, storage);
        const bool exact = fulla::test::metrics::hasExactRequestLatencyDelta(before, after, request.operation);
        if (!exact)
            LOG_ERROR << "Request latency " << request.operation << " before: "
                      << fulla::test::metrics::requestLatencySummary(before) << " after: "
                      << fulla::test::metrics::requestLatencySummary(after);
        CHECK(exact);
    }
}
