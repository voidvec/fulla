// tests/integration/admin/AdminRegistrationInvitationHttpTest.cc
//
// P2-5c: HTTP integration tests for the invite-only registration gate
// (SessionController::registerUser + RegistrationInvitationService) and the
// admin invitation console (/api/admin/registration-invitations).
//   1. Flag off (the default): /api/register/info answers invite_only=false
//      and a registration without a code behaves exactly as before.
//   2. Flag on: missing code -> VALIDATION_INVITE_CODE_REQUIRED; unusable
//      code -> VALIDATION_INVITE_CODE_INVALID; a single-use code registers
//      exactly once and then reports exhausted; a bound address rejects a
//      mismatched registration; a revoked code is refused; the admin list
//      never carries the raw code.
//   3. Atomicity: N parallel registrations racing for one single-use code
//      produce exactly one created account (the conditional UPDATE is the
//      arbiter) and exactly one used_count bump.
//   4. Audit: created / used / revoked each leave their event.
//
// The gate is driven through the setInviteOnlyForTesting seam (integration
// tests cannot rewrite the server config at runtime); the seam is reset in
// every exit path. Storage: Postgres-only; cases skip cleanly under memory.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/services/RegistrationInvitationService.h>
#include <fulla/drogon/utils/EmailService.h>

#include "HttpTestClient.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using fulla::drogon::services::RegistrationInvitationService;
using fulla::test::http::loginAsAdmin;
using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendDelete;
using fulla::test::http::sendGet;
using fulla::test::http::sendPostForm;
using fulla::test::http::sendPostJson;
using fulla::test::http::serverReachable;
using fulla::test::http::statusIs;

#define INVITE_SKIP_GUARD                                        \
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

namespace ae = ::fulla::common::observability::audit_events;

using Rows = std::vector<std::vector<std::string>>;

std::string uniqueSuffix()
{
    return std::to_string(
      std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch())
        .count());
}

// RAII pin of the invite-only gate; the destructor always restores the
// config-driven default (a failed REQUIRE must not leak the override into
// later tests).
struct ScopedInviteOnly
{
    explicit ScopedInviteOnly(bool on)
    {
        RegistrationInvitationService::setInviteOnlyForTesting(on);
    }
    ~ScopedInviteOnly()
    {
        RegistrationInvitationService::setInviteOnlyForTesting(std::nullopt);
    }
    ScopedInviteOnly(const ScopedInviteOnly &) = delete;
    ScopedInviteOnly &operator=(const ScopedInviteOnly &) = delete;
};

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

// Form-encoded register (the SPA shape; the JSON branch is covered by the
// parser tests).
::drogon::HttpResponsePtr registerAccount(
  const std::string &username,
  const std::string &password,
  const std::string &email,
  const std::string &inviteCode = ""
)
{
    std::string body = "username=" + username + "&password=" + password +
                       "&email=" + email;
    if (!inviteCode.empty())
        body += "&invite_code=" + inviteCode;
    return sendPostForm("/api/register", body);
}

