// tests/integration/admin/AdminUserImportHttpTest.cc
//
// P2-5b: HTTP integration tests for POST /api/admin/users/import
// (libs/drogon/src/admin/UserImportService.cc + the pure CSV parser in
// libs/identity). The parser's own unit tests live in
// libs/identity/test/UserImportCsvTest.cc; this file covers the endpoint:
//   1. Auth and request-level validation (401 / 403 / 400 family).
//   2. Partial mode: per-row report (created / skipped / failed), generated
//      temporary passwords, default roles, audit rows, and the idempotent
//      re-run (everything already imported reports skipped).
//   3. Strict mode: one bad row refuses the whole document before any
//      write; a fully valid strict document imports in order.
//
// Storage: Postgres-only; cases skip cleanly under memory.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>

#include "HttpTestClient.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using fulla::test::http::loginAsAdmin;
using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendGet;
using fulla::test::http::sendPostForm;
using fulla::test::http::sendPostJson;
using fulla::test::http::serverReachable;
using fulla::test::http::statusIs;

#define USER_IMPORT_SKIP_GUARD                                   \
    do                                                           \
    {                                                            \
        if (!postgresAvailable() || !serverReachable())          \
        {                                                        \
            CHECK(true);                                         \
            return;                                              \
        }                                                        \
    } while (0)

namespace
{

using Rows = std::vector<std::vector<std::string>>;

std::string uniqueSuffix()
{
    return std::to_string(
      std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch())
        .count());
}

// One bound-parameter query, every cell as text (NULL -> ""). nullopt means
// the statement failed (asserted by the caller, never swallowed).
template <typename... Args>
std::optional<Rows> sqlRows(const std::string &sql, Args &&...args)
{
    auto db = ::drogon::app().getDbClient();
    if (!db)
        return std::nullopt;
    try
    {
        auto result = db->execSqlAsyncFuture(sql, std::forward<Args>(args)...).get();
        Rows out;
        for (const auto &r : result)
        {
            std::vector<std::string> cells;
            for (const auto &c : r)
                // `template` keyword: GCC two-phase lookup requires it on a
                // dependent name (MSVC accepts the bare form).
                cells.push_back(c.isNull() ? std::string() : c.template as<std::string>());
            out.push_back(std::move(cells));
        }
        return out;
    }
    catch (const ::drogon::orm::DrogonDbException &)
    {
        return std::nullopt;
    }
}

// Console-client bearer for a non-admin user (the shared recipe), used for
// the 403 leg.
std::optional<std::string> consoleBearer(const std::string &username, const std::string &secret)
{
    const std::string verifier = ::fulla::drogon::utils::generateSecureToken(32);
    const std::string challenge =
      ::fulla::drogon::utils::computeCodeChallenge(verifier, "S256");
    const std::string loginForm =
      "username=" + username + "&password=" + secret +
      "&client_id=fulla-admin-console"
      "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
      "&scope=openid%20profile&state=usrimport-bearer"
      "&code_challenge=" + challenge +
      "&code_challenge_method=S256&json=true";
    auto loginResp = sendPostForm("/oauth2/login", loginForm);
    if (!loginResp || loginResp->getStatusCode() != ::drogon::k200OK)
        return std::nullopt;
    Json::Value loginJson;
    if (!parseJsonBody(loginResp, loginJson))
        return std::nullopt;
    const std::string code = loginJson.get("code", "").asString();
    if (code.empty())
        return std::nullopt;
    const std::string tokenForm =
      "grant_type=authorization_code&code=" + code +
      "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
      "&client_id=fulla-admin-console&client_secret=&code_verifier=" + verifier;
    auto tokenResp = sendPostForm("/oauth2/token", tokenForm);
    if (!tokenResp || tokenResp->getStatusCode() != ::drogon::k200OK)
        return std::nullopt;
    Json::Value tokenJson;
    if (!parseJsonBody(tokenResp, tokenJson))
        return std::nullopt;
    const std::string access = tokenJson.get("access_token", "").asString();
    if (access.empty())
        return std::nullopt;
    return access;
}

