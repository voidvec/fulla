#include <drogon/drogon.h>
#include <drogon/drogon_test.h>

#include "HttpTestClient.h"

#include <chrono>
#include <cstdint>
#include <string>

DROGON_TEST(Integration_P1_Cleanup_ArchiveExpiredTokensAndInvitations)
{
    if (!fulla::test::http::postgresAvailable())
    {
        CHECK(true);
        return;
    }

    auto db = drogon::app().getDbClient();
    REQUIRE(db != nullptr);

    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();
    const auto suffix = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()
    );
    const int64_t fortyDaysAgo = now - 40LL * 24LL * 3600LL;
    const int64_t oneHourAgo = now - 3600LL;
    const int64_t oneHourLater = now + 3600LL;

    // #597: Verify archive_expired_tokens(30) works against the real schema
    // (issued_at column, no created_at/last_used_at) and moves aged rows into
    // oauth2_access_tokens_archive.
    const std::string clientId = "cleanup_client_" + suffix;
    const std::string oldToken = "cleanup_old_at_" + suffix;
    const std::string recentToken = "cleanup_recent_at_" + suffix;

    try
    {
        db->execSqlSync(
          "INSERT INTO oauth2_clients (client_id, client_type, client_secret, salt, name, redirect_uris) "
          "VALUES ($1, 'PUBLIC', '', 'dummy_salt', $2, $3)",
          clientId,
          "Cleanup Test Client",
          "http://localhost/cb"
        );
        db->execSqlSync(
          "INSERT INTO oauth2_access_tokens "
          "(token, client_id, user_id, scope, expires_at, revoked, issued_at) "
          "VALUES ($1, $2, 'cleanup_user', 'openid', $3, false, $4)",
          oldToken,
          clientId,
          fortyDaysAgo,
          fortyDaysAgo - 3600
        );
        db->execSqlSync(
          "INSERT INTO oauth2_access_tokens "
          "(token, client_id, user_id, scope, expires_at, revoked, issued_at) "
          "VALUES ($1, $2, 'cleanup_user', 'openid', $3, false, $4)",
          recentToken,
          clientId,
          oneHourAgo,
          oneHourAgo - 3600
        );

        auto res = db->execSqlSync("SELECT archive_expired_tokens(30)");
        REQUIRE(!res.empty());
        CHECK(res[0][0].as<int>() >= 1);

        auto archived = db->execSqlSync(
          "SELECT COUNT(*) FROM oauth2_access_tokens_archive WHERE token = $1", oldToken
        );
        CHECK(archived[0][0].as<int64_t>() == 1);

        auto remainingOld =
          db->execSqlSync("SELECT COUNT(*) FROM oauth2_access_tokens WHERE token = $1", oldToken);
        CHECK(remainingOld[0][0].as<int64_t>() == 0);

        auto remainingRecent = db->execSqlSync(
          "SELECT COUNT(*) FROM oauth2_access_tokens WHERE token = $1", recentToken
        );
        CHECK(remainingRecent[0][0].as<int64_t>() == 1);
    }
    catch (const std::exception &e)
    {
        CHECK(std::string("archive_expired_tokens failed: ") + e.what() == "");
    }

    // #598: Verify organization_invitations and registration_invitations purge SQL
    // matches V034/V048 schemas (accepted_at IS NULL, TIMESTAMPTZ via to_timestamp).
    int32_t userId = 0;
    int32_t orgId = 0;
    const std::string expiredOrgTok = "org_inv_exp_" + suffix;
    const std::string activeOrgTok = "org_inv_act_" + suffix;
    const std::string acceptedOrgTok = "org_inv_acc_" + suffix;
    const std::string expiredRegHash = "reg_inv_exp_" + suffix;
    const std::string activeRegHash = "reg_inv_act_" + suffix;

    try
    {
        auto u = db->execSqlSync(
          "INSERT INTO users (username, email, password_hash, salt) "
          "VALUES ($1, $2, 'dummy', 'dummy') RETURNING id",
          "cleanup_u_" + suffix,
          "cleanup_" + suffix + "@example.com"
        );
        userId = u[0][0].as<int32_t>();

        auto o = db->execSqlSync(
          "INSERT INTO organizations (slug, name) "
          "VALUES ($1, $2) RETURNING id",
          "cleanup-org-" + suffix,
          "Cleanup Org"
        );
        orgId = o[0][0].as<int32_t>();

        db->execSqlSync(
          "INSERT INTO organization_invitations "
          "(organization_id, email, role, token, invited_by, expires_at, accepted_at) "
          "VALUES ($1, $2, 'member', $3, $4, to_timestamp($5::bigint), NULL)",
          orgId,
          "exp_" + suffix + "@example.com",
          expiredOrgTok,
          userId,
          oneHourAgo
        );
        db->execSqlSync(
          "INSERT INTO organization_invitations "
          "(organization_id, email, role, token, invited_by, expires_at, accepted_at) "
          "VALUES ($1, $2, 'member', $3, $4, to_timestamp($5::bigint), NULL)",
          orgId,
          "act_" + suffix + "@example.com",
          activeOrgTok,
          userId,
          oneHourLater
        );
        db->execSqlSync(
          "INSERT INTO organization_invitations "
          "(organization_id, email, role, token, invited_by, expires_at, accepted_at) "
          "VALUES ($1, $2, 'member', $3, $4, to_timestamp($5::bigint), to_timestamp($6::bigint))",
          orgId,
          "acc_" + suffix + "@example.com",
          acceptedOrgTok,
          userId,
          oneHourAgo,
          oneHourAgo - 60
        );

        db->execSqlSync(
          "DELETE FROM organization_invitations "
          "WHERE accepted_at IS NULL AND expires_at < to_timestamp($1::bigint)",
          now
        );

        auto orgCountExp = db->execSqlSync(
          "SELECT COUNT(*) FROM organization_invitations WHERE token = $1", expiredOrgTok
        );
        auto orgCountAct = db->execSqlSync(
          "SELECT COUNT(*) FROM organization_invitations WHERE token = $1", activeOrgTok
        );
        auto orgCountAcc = db->execSqlSync(
          "SELECT COUNT(*) FROM organization_invitations WHERE token = $1", acceptedOrgTok
        );
        CHECK(orgCountExp[0][0].as<int64_t>() == 0);
        CHECK(orgCountAct[0][0].as<int64_t>() == 1);
        CHECK(orgCountAcc[0][0].as<int64_t>() == 1);

        db->execSqlSync(
          "INSERT INTO registration_invitations (code_hash, created_by, expires_at) "
          "VALUES ($1, $2, to_timestamp($3::bigint))",
          expiredRegHash,
          userId,
          oneHourAgo
        );
        db->execSqlSync(
          "INSERT INTO registration_invitations (code_hash, created_by, expires_at) "
          "VALUES ($1, $2, to_timestamp($3::bigint))",
          activeRegHash,
          userId,
          oneHourLater
        );

        db->execSqlSync(
          "DELETE FROM registration_invitations "
          "WHERE expires_at IS NOT NULL AND expires_at < to_timestamp($1::bigint)",
          now
        );

        auto regCountExp = db->execSqlSync(
          "SELECT COUNT(*) FROM registration_invitations WHERE code_hash = $1", expiredRegHash
        );
        auto regCountAct = db->execSqlSync(
          "SELECT COUNT(*) FROM registration_invitations WHERE code_hash = $1", activeRegHash
        );
        CHECK(regCountExp[0][0].as<int64_t>() == 0);
        CHECK(regCountAct[0][0].as<int64_t>() == 1);
    }
    catch (const std::exception &e)
    {
        CHECK(std::string("invitation cleanup failed: ") + e.what() == "");
    }

    // Best-effort cleanup of test fixtures.
    try
    {
        db->execSqlSync("DELETE FROM registration_invitations WHERE code_hash IN ($1, $2)",
                        expiredRegHash,
                        activeRegHash);
        db->execSqlSync("DELETE FROM organization_invitations WHERE organization_id = $1", orgId);
        if (orgId > 0)
            db->execSqlSync("DELETE FROM organizations WHERE id = $1", orgId);
        if (userId > 0)
            db->execSqlSync("DELETE FROM users WHERE id = $1", userId);
        db->execSqlSync("DELETE FROM oauth2_access_tokens_archive WHERE token IN ($1, $2)",
                        oldToken,
                        recentToken);
        db->execSqlSync("DELETE FROM oauth2_access_tokens WHERE token IN ($1, $2)",
                        oldToken,
                        recentToken);
        db->execSqlSync("DELETE FROM oauth2_clients WHERE client_id = $1", clientId);
    }
    catch (...)
    {
    }
}
