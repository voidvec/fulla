// tests/integration/admin/AdminAuditApiHttpTest.cc
//
// HTTP integration tests for the audit admin API
// (libs/drogon/src/admin/AuditService.cc + controllers/AuditController.cc).
//
// Coverage target: AuditService (294 LOC, 0% today) + AuditController (80 LOC).
//
// Storage: Postgres-only. listLogs and getDashboardStats call getDbClient()
// directly; dashboard is metadata-only (no DB) but still lives under
// /api/admin/* (requires the admin token). All cases skip cleanly under memory.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>

#include "HttpTestClient.h"

#include <functional>
#include <future>
#include <string>

using fulla::test::http::loginAsAdmin;
using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendGet;
using fulla::test::http::serverReachable;
using fulla::test::http::statusIs;

#define ADMIN_AUDIT_SKIP_GUARD                                \
    do                                                        \
    {                                                         \
        if (!postgresAvailable() || !serverReachable())       \
        {                                                     \
            CHECK(true);                                      \
            return;                                           \
        }                                                     \
    } while (0)

// ---------------------------------------------------------------------------
// dashboard (metadata-only) happy path: GET /api/admin/dashboard -> 200 with
// a static welcome body. This endpoint does not touch the DB; it still
// requires the admin token, so it runs only under Postgres.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminAudit_Dashboard_Returns200)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/dashboard", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
}

// ---------------------------------------------------------------------------
// dashboard auth guard: no token -> 401.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminAudit_Dashboard_NoToken_Returns401)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto resp = sendGet("/api/admin/dashboard");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k401Unauthorized));
}

// ---------------------------------------------------------------------------
// listLogs happy path: GET /api/admin/logs -> 200 with the paginated logs
// shape {status, page, per_page, total, logs}. The preceding admin login
// writes a login-success audit row, so at least one log exists.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminAudit_ListLogs_Returns200)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/logs", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["status"].asString() == "success");
    CHECK(body.isMember("logs"));
    CHECK(body.isMember("page"));
    CHECK(body.isMember("per_page"));
    CHECK(body.isMember("total"));
}

// ---------------------------------------------------------------------------
// #146: `total` must be the count of rows matching the FILTER set, not the
// current page's row count (the pre-fix implementation echoed rows.size(), so
// any client paging via `total` mis-computed). Ground truth comes from a
// direct SQL count of the same filter; a couple of fresh logins guarantee
// more matching rows than one page of per_page=3.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminAudit_ListLogs_TotalIsFilteredCount)
{
    ADMIN_AUDIT_SKIP_GUARD;

    for (int i = 0; i < 4; ++i)
    {
        auto extra = loginAsAdmin();
        REQUIRE(extra.has_value());
    }
    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto db = drogon::app().getDbClient();
    REQUIRE(db != nullptr);
    std::promise<long long> countPromise;
    db->execSqlAsync(
      "SELECT count(*) AS n FROM audit_logs WHERE action = 'login_success'",
      [&countPromise](const drogon::orm::Result &rows) {
          countPromise.set_value(rows.empty() ? 0 : rows[0]["n"].as<long long>());
      },
      [&countPromise](const drogon::orm::DrogonDbException &) { countPromise.set_value(-1); }
    );
    const long long expected = countPromise.get_future().get();
    REQUIRE(expected > 3);  // enough rows that the page-size bug would diverge

    auto resp = sendGet("/api/admin/logs?action=login_success&per_page=3&page=1", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["total"].asInt64() == expected);
    CHECK(body["logs"].size() <= 3);
}

// ---------------------------------------------------------------------------
// listLogs auth guard: no token -> 401.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminAudit_ListLogs_NoToken_Returns401)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto resp = sendGet("/api/admin/logs");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k401Unauthorized));
}

// ---------------------------------------------------------------------------
// getDashboardStats happy path: GET /api/admin/dashboard/stats -> 200 with
// the aggregate stats shape {status, total_users, total_clients,
// active_tokens, logs_today, failures_today}. Exercises the multi-table count
// aggregation branch in AuditService.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminAudit_DashboardStats_Returns200)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/dashboard/stats", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["status"].asString() == "success");
    CHECK(body.isMember("total_users"));
    CHECK(body.isMember("total_clients"));
    CHECK(body.isMember("active_tokens"));
    CHECK(body.isMember("logs_today"));
    CHECK(body.isMember("failures_today"));
}

// ---------------------------------------------------------------------------
// listLogs pagination param: GET /api/admin/logs?page=1&per_page=5 -> 200 and
// echoes the requested page/per_page. Covers the query-param parsing branch.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminAudit_ListLogs_PaginationParams_Honored)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/logs?page=2&per_page=3", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["page"].asInt() == 2);
    CHECK(body["per_page"].asInt() == 3);
}