Json::Value importBody(
  const std::string &csv,
  const std::string &mode = "",
  const Json::Value &defaultRoles = Json::Value(),
  const Json::Value *emailVerified = nullptr
)
{
    Json::Value body;
    body["csv"] = csv;
    if (!mode.empty())
        body["mode"] = mode;
    if (!defaultRoles.isNull())
        body["default_roles"] = defaultRoles;
    if (emailVerified != nullptr)
        body["email_verified"] = *emailVerified;
    return body;
}

// The report helpers keep the assertions readable.
Json::Value reportOf(const ::drogon::HttpResponsePtr &resp)
{
    Json::Value body;
    parseJsonBody(resp, body);
    return body;
}

bool findResult(
  const Json::Value &report,
  const std::string &username,
  Json::Value &out
)
{
    for (const auto &r : report["results"])
    {
        if (r["username"].asString() == username)
        {
            out = r;
            return true;
        }
    }
    return false;
}

std::optional<int64_t> scalar(const std::optional<Rows> &rows)
{
    if (!rows || rows->empty())
        return std::nullopt;
    try
    {
        return std::stoll((*rows)[0][0]);
    }
    catch (...)
    {
        return std::nullopt;
    }
}

void cleanupUsers(const std::vector<std::string> &usernames, int64_t auditBaseline)
{
    for (const auto &username : usernames)
        sqlRows("DELETE FROM users WHERE username = $1", username);
    sqlRows(
      "DELETE FROM audit_logs WHERE id > $1 AND action IN ('user_create', 'user_import_completed')",
      auditBaseline
    );
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. Auth + request-level validation. Nothing here may touch the database.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminUserImport_RequestValidation)
{
    USER_IMPORT_SKIP_GUARD;

    // No token: the AuthorizationFilter answers 401 before the handler.
    {
        Json::Value body;
        body["csv"] = "username\nalice\n";
        auto resp = sendPostJson("/api/admin/users/import", body);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k401Unauthorized));
    }

    // A plain (non-admin) authenticated user: the /api/admin RBAC gate
    // answers 403.
    {
        const std::string suffix = uniqueSuffix();
        const std::string username = "qa_ui_plain_" + suffix;
        const std::string secret = "Qa7!" + ::fulla::drogon::utils::generateSecureToken(12);
        Json::Value reg;
        reg["username"] = username;
        reg["password"] = secret;
        reg["email"] = username + "@qa.example";
        auto registered = sendPostJson("/api/register", reg);
        REQUIRE(registered != nullptr);
        CHECK(registered->getStatusCode() < 300);
        REQUIRE(sqlRows("UPDATE users SET email_verified = true WHERE username = $1", username)
                  .has_value());
        auto bearer = consoleBearer(username, secret);
        REQUIRE(bearer.has_value());
        Json::Value body;
        body["csv"] = "username\nalice\n";
        auto resp = sendPostJson("/api/admin/users/import", body, *bearer);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k403Forbidden));
        sqlRows("DELETE FROM users WHERE username = $1", username);
    }

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // Missing csv member.
    {
        Json::Value body;
        body["mode"] = "partial";
        auto resp = sendPostJson("/api/admin/users/import", body, *token);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_MISSING_REQUIRED_FIELD");
    }

    // Unreadable / invalid header.
    {
        auto resp = sendPostJson(
          "/api/admin/users/import",
          importBody("usernme\nalice\n"),
          *token
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_FORMAT_ERROR");
    }

    // Over the row cap (2000): refused without writing anything.
    {
        std::string csv = "username\n";
        for (int i = 0; i < 2001; ++i)
            csv += "qa_ui_cap_" + uniqueSuffix() + "_" + std::to_string(i) + "\n";
        auto resp = sendPostJson("/api/admin/users/import", importBody(csv), *token);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_INVALID_INPUT");
    }

    // An unknown request-level default role.
    {
        Json::Value roles(Json::arrayValue);
        roles.append("no_such_default_role_" + uniqueSuffix());
        auto resp = sendPostJson(
          "/api/admin/users/import",
          importBody("username\nalice\n", "partial", roles),
          *token
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_INVALID_INPUT");
    }

    // mode must be partial or strict.
    {
        auto resp = sendPostJson(
          "/api/admin/users/import", importBody("username\nalice\n", "best_effort"), *token
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
    }
}

// ---------------------------------------------------------------------------
// 2. Partial mode: mixed report, temporary passwords, audit rows, and the
// idempotent re-run.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminUserImport_Partial_ReportAndIdempotency)
{
    USER_IMPORT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    const std::string suffix = uniqueSuffix();
    const std::string userA = "qa_imp_a_" + suffix;   // created (default role)
    const std::string userB = "qa_imp_b_" + suffix;   // created (temp password)
    const std::string userPre = "qa_imp_pre_" + suffix;  // pre-existing -> skipped
    const std::string userC = "qa_imp_c_" + suffix;   // failed (short password)
    const std::string userD = "qa_imp_d_" + suffix;   // failed (unknown role)
    const std::string userE = "qa_imp_e_" + suffix;   // failed (duplicate email in file)

    // The pre-existing account is created through the admin API (never hand-
    // write user rows; the single-create path seeds role + subject mapping).
    {
        Json::Value body;
        body["username"] = userPre;
        body["password"] = "PreExist123!";
        body["email"] = userPre + "@qa.example";
        auto created = sendPostJson("/api/admin/users", body, *token);
        REQUIRE(created != nullptr);
        CHECK(statusIs(created, drogon::k201Created));
    }

    // Audit watermark: every import audit row this test asserts on must be
    // newer than this id.
    auto baselineRows = sqlRows("SELECT COALESCE(max(id), 0) FROM audit_logs");
    REQUIRE(baselineRows.has_value());
    const auto auditBaseline = scalar(*baselineRows);
    REQUIRE(auditBaseline.has_value());

    std::string csv = "username,email,password,must_change_password,roles\n";
    csv += userA + "," + userA + "@qa.example,Secret123!,false,\n";
    // No password cell: the service issues a temporary one (reported once).
    csv += userB + ",,,false,\n";
    csv += userPre + "," + userPre + "@qa.example,Secret123!,false,\n";
    csv += userC + "," + userC + "@qa.example,short,false,\n";
    csv += userD + "," + userD + "@qa.example,Secret123!,false,no_such_role_" + suffix + "\n";
    csv += userE + "," + userA + "@qa.example,Secret123!,false,\n";

    auto resp = sendPostJson(
      "/api/admin/users/import", importBody(csv, "partial"), *token
    );
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value report = reportOf(resp);
    REQUIRE(report.isMember("total"));
    CHECK(report["mode"].asString() == "partial");
    CHECK(report["total"].asUInt64() == 6);
    CHECK(report["created"].asUInt64() == 2);
    CHECK(report["skipped"].asUInt64() == 1);
    CHECK(report["failed"].asUInt64() == 3);

    Json::Value ra, rb, rpre, rc, rd, re;
    REQUIRE(findResult(report, userA, ra));
    CHECK(ra["status"].asString() == "created");
    CHECK(ra["line"].asUInt64() == 2);
    CHECK(ra["roles_assigned"].size() == 1);
    CHECK(ra["roles_assigned"][0].asString() == "user");
    CHECK(ra["temp_password"].isNull());

    REQUIRE(findResult(report, userB, rb));
    CHECK(rb["status"].asString() == "created");
    // A row without a password gets a one-time temporary password and is
    // flagged for replacement at first sign-in.
    CHECK(!rb["temp_password"].asString().empty());
    CHECK(rb["temp_password"].asString().size() >= 12);

    REQUIRE(findResult(report, userPre, rpre));
    CHECK(rpre["status"].asString() == "skipped");
    CHECK(rpre["code"].asString() == "VALIDATION_USERNAME_TAKEN");

    REQUIRE(findResult(report, userC, rc));
    CHECK(rc["status"].asString() == "failed");
    CHECK(rc["code"].asString() == "VALIDATION_PASSWORD_TOO_SHORT");

    REQUIRE(findResult(report, userD, rd));
    CHECK(rd["status"].asString() == "failed");
    CHECK(rd["code"].asString() == "VALIDATION_INVALID_INPUT");
    CHECK(rd["message"].asString().find("no_such_role_" + suffix) != std::string::npos);

    REQUIRE(findResult(report, userE, re));
    CHECK(re["status"].asString() == "failed");
    CHECK(re["code"].asString() == "VALIDATION_RESOURCE_CONFLICT");

    // ---- DB state ---------------------------------------------------------
    auto userARows = sqlRows(
      "SELECT u.id, (SELECT count(*) FROM user_roles ur JOIN roles r ON r.id = ur.role_id "
      "WHERE ur.user_id = u.id AND r.name = 'user'), "
      "(SELECT count(*) FROM oauth2_subject_mappings s WHERE s.internal_user_id = u.id) "
      "FROM users u WHERE u.username = $1",
      userA
    );
    REQUIRE(userARows.has_value());
    REQUIRE(userARows->size() == 1);
    CHECK((*userARows)[0][1] == "1");  // default role assigned
    CHECK((*userARows)[0][2] == "1");  // local subject mapping present

    auto userBRows = sqlRows(
      "SELECT must_change_password FROM users WHERE username = $1", userB
    );
    REQUIRE(userBRows.has_value());
    REQUIRE(userBRows->size() == 1);
    // PG renders booleans as t/f through the text cast.
    CHECK((*userBRows)[0][0] == "t");

    auto userCRows = sqlRows("SELECT count(*) FROM users WHERE username = $1", userC);
    CHECK(scalar(userCRows).has_value());
    CHECK(scalar(userCRows).value() == 0);  // failed rows create nothing
    auto userDRows = sqlRows("SELECT count(*) FROM users WHERE username = $1", userD);
    CHECK(scalar(userDRows).has_value());
    CHECK(scalar(userDRows).value() == 0);

    // ---- audit (bounded poll: audit_logs writes are async fire-and-forget) -
    std::optional<Rows> importAudit;
    std::optional<Rows> createAudit;
    const auto auditDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;)
    {
        importAudit = sqlRows(
          "SELECT details->>'created', details->>'skipped', details->>'failed', details->>'mode' "
          "FROM audit_logs WHERE id > $1 AND action = 'user_import_completed'",
          *auditBaseline
        );
        createAudit = sqlRows(
          "SELECT count(*) FROM audit_logs WHERE id > $1 AND action = 'user_create' "
          "AND target_id IN (SELECT cast(id as text) FROM users WHERE username IN ($2, $3))",
          *auditBaseline, userA, userB
        );
        if (importAudit.has_value() && !importAudit->empty() &&
            scalar(createAudit).value_or(0) == 2)
            break;
        if (std::chrono::steady_clock::now() >= auditDeadline)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    REQUIRE(importAudit.has_value());
    REQUIRE(!importAudit->empty());
    CHECK((*importAudit)[0][0] == "2");
    CHECK((*importAudit)[0][1] == "1");
    CHECK((*importAudit)[0][2] == "3");
    CHECK((*importAudit)[0][3] == "partial");

    REQUIRE(createAudit.has_value());
    CHECK(scalar(createAudit).has_value());
    CHECK(scalar(createAudit).value() == 2);  // one user_create per created row

    // ---- idempotent re-run -------------------------------------------------
    auto rerun = sendPostJson("/api/admin/users/import", importBody(csv, "partial"), *token);
    REQUIRE(rerun != nullptr);
    CHECK(statusIs(rerun, drogon::k200OK));
    Json::Value rerunReport = reportOf(rerun);
    CHECK(rerunReport["created"].asUInt64() == 0);
    // A, B and the pre-existing account are now all "already exists".
    // userE stays FAILED: its address still duplicates userA's within the
    // file, and the parser conflict fires before the DB precheck.
    CHECK(rerunReport["skipped"].asUInt64() == 3);
    CHECK(rerunReport["failed"].asUInt64() == 3);

    cleanupUsers({userA, userB, userC, userD, userE, userPre}, *auditBaseline);
}

// ---------------------------------------------------------------------------
// 3. Strict mode: one bad row refuses the document before any write; a fully
// valid strict document imports.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminUserImport_Strict_AllOrNothing)
{
    USER_IMPORT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    const std::string suffix = uniqueSuffix();
    const std::string userA = "qa_simp_a_" + suffix;
    const std::string userB = "qa_simp_b_" + suffix;
    const std::string userBad = "qa_simp_bad_" + suffix;

    auto baselineRows = sqlRows("SELECT COALESCE(max(id), 0) FROM audit_logs");
    REQUIRE(baselineRows.has_value());
    const auto auditBaseline = scalar(*baselineRows);
    REQUIRE(auditBaseline.has_value());

    // Refused document: two good rows + one with an unknown role.
    std::string badCsv = "username,email,password,roles\n";
    badCsv += userA + "," + userA + "@qa.example,Secret123!,user\n";
    badCsv += userBad + "," + userBad + "@qa.example,short,user\n";
    badCsv += userB + "," + userB + "@qa.example,Secret123!,user\n";
    auto refused = sendPostJson(
      "/api/admin/users/import", importBody(badCsv, "strict"), *token
    );
    REQUIRE(refused != nullptr);
    CHECK(statusIs(refused, drogon::k200OK));
    Json::Value refusedReport = reportOf(refused);
    CHECK(refusedReport["mode"].asString() == "strict");
    CHECK(refusedReport["created"].asUInt64() == 0);
    CHECK(refusedReport["skipped"].asUInt64() == 2);
    CHECK(refusedReport["failed"].asUInt64() == 1);
    CHECK(refusedReport["message"].asString().find("nothing was written") != std::string::npos);
    // The clean rows are reported as not imported.
    Json::Value ra;
    REQUIRE(findResult(refusedReport, userA, ra));
    CHECK(ra["status"].asString() == "skipped");
    CHECK(ra["message"].asString().find("strict mode") != std::string::npos);

    // Nothing was written.
    auto anyUser = sqlRows(
      "SELECT count(*) FROM users WHERE username IN ($1, $2, $3)", userA, userB, userBad
    );
    REQUIRE(anyUser.has_value());
    CHECK(scalar(anyUser).has_value());
    CHECK(scalar(anyUser).value() == 0);
    // ...and only the summary audit row landed (no user_create).
    // Bounded poll: audit_logs writes are async fire-and-forget.
    bool sawSummaryOnly = false;
    std::optional<Rows> auditRows;
    const auto strictAuditDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;)
    {
        auditRows = sqlRows(
          "SELECT action, count(*) FROM audit_logs WHERE id > $1 "
          "AND action IN ('user_create', 'user_import_completed') GROUP BY action",
          *auditBaseline
        );
        sawSummaryOnly = false;
        if (auditRows.has_value())
        {
            for (const auto &row : *auditRows)
            {
                if (row[0] == "user_import_completed" && row[1] == "1")
                    sawSummaryOnly = true;
            }
        }
        if (sawSummaryOnly || std::chrono::steady_clock::now() >= strictAuditDeadline)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    REQUIRE(auditRows.has_value());
    for (const auto &row : *auditRows)
        CHECK(row[0] != "user_create");
    CHECK(sawSummaryOnly);

    // A fully valid strict document imports.
    std::string goodCsv = "username,email,password,roles\n";
    goodCsv += userA + "," + userA + "@qa.example,Secret123!,user\n";
    goodCsv += userB + "," + userB + "@qa.example,Secret123!,\n";
    auto ok = sendPostJson(
      "/api/admin/users/import", importBody(goodCsv, "strict"), *token
    );
    REQUIRE(ok != nullptr);
    CHECK(statusIs(ok, drogon::k200OK));
    Json::Value okReport = reportOf(ok);
    CHECK(okReport["created"].asUInt64() == 2);
    CHECK(okReport["failed"].asUInt64() == 0);
    auto both = sqlRows(
      "SELECT count(*) FROM users WHERE username IN ($1, $2)", userA, userB
    );
    REQUIRE(both.has_value());
    CHECK(scalar(both).has_value());
    CHECK(scalar(both).value() == 2);

    cleanupUsers({userA, userB, userBad}, *auditBaseline);
}
