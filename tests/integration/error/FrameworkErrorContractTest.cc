// DR-1.4 / D9 (Stage 1): Framework-level HTTP error response contract &
// Drogon 1.9.14 behavior verification.
//
// Guards three invariants established during the Drogon 1.9.13 -> 1.9.14 upgrade:
//   1. All controller route path parameters use std::string (never numeric
//      typed parameters), so Drogon 1.9.14's #2551/#2558 bad-path-parameter
//      500 -> 400 change cannot silently emit a default 400 HTML page.
//   2. Framework-level HTTP errors (404 / 405) emitted by Drogon's default
//      getCustomErrorHandler() retain their documented Stage-1 shape (D9a),
//      explicitly distinct from app().getExceptionHandler().
//   3. Ambiguous HTTP requests carrying both Content-Length and
//      Transfer-Encoding are rejected with 400 Bad Request (#2550 / #2665).

#include <drogon/HttpClient.h>
#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <trantor/net/TcpClient.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <regex>
#include <string>
#include <vector>

namespace
{

constexpr const char *kTestServerUrl = "http://127.0.0.1:5555";
constexpr uint16_t kTestServerPort = 5555;

bool isServerReachable()
{
    auto client = drogon::HttpClient::newHttpClient(kTestServerUrl);
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Get);
    req->setPath("/health/live");
    auto [res, resp] = client->sendRequest(req, 2.0);
    return res == drogon::ReqResult::Ok && resp != nullptr;
}

std::filesystem::path findRepoRoot()
{
    namespace fs = std::filesystem;
    fs::path cur = fs::current_path();
    for (int i = 0; i < 8; ++i)
    {
        if (fs::exists(cur / "conanfile.py") && fs::exists(cur / "libs" / "drogon"))
            return cur;
        if (!cur.has_parent_path() || cur.parent_path() == cur)
            break;
        cur = cur.parent_path();
    }
    return {};
}

}  // namespace

DROGON_TEST(Unit_P0_FrameworkError_AllControllerPathParamsAreStrings)
{
    namespace fs = std::filesystem;
    const fs::path root = findRepoRoot();
    if (root.empty())
    {
        LOG_WARN << "DR-1.4 static path-param check skipped: repo root not found from CWD";
        CHECK(true);
        return;
    }

    const std::vector<fs::path> dirs = {
        root / "libs" / "drogon" / "include" / "fulla" / "drogon" / "controllers",
        root / "apps" / "server" / "src",
    };

    // Match handler declarations that take path parameters after callback
    // (i.e. 3rd+ parameter in a controller method declared alongside METHOD_LIST_BEGIN).
    // Verify no typed numeric path parameters (int, int64_t, uint64_t, size_t, double, float)
    // appear in controller handler signatures that bind path segments.
    const std::regex kNumericPathParam(
        R"(std::function<void\s*\(\s*const\s+(?:drogon::)?HttpResponsePtr\s*&\s*\)>\s*&&\s*[A-Za-z_][A-Za-z0-9_]*\s*,\s*(?:const\s+)?(?:int|int32_t|int64_t|uint32_t|uint64_t|size_t|long|short|double|float)\b)");

    std::vector<std::string> violations;
    for (const auto &dir : dirs)
    {
        if (!fs::exists(dir))
            continue;
        for (const auto &entry : fs::recursive_directory_iterator(dir))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".h")
                continue;
            std::ifstream in(entry.path());
            std::string content((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
            if (content.find("METHOD_LIST_BEGIN") == std::string::npos)
                continue;
            if (std::regex_search(content, kNumericPathParam))
            {
                violations.push_back(entry.path().generic_string());
            }
        }
    }

    CHECK(violations.empty());
}

DROGON_TEST(Integration_P0_FrameworkError_UnknownRoute_ReturnsDefault404)
{
    if (!isServerReachable())
    {
        LOG_WARN << "Server not listening on 127.0.0.1:5555; skipping live 404 contract check";
        CHECK(true);
        return;
    }

    auto client = drogon::HttpClient::newHttpClient(kTestServerUrl);
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Get);
    req->setPath("/__dr14_nonexistent_route__");
    req->addHeader("Origin", "http://localhost:5173");

    auto [res, resp] = client->sendRequest(req, 5.0);
    REQUIRE(res == drogon::ReqResult::Ok);
    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == drogon::k404NotFound);
    // D9a (Stage 1): Drogon's default custom error handler returns HTML (not
    // application/json Error Envelope). This guards the current contract until
    // the v2.0.0 MAJOR go/no-go decision.
    CHECK(resp->getContentType() != drogon::CT_APPLICATION_JSON);
}

DROGON_TEST(Integration_P0_FrameworkError_DisallowedMethod_ReturnsDefault405)
{
    if (!isServerReachable())
    {
        LOG_WARN << "Server not listening on 127.0.0.1:5555; skipping live 405 contract check";
        CHECK(true);
        return;
    }

    auto client = drogon::HttpClient::newHttpClient(kTestServerUrl);
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Delete);
    req->setPath("/.well-known/openid-configuration");

    auto [res, resp] = client->sendRequest(req, 5.0);
    REQUIRE(res == drogon::ReqResult::Ok);
    REQUIRE(resp != nullptr);
    CHECK(resp->getStatusCode() == drogon::k405MethodNotAllowed);
}

DROGON_TEST(Integration_P0_FrameworkError_AmbiguousClTe_RejectedWith400)
{
    if (!isServerReachable())
    {
        LOG_WARN << "Server not listening on 127.0.0.1:5555; skipping live CL+TE framing check";
        CHECK(true);
        return;
    }

    auto promise = std::make_shared<std::promise<std::string>>();
    auto future = promise->get_future();
    auto settled = std::make_shared<std::atomic<bool>>(false);

    auto *loop = drogon::app().getIOLoop(0);
    auto tcpClient = std::make_shared<trantor::TcpClient>(
        loop, trantor::InetAddress("127.0.0.1", kTestServerPort), "dr14_clte_probe");

    auto rawBuf = std::make_shared<std::string>();
    tcpClient->setConnectionCallback([](const trantor::TcpConnectionPtr &conn) {
        if (conn->connected())
        {
            const std::string ambiguousReq =
                "POST /health/live HTTP/1.1\r\n"
                "Host: 127.0.0.1:5555\r\n"
                "Content-Length: 4\r\n"
                "Transfer-Encoding: chunked\r\n"
                "Connection: close\r\n"
                "\r\n"
                "0\r\n\r\n";
            conn->send(ambiguousReq);
        }
    });
    tcpClient->setMessageCallback(
        [promise, settled, rawBuf](const trantor::TcpConnectionPtr &conn,
                                   trantor::MsgBuffer *buf) {
            rawBuf->append(buf->peek(), buf->readableBytes());
            buf->retrieveAll();
            if (rawBuf->find("\r\n") != std::string::npos && !settled->exchange(true))
            {
                promise->set_value(*rawBuf);
                conn->shutdown();
            }
        });

    tcpClient->connect();

    const auto status = future.wait_for(std::chrono::seconds(5));
    tcpClient->disconnect();
    REQUIRE(status == std::future_status::ready);
    const std::string responseHead = future.get();
    // Drogon 1.9.14 (#2550 / #2665) rejects ambiguous CL + TE requests with 400.
    CHECK(responseHead.find("HTTP/1.1 400") != std::string::npos);
}