// ---------------------------------------------------------------------------
// Regression test: failures_today must only count failures within the last
// 24 hours (matching logs_today), not all-time failures.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminAudit_DashboardStats_FailuresToday_ExcludesOlderThan24h)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto db = drogon::app().getDbClient();
    REQUIRE(db != nullptr);

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // Capture baseline failures_today before inserting fixture rows.
    auto beforeResp = sendGet("/api/admin/dashboard/stats", *token);
    REQUIRE(beforeResp != nullptr);
    CHECK(statusIs(beforeResp, drogon::k200OK));
    Json::Value beforeBody;
    REQUIRE(parseJsonBody(beforeResp, beforeBody));
    const auto beforeFailures = beforeBody["failures_today"].asUInt64();

    const std::string tag = "dashboard-failures-today-regression-test";

    auto cleanup = [db, tag]() {
        std::promise<void> p;
        db->execSqlAsync(
          "DELETE FROM audit_logs WHERE actor_id = $1",
          [&p](const drogon::orm::Result &) { p.set_value(); },
          [&p](const drogon::orm::DrogonDbException &) { p.set_value(); },
          tag
        );
        p.get_future().get();
    };
    cleanup();

    struct ScopeExit
    {
        std::function<void()> fn;
        ~ScopeExit()
        {
            if (fn)
                fn();
        }
    } guard{cleanup};

    // Seed 1 failure older than 24h (48h ago) and 1 failure within 24h (1h ago).
    std::promise<bool> inserted;
    db->execSqlAsync(
      "INSERT INTO audit_logs (timestamp, actor_type, actor_id, action, outcome) VALUES "
      "(NOW() - INTERVAL '48 hours', 'user', $1, 'auth.login', 'failure'), "
      "(NOW() - INTERVAL '1 hour', 'user', $1, 'auth.login', 'failure')",
      [&inserted](const drogon::orm::Result &) { inserted.set_value(true); },
      [&inserted](const drogon::orm::DrogonDbException &) { inserted.set_value(false); },
      tag
    );
    REQUIRE(inserted.get_future().get() == true);

    auto afterResp = sendGet("/api/admin/dashboard/stats", *token);
    REQUIRE(afterResp != nullptr);
    CHECK(statusIs(afterResp, drogon::k200OK));
    Json::Value afterBody;
    REQUIRE(parseJsonBody(afterResp, afterBody));
    const auto afterFailures = afterBody["failures_today"].asUInt64();

    // Only the failure within 24h should increment failures_today (+1, not +2).
    CHECK(afterFailures == beforeFailures + 1);
}

// ---------------------------------------------------------------------------
// #541 (B10): GET /api/admin/logs supports target_type/target_id/org_id/from/to
// filters and includes org_id + request_id in JSON rows.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminAudit_ListLogs_FiltersAndJsonFields)
{
    ADMIN_AUDIT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto db = drogon::app().getDbClient();
    const std::string tag = "audit_filter_541";
    const std::string reqId = "req-541-trace-001";
    db->execSqlSync("DELETE FROM audit_logs WHERE actor_id = $1", tag);
    db->execSqlSync(
      "INSERT INTO audit_logs (timestamp, actor_type, actor_id, action, target_type, target_id, outcome, request_id) "
      "VALUES (NOW(), 'user', $1, 'client.updated', 'client', 'cid-541', 'success', $2)",
      tag,
      reqId
    );

    const int64_t nowSec =
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      )
        .count();

    auto resp = sendGet(
      "/api/admin/logs?target_type=client&target_id=cid-541&from=" + std::to_string(nowSec - 300) +
        "&to=" + std::to_string(nowSec + 300),
      *token
    );
    REQUIRE(resp != nullptr);
    REQUIRE(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    REQUIRE(body["logs"].isArray());
    REQUIRE(body["logs"].size() >= 1);
    const auto &first = body["logs"][0];
    CHECK(first["target_type"].asString() == "client");
    CHECK(first["target_id"].asString() == "cid-541");
    CHECK(first["request_id"].asString() == reqId);
    CHECK(first.isMember("org_id"));

    // Invalid org_id (non-numeric and > INT32_MAX) -> 400.
    auto badOrg = sendGet("/api/admin/logs?org_id=notanumber", *token);
    REQUIRE(badOrg != nullptr);
    CHECK(statusIs(badOrg, drogon::k400BadRequest));

    auto overflowOrg = sendGet("/api/admin/logs?org_id=4294967297", *token);
    REQUIRE(overflowOrg != nullptr);
    CHECK(statusIs(overflowOrg, drogon::k400BadRequest));

    // Huge epoch timestamp (would overflow * 1000000) -> 400.
    auto overflowFrom = sendGet("/api/admin/logs?from=9223372036854775", *token);
    REQUIRE(overflowFrom != nullptr);
    CHECK(statusIs(overflowFrom, drogon::k400BadRequest));

    // Inverted window from > to -> 400.
    auto badWindow = sendGet("/api/admin/logs?from=2000&to=1000", *token);
    REQUIRE(badWindow != nullptr);
    CHECK(statusIs(badWindow, drogon::k400BadRequest));

    db->execSqlSync("DELETE FROM audit_logs WHERE actor_id = $1", tag);
}