bool deleteTestUser(const std::string &username)
{
    auto rows = sqlRows("DELETE FROM users WHERE username = $1", username);
    return rows.has_value();
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. Flag off: discovery answers false, bare registration works unchanged.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminRegistrationInvitation_FlagOffIsBackwardCompatible)
{
    INVITE_SKIP_GUARD;
    REQUIRE(postgresAvailable());

    auto info = sendGet("/api/register/info");
    REQUIRE(info != nullptr);
    CHECK(statusIs(info, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(info, body));
    CHECK(body["invite_only"].asBool() == false);

    const std::string suffix = uniqueSuffix();
    auto resp = registerAccount(
      "qa_inv_off_" + suffix, "OpenReg-Secret-1!", "invoff_" + suffix + "@qa.example"
    );
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    CHECK(deleteTestUser("qa_inv_off_" + suffix));
}

// ---------------------------------------------------------------------------
// 2. Flag on: required / invalid codes, single use, bound address, revoke.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminRegistrationInvitation_GateLifecycle)
{
    INVITE_SKIP_GUARD;
    REQUIRE(postgresAvailable());

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto baselineRows = sqlRows("SELECT COALESCE(max(id), 0) FROM audit_logs");
    REQUIRE(baselineRows.has_value());
    const auto auditBaseline = scalar(baselineRows);
    REQUIRE(auditBaseline.has_value());

    // Discovery now answers true with the gate pinned.
    {
        ScopedInviteOnly pin(true);
        auto info = sendGet("/api/register/info");
        REQUIRE(info != nullptr);
        Json::Value body;
        REQUIRE(parseJsonBody(info, body));
        CHECK(body["invite_only"].asBool() == true);
    }

    // Create a single-use invitation bound to an address (admin API).
    std::string rawCode;
    int32_t invitationId = 0;
    const std::string boundEmail = "invb_" + uniqueSuffix() + "@qa.example";
    {
        Json::Value createBody;
        createBody["email"] = boundEmail;
        createBody["max_uses"] = 1;
        auto resp = sendPostJson("/api/admin/registration-invitations", createBody, *token);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k201Created));
        Json::Value body;
        REQUIRE(parseJsonBody(resp, body));
        rawCode = body["code"].asString();
        invitationId = body["id"].asInt();
        CHECK(rawCode.size() >= 16);
        // The raw code appears exactly once in the create response...
        CHECK(!rawCode.empty());
        // ...and the list response never carries it (or any hash).
        auto list = sendGet("/api/admin/registration-invitations", *token);
        REQUIRE(list != nullptr);
        CHECK(statusIs(list, drogon::k200OK));
        Json::Value listBody;
        REQUIRE(parseJsonBody(list, listBody));
        std::string listText = Json::writeString(Json::StreamWriterBuilder(), listBody);
        CHECK(listText.find(rawCode) == std::string::npos);
        CHECK(listText.find("code_hash") == std::string::npos);
    }

    const std::string suffix = uniqueSuffix();
    const std::string secret = "Invite-Reg-Secret-1!";

    // Flag on + missing code -> REQUIRED.
    {
        ScopedInviteOnly pin(true);
        auto resp = registerAccount(
          "qa_inv_req_" + suffix, secret, boundEmail
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_INVITE_CODE_REQUIRED");
    }

    // Flag on + unknown code -> INVALID (and no user row).
    {
        ScopedInviteOnly pin(true);
        auto resp = registerAccount(
          "qa_inv_unk_" + suffix, secret, boundEmail,
          "ffffffffffffffffffffffffffffffff"
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_INVITE_CODE_INVALID");
        auto users = sqlRows("SELECT count(*) FROM users WHERE username = $1",
                             "qa_inv_unk_" + suffix);
        CHECK(scalar(users).value_or(-1) == 0);
    }

    // Bound-address mismatch -> INVALID even though the code is valid.
    {
        ScopedInviteOnly pin(true);
        auto resp = registerAccount(
          "qa_inv_mis_" + suffix, secret, "mismatch_" + suffix + "@qa.example", rawCode
        );
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k400BadRequest));
        Json::Value err;
        REQUIRE(parseJsonBody(resp, err));
        CHECK(err["error"]["code"].asString() == "VALIDATION_INVITE_CODE_INVALID");
    }

    // The pinned gate is scoped to this test only: the admin traffic above
    // ran with the gate off. Now redeem properly.
    {
        ScopedInviteOnly pin(true);
        auto resp = registerAccount("qa_inv_ok_" + suffix, secret, boundEmail, rawCode);
        REQUIRE(resp != nullptr);
        CHECK(statusIs(resp, drogon::k200OK));
        auto users = sqlRows(
          "SELECT count(*) FROM users WHERE username = $1 AND email = $2",
          "qa_inv_ok_" + suffix, boundEmail
        );
        CHECK(scalar(users).value_or(0) == 1);

        // Second redemption -> exhausted -> INVALID, no second account.
        auto resp2 = registerAccount(
          "qa_inv_re_" + suffix, secret, boundEmail, rawCode
        );
        REQUIRE(resp2 != nullptr);
        CHECK(statusIs(resp2, drogon::k400BadRequest));
        Json::Value err2;
        REQUIRE(parseJsonBody(resp2, err2));
        CHECK(err2["error"]["code"].asString() == "VALIDATION_INVITE_CODE_INVALID");
        auto reUsers =
          sqlRows("SELECT count(*) FROM users WHERE username = $1", "qa_inv_re_" + suffix);
        CHECK(scalar(reUsers).value_or(-1) == 0);

        // used_count + last_used_by landed.
        // Attribution is asynchronous; observe it without retrying registration.
        const auto readInvitationState = [invitationId] {
            return sqlRows(
              "SELECT used_count, (last_used_by IS NOT NULL) FROM registration_invitations "
              "WHERE id = $1",
              invitationId
            );
        };
        auto inv = readInvitationState();
        const auto attributionDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (
          inv.has_value() && inv->size() == 1 && (*inv)[0].size() == 2 &&
          (*inv)[0][0] == "1" && (*inv)[0][1] == "f" &&
          std::chrono::steady_clock::now() < attributionDeadline
        )
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            inv = readInvitationState();
        }
        REQUIRE(inv.has_value());
        REQUIRE(inv->size() == 1);
        REQUIRE((*inv)[0].size() == 2);
        CHECK((*inv)[0][0] == "1");
        CHECK((*inv)[0][1] == "t");

        // Revoke; a third redemption is refused.
        auto revoke = sendDelete(
          "/api/admin/registration-invitations/" + std::to_string(invitationId), *token
        );
        REQUIRE(revoke != nullptr);
        CHECK(statusIs(revoke, drogon::k200OK));
        auto revokeAgain = sendDelete(
          "/api/admin/registration-invitations/" + std::to_string(invitationId), *token
        );
        REQUIRE(revokeAgain != nullptr);
        CHECK(statusIs(revokeAgain, drogon::k200OK));

        auto resp3 = registerAccount(
          "qa_inv_rv_" + suffix, secret, boundEmail, rawCode
        );
        REQUIRE(resp3 != nullptr);
        CHECK(statusIs(resp3, drogon::k400BadRequest));
    }

    // Audit rows: created + used + revoked, exactly once each.
    // Bounded poll: audit_logs writes are async fire-and-forget.
    {
        int created = 0;
        int used = 0;
        int revoked = 0;
        std::optional<Rows> audit;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (;;)
        {
            audit = sqlRows(
              "SELECT action, count(*) FROM audit_logs WHERE id > $1 AND "
              "action IN ('registration_invitation_created', 'registration_invitation_used', "
              "'registration_invitation_revoked') AND target_id = $2 GROUP BY action",
              *auditBaseline, std::to_string(invitationId)
            );
            created = 0;
            used = 0;
            revoked = 0;
            if (audit.has_value())
            {
                for (const auto &row : *audit)
                {
                    if (row[0] == ae::kRegistrationInvitationCreated)
                        created = std::stoi(row[1]);
                    if (row[0] == ae::kRegistrationInvitationUsed)
                        used = std::stoi(row[1]);
                    if (row[0] == ae::kRegistrationInvitationRevoked)
                        revoked = std::stoi(row[1]);
                }
            }
            if ((created >= 1 && used >= 1 && revoked >= 1) ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        REQUIRE(audit.has_value());
        CHECK(created == 1);
        CHECK(used == 1);
        CHECK(revoked == 1);
    }

    CHECK(deleteTestUser("qa_inv_ok_" + suffix));
    sqlRows("DELETE FROM registration_invitations WHERE id = $1", invitationId);
    sqlRows(
      "DELETE FROM audit_logs WHERE id > $1 AND action LIKE 'registration_invitation%'",
      *auditBaseline
    );
}

// ---------------------------------------------------------------------------
// 3. Atomicity: N parallel registrations race for one single-use code.
//    Exactly one account is created; every loser answers INVALID; the
//    invitation counts one use. The conditional UPDATE ... RETURNING is the
//    arbiter -- no double consumption is possible.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_AdminRegistrationInvitation_ConcurrentRedemptionIsAtomic)
{
    INVITE_SKIP_GUARD;
    REQUIRE(postgresAvailable());

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    Json::Value createBody;
    createBody["max_uses"] = 1;
    auto resp = sendPostJson("/api/admin/registration-invitations", createBody, *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k201Created));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    const std::string rawCode = body["code"].asString();
    const int32_t invitationId = body["id"].asInt();

    constexpr int kRacers = 6;
    const std::string suffix = uniqueSuffix();
    auto results = std::make_shared<std::vector<std::pair<int, int>>>();
    auto mutex = std::make_shared<std::mutex>();

    {
        ScopedInviteOnly pin(true);
        std::vector<std::thread> racers;
        racers.reserve(kRacers);
        for (int i = 0; i < kRacers; ++i)
        {
            racers.emplace_back([i, suffix, secret = std::string("Race-Secret-1!"), rawCode,
                                 results, mutex]() {
                const std::string username = "qa_inv_race_" + suffix + "_" + std::to_string(i);
                auto resp = registerAccount(
                  username, secret, "race_" + std::to_string(i) + "_" + suffix + "@qa.example",
                  rawCode
                );
                const int status = resp ? static_cast<int>(resp->getStatusCode()) : 0;
                std::lock_guard<std::mutex> lock(*mutex);
                results->emplace_back(status, i);
            });
        }
        for (auto &t : racers)
            t.join();
    }

    REQUIRE(results->size() == static_cast<std::size_t>(kRacers));
    int winners = 0;
    for (const auto &entry : *results)
    {
        if (entry.first == 200)
            ++winners;
        else
            CHECK(entry.first == 400);
    }
    CHECK(winners == 1);

    auto inv = sqlRows(
      "SELECT used_count, max_uses FROM registration_invitations WHERE id = $1", invitationId
    );
    REQUIRE(inv.has_value());
    REQUIRE(inv->size() == 1);
    CHECK((*inv)[0][0] == "1");

    auto accounts = sqlRows(
      "SELECT count(*) FROM users WHERE username LIKE $1", "qa_inv_race_" + suffix + "_%"
    );
    CHECK(scalar(accounts).value_or(-1) == 1);

    // Cleanup: the winner's account + the invitation.
    auto winnerRows =
      sqlRows("SELECT username FROM users WHERE username LIKE $1", "qa_inv_race_" + suffix + "_%");
    if (winnerRows.has_value() && !winnerRows->empty())
        deleteTestUser((*winnerRows)[0][0]);
    sqlRows("DELETE FROM registration_invitations WHERE id = $1", invitationId);
}
