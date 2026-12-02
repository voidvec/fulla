// tests/integration/oidc/OrgConsentRequestNotificationHttpTest.cc
//
// P2-5a (I18): HTTP integration tests for the consent-request e-mail
// notifications (apps/server/src/organization/OrgMemberService.cc +
// EmailTemplateService::broadcast), driven through the
// setEmailServiceForTesting seam (tests/common/FakeEmailService.h).
//   1. Filing notifies the org's OTHER owner/admin members in the
//      requester's locale; the idempotent re-file does not notify again;
//      approve notifies the requester once (the already-approved self-heal
//      does not); each dispatch writes ONE notification_sent audit row.
//   2. Reject notifies the requester with the reason (HTML-escaped in the
//      HTML part); the approval of the later re-file carries no reason.
//   3. Degraded path: a refused transport leaves the filing, the decision
//      and their DB state untouched and writes a notification_failed row.
//   4. Mail-relay bound: the sixth filing by one requester inside the window
//      is filed (200, pending row) but not notified.
//   5. A sole manager filing for their own application has nobody to notify:
//      no mail, no audit row.
//
// Storage: Postgres-only; cases skip cleanly under memory.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/utils/CryptoUtils.h>

#include "../../common/FakeEmailService.h"
#include "HttpTestClient.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using fulla::test::email::FakeEmailService;
using fulla::test::email::ScopedEmailOverride;
using fulla::test::http::fullaTestHttpTimeout;
using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendPostForm;
using fulla::test::http::sendPostJson;
using fulla::test::http::serverReachable;
using fulla::test::http::sharedTestHttpClient;
using fulla::test::http::statusIs;

#define ORGNOTICE_SKIP_GUARD                                     \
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

constexpr std::chrono::milliseconds kQuiet{1000};
constexpr const char *kRedirect = "http://localhost:5174/orgnotice/callback";

std::string uniqueSuffix()
{
    return std::to_string(
      std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch())
        .count());
}

// Throwaway account secret for one run: generated, never a reusable literal.
std::string generateAccountSecret()
{
    return "Qa7!" + ::fulla::drogon::utils::generateSecureToken(12);
}

// One bound-parameter query, every cell as text (NULL -> ""). nullopt means
// the statement failed: a wrong column name must surface as an assertion,
// not as the 0xc0000409 an uncaught DrogonDbException causes.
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
    catch (const ::drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[orgnotice] query failed: " << sql << " -> " << e.base().what();
        return std::nullopt;
    }
}

// Polls until the org has at least `expected` notification audit rows
// (columns: action, outcome, kind, recipients, reason). The audit write is
// itself fire-and-forget and may trail the HTTP response.
Rows waitForNoticeAudit(int32_t orgId, std::size_t expected)
{
    const std::string sql =
      "SELECT action, outcome, details->>'kind', details->>'recipients', "
      "COALESCE(details->>'reason', '') FROM audit_logs "
      "WHERE action IN ($1, $2) AND org_id = $3 ORDER BY id";
    Rows rows;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do
    {
        auto fetched = sqlRows(
          sql,
          std::string(ae::kOrgConsentRequestNotificationSent),
          std::string(ae::kOrgConsentRequestNotificationFailed),
          orgId
        );
        if (fetched)
            rows = std::move(*fetched);
        if (rows.size() >= expected)
            return rows;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } while (std::chrono::steady_clock::now() < deadline);
    return rows;
}

struct Actor
{
    std::string username;
    std::string email;
    std::string secret;
    std::optional<std::string> bearer;
};

// A setup step that does not answer 2xx fails loudly: an opaque "setup
// returned false" costs a whole debugging round-trip (quotas, rate limits
// and leftovers all look the same from the outside).
bool expect2xx(const ::drogon::HttpResponsePtr &resp, const std::string &step)
{
    if (resp && resp->getStatusCode() >= 200 && resp->getStatusCode() < 300)
        return true;
    Json::Value body;
    const bool hasBody = parseJsonBody(resp, body);
    LOG_ERROR << "[orgnotice] setup step failed: " << step << " status="
              << (resp ? std::to_string(resp->getStatusCode()) : std::string("<transport>"))
              << " body="
              << (hasBody ? Json::writeString(Json::StreamWriterBuilder(), body)
                          : std::string("<none>"));
    return false;
}

bool createUser(Actor &a, const std::string &username)
{
    a.username = username;
    a.email = username + "@qa.example";
    a.secret = generateAccountSecret();
    Json::Value body;
    body["username"] = a.username;
    body["password"] = a.secret;
    body["email"] = a.email;
    auto resp = sendPostJson("/api/register", body);
    if (!expect2xx(resp, "register " + a.username))
        return false;
    return sqlRows("UPDATE users SET email_verified = true WHERE username = $1", a.username)
      .has_value();
}

// Console-client bearer for the /api/me setup APIs (the shared recipe).
bool signIn(Actor &a)
{
    const std::string verifier = ::fulla::drogon::utils::generateSecureToken(32);
    const std::string challenge =
      ::fulla::drogon::utils::computeCodeChallenge(verifier, "S256");
    const std::string loginForm =
      "username=" + a.username + "&password=" + a.secret +
      "&client_id=fulla-admin-console"
      "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
      "&scope=openid%20profile&state=orgnotice-bearer"
      "&code_challenge=" + challenge +
      "&code_challenge_method=S256&json=true";
    auto loginResp = sendPostForm("/oauth2/login", loginForm);
    if (!expect2xx(loginResp, "login " + a.username))
        return false;
    Json::Value loginJson;
    if (!parseJsonBody(loginResp, loginJson))
        return false;
    const std::string code = loginJson.get("code", "").asString();
    if (code.empty())
        return false;
    const std::string tokenForm =
      "grant_type=authorization_code&code=" + code +
      "&redirect_uri=http%3A%2F%2F127.0.0.1%3A5174%2Fadmin%2Fcallback"
      "&client_id=fulla-admin-console&client_secret=&code_verifier=" + verifier;
    auto tokenResp = sendPostForm("/oauth2/token", tokenForm);
    if (!expect2xx(tokenResp, "token exchange " + a.username))
        return false;
    Json::Value tokenJson;
    if (!parseJsonBody(tokenResp, tokenJson))
        return false;
    const std::string access = tokenJson.get("access_token", "").asString();
    if (access.empty())
        return false;
    a.bearer = access;
    return true;
}

bool inviteAndAccept(
  const std::string &orgSlug,
  const Actor &inviter,
  const Actor &invitee,
  const char *role
)
{
    Json::Value invite;
    invite["email"] = invitee.email;
    invite["role"] = role;
    auto created =
      sendPostJson("/api/me/organizations/" + orgSlug + "/invitations", invite, *inviter.bearer);
    if (!expect2xx(created, "invite " + invitee.email + " as " + role))
        return false;
    Json::Value createdBody;
    if (!parseJsonBody(created, createdBody))
        return false;
    Json::Value accept;
    accept["token"] = createdBody["token"].asString();
    auto accepted =
      sendPostJson("/api/me/org-invitations/accept", accept, *invitee.bearer);
    return expect2xx(accepted, "accept invitation " + invitee.email);
}

std::string createPersonalApp(const Actor &owner, const std::string &name)
{
    Json::Value app;
    app["name"] = name;
    app["client_type"] = "CONFIDENTIAL";
    Json::Value uris(Json::arrayValue);
    uris.append(kRedirect);
    app["redirect_uris"] = uris;
    Json::Value scopes(Json::arrayValue);
    scopes.append("openid");
    scopes.append("profile");
    scopes.append("org");
    app["scopes"] = scopes;
    auto r = sendPostJson("/api/me/applications", app, *owner.bearer);
    Json::Value b;
    if (!expect2xx(r, "create application " + name + " by " + owner.username) ||
        !parseJsonBody(r, b))
        return "";
    return b["client_id"].asString();
}

// JSON POST with an explicit Accept-Language (HttpTestClient has no header
// variant); an empty `acceptLanguage` sends none.
::drogon::HttpResponsePtr postJsonWithLanguage(
  const std::string &path,
  const Json::Value &json,
  const std::string &bearer,
  const std::string &acceptLanguage
)
{
    try
    {
        auto client = sharedTestHttpClient();
        auto req = ::drogon::HttpRequest::newHttpRequest();
        req->setMethod(::drogon::Post);
        req->setPath(path);
        req->setContentTypeCode(::drogon::CT_APPLICATION_JSON);
        req->setBody(Json::writeString(Json::StreamWriterBuilder(), json));
        req->addHeader("Authorization", "Bearer " + bearer);
        if (!acceptLanguage.empty())
            req->addHeader("Accept-Language", acceptLanguage);
        auto [result, resp] =
          fulla::test::http::sendWithRetry(client, req, fullaTestHttpTimeout());
        if (result != ::drogon::ReqResult::Ok || resp == nullptr)
            return nullptr;
        return resp;
    }
    catch (const std::exception &)
    {
        return nullptr;
    }
}

struct FiledRequest
{
    ::drogon::HttpResponsePtr resp;
    Json::Int64 id = 0;
};

FiledRequest fileRequest(
  const Actor &requester,
  const std::string &orgSlug,
  const std::string &clientId,
  const std::string &acceptLanguage = ""
)
{
    FiledRequest out;
    Json::Value body;
    body["client_id"] = clientId;
    out.resp = postJsonWithLanguage(
      "/api/me/organizations/" + orgSlug + "/consent-requests", body, *requester.bearer,
      acceptLanguage
    );
    Json::Value parsed;
    if (parseJsonBody(out.resp, parsed))
        out.id = parsed["id"].asInt64();
    return out;
}

::drogon::HttpResponsePtr decide(
  const Actor &manager,
  const std::string &orgSlug,
  Json::Int64 requestId,
  const char *action,
  const std::string &reason = ""
)
{
    Json::Value body(Json::objectValue);
    if (!reason.empty())
        body["reason"] = reason;
    return sendPostJson(
      "/api/me/organizations/" + orgSlug + "/consent-requests/" + std::to_string(requestId) + "/" +
        action,
      body,
      *manager.bearer
    );
}

// The id column is INTEGER: bind an int32_t (a 64-bit parameter makes PG
// reject `integer = bigint`, which would read as "<missing>").
std::string requestStatus(int32_t requestId)
{
    auto rows = sqlRows("SELECT status FROM organization_consent_requests WHERE id = $1", requestId);
    if (!rows || rows->empty())
        return "<missing>";
    return (*rows)[0][0];
}

// The org row's integer key (bound as an INTEGER everywhere it is used).
std::optional<int32_t> orgIdOf(const std::string &slug)
{
    auto rows = sqlRows("SELECT id FROM organizations WHERE slug = $1", slug);
    if (!rows || rows->empty() || (*rows)[0][0].empty())
        return std::nullopt;
    return static_cast<int32_t>(std::stoi((*rows)[0][0]));
}

// Removes what a case created (users last: membership / invitation rows go
// with them). The org row itself stays behind as a timestamp-unique row,
// same as OrgConsentRequestHttpTest.
void cleanup(
  const std::string &slug,
  const std::vector<std::string> &appIds,
  const std::vector<std::string> &usernames
)
{
    const auto orgId = orgIdOf(slug);
    if (orgId)
    {
        sqlRows("DELETE FROM organization_consent_requests WHERE organization_id = $1", *orgId);
        sqlRows("DELETE FROM organization_consents WHERE organization_id = $1", *orgId);
        sqlRows(
          "DELETE FROM audit_logs WHERE action IN ($1, $2) AND org_id = $3",
          std::string(ae::kOrgConsentRequestNotificationSent),
          std::string(ae::kOrgConsentRequestNotificationFailed),
          *orgId
        );
    }
    for (const auto &clientId : appIds)
    {
        sqlRows("DELETE FROM oauth2_client_owners WHERE client_id = $1", clientId);
        sqlRows("DELETE FROM oauth2_client_scopes WHERE client_id = $1", clientId);
        sqlRows("DELETE FROM oauth2_clients WHERE client_id = $1", clientId);
    }
    for (const auto &username : usernames)
        sqlRows("DELETE FROM users WHERE username = $1", username);
}

bool contains(const std::string &haystack, const std::string &needle)
{
    return haystack.find(needle) != std::string::npos;
}

// Everything every case needs before the spy goes in: four users, the org,
// the memberships, and `appCount` personal applications (creators rotate).
struct Scenario
{
    std::string suffix;
    std::string slug;
    std::string orgName;
    Actor owner;
    Actor admin;
    Actor member;
    Actor plain;
    std::vector<std::string> appIds;

    bool setup(std::size_t appCount)
    {
        suffix = uniqueSuffix();
        slug = "qa-orgnotice-" + suffix;
        // The org name is free text: the markup must come out escaped.
        orgName = "QA OrgNotice \"<&>\" " + suffix;
        if (!createUser(owner, "qa_ns_a_" + suffix) || !signIn(owner))
            return false;
        if (!createUser(admin, "qa_ns_d_" + suffix) || !signIn(admin))
            return false;
        if (!createUser(member, "qa_ns_b_" + suffix) || !signIn(member))
            return false;
        if (!createUser(plain, "qa_ns_e_" + suffix) || !signIn(plain))
            return false;

        Json::Value orgBody;
        orgBody["slug"] = slug;
        orgBody["name"] = orgName;
        auto org = sendPostJson("/api/me/organizations", orgBody, *owner.bearer);
        if (!expect2xx(org, "create organization " + slug))
            return false;
        if (!inviteAndAccept(slug, owner, admin, "admin"))
            return false;
        if (!inviteAndAccept(slug, owner, member, "member"))
            return false;
        if (!inviteAndAccept(slug, owner, plain, "member"))
            return false;
        // open_platform.max_apps_per_user is 5 in the dev config: spread the
        // applications over the actors so a case can file for more than five
        // distinct clients.
        const std::vector<Actor *> creators = {&owner, &admin, &member, &plain};
        for (std::size_t i = 0; i < appCount; ++i)
        {
            const std::string clientId = createPersonalApp(
              *creators[i % creators.size()],
              "QA Notice App " + std::to_string(i) + " " + suffix
            );
            if (clientId.empty())
                return false;
            appIds.push_back(clientId);
        }
        return true;
    }

    std::vector<std::string> usernames() const
    {
        return {owner.username, admin.username, member.username, plain.username};
    }

    // 0 when the org row cannot be found: every audit query then comes back
    // empty and the case fails on its own assertions.
    int32_t orgId() const
    {
        return orgIdOf(slug).value_or(0);
    }

    void teardown()
    {
        cleanup(slug, appIds, usernames());
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// 1. The full circle: filed -> other managers (requester locale), re-file ->
// silent, approve -> requester once, self-heal approve -> silent. One
// notification_sent row per dispatch.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_OrgConsentRequest_Notification_FiledNotifiesManagersAndApproveNotifiesRequester)
{
    ORGNOTICE_SKIP_GUARD;

    Scenario s;
    REQUIRE(s.setup(1));
    const std::string &appId = s.appIds[0];

    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    ScopedEmailOverride emailOverride(fake);

    // --- filed (requester speaks zh-CN) ------------------------------------
    auto filed = fileRequest(s.member, s.slug, appId, "zh-CN");
    REQUIRE(filed.resp != nullptr);
    CHECK(statusIs(filed.resp, ::drogon::k200OK));
    REQUIRE(filed.id > 0);

    auto sent = fake->waitForCount(2);
    REQUIRE(sent.size() == 2);
    // Recipients = the OTHER owner/admin members, membership order; never
    // the requester nor a plain member.
    CHECK(sent[0].to == s.owner.email);
    CHECK(sent[1].to == s.admin.email);
    CHECK(sent[0].subject == sent[1].subject);
    CHECK(sent[0].bodyHtml == sent[1].bodyHtml);
    CHECK(sent[0].subject == "组织授权申请待审批");
    // Template variables landed, nothing is left to fill, the free-text org
    // name is escaped in HTML (and verbatim in text), and the approval-class
    // mail carries no link (roadmap D8).
    CHECK(contains(sent[0].bodyHtml, "<strong>QA OrgNotice &quot;&lt;&amp;&gt;&quot; " + s.suffix + "</strong>"));
    CHECK(contains(sent[0].bodyHtml, "<code>" + appId + "</code>"));
    CHECK(contains(sent[0].bodyHtml, s.member.username));
    CHECK(!contains(sent[0].bodyHtml, "{{"));
    CHECK(!contains(sent[0].bodyHtml, "href"));
    CHECK(!contains(sent[0].bodyHtml, "<\"<&>\" "));
    CHECK(contains(sent[0].bodyText, s.orgName));
    CHECK(contains(sent[0].bodyText, appId));
    CHECK(!contains(sent[0].bodyText, "{{"));

    // --- idempotent re-file: no second notification -------------------------
    auto refiled = fileRequest(s.member, s.slug, appId, "zh-CN");
    REQUIRE(refiled.resp != nullptr);
    CHECK(statusIs(refiled.resp, ::drogon::k200OK));
    CHECK(refiled.id == filed.id);
    CHECK(fake->waitForCount(2, kQuiet).size() == 2);

    // --- approve: the requester is notified once -----------------------------
    auto approved = decide(s.owner, s.slug, filed.id, "approve");
    REQUIRE(approved != nullptr);
    CHECK(statusIs(approved, ::drogon::k200OK));
    CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "approved");

    sent = fake->waitForCount(3);
    REQUIRE(sent.size() == 3);
    CHECK(sent[2].to == s.member.email);
    CHECK(sent[2].subject == "Your Organization Consent Request Was Decided");
    CHECK(contains(sent[2].bodyHtml, "<strong>approved</strong>"));
    CHECK(contains(sent[2].bodyHtml, "<code>" + appId + "</code>"));
    CHECK(!contains(sent[2].bodyHtml, "{{"));
    CHECK(!contains(sent[2].bodyHtml, "href"));
    CHECK(!contains(sent[2].bodyText, "Reason:"));

    // --- already-approved self-heal: no second decision notification --------
    auto selfHealed = decide(s.owner, s.slug, filed.id, "approve");
    REQUIRE(selfHealed != nullptr);
    CHECK(statusIs(selfHealed, ::drogon::k200OK));
    CHECK(fake->waitForCount(3, kQuiet).size() == 3);

    // --- audit: one notification_sent row per dispatch ----------------------
    auto audit = waitForNoticeAudit(s.orgId(), 2);
    REQUIRE(audit.size() == 2);
    CHECK(audit[0][0] == ae::kOrgConsentRequestNotificationSent);
    CHECK(audit[0][1] == "success");
    CHECK(audit[0][2] == "filed");
    CHECK(audit[0][3] == "2");
    CHECK(audit[1][0] == ae::kOrgConsentRequestNotificationSent);
    CHECK(audit[1][1] == "success");
    CHECK(audit[1][2] == "decided");
    CHECK(audit[1][3] == "1");

    s.teardown();
}

// ---------------------------------------------------------------------------
// 2. Reject: the requester gets the decision plus the manager's reason,
// escaped in HTML and verbatim in text. The approval of the re-file that
// follows carries no reason line.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_OrgConsentRequest_Notification_RejectNotifiesRequesterWithEscapedReason)
{
    ORGNOTICE_SKIP_GUARD;

    Scenario s;
    REQUIRE(s.setup(1));
    const std::string &appId = s.appIds[0];
    const std::string reason = "<b>not an owner</b> & \"apply again\"";

    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    ScopedEmailOverride emailOverride(fake);

    auto filed = fileRequest(s.member, s.slug, appId);
    REQUIRE(statusIs(filed.resp, ::drogon::k200OK));
    REQUIRE(filed.id > 0);
    REQUIRE(fake->waitForCount(2).size() == 2);

    auto rejected = decide(s.admin, s.slug, filed.id, "reject", reason);
    REQUIRE(rejected != nullptr);
    CHECK(statusIs(rejected, ::drogon::k200OK));
    CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "rejected");

    auto sent = fake->waitForCount(3);
    REQUIRE(sent.size() == 3);
    CHECK(sent[2].to == s.member.email);
    CHECK(contains(sent[2].bodyHtml, "<strong>rejected</strong>"));
    CHECK(contains(sent[2].bodyHtml, "Reason: &lt;b&gt;not an owner&lt;/b&gt; &amp; &quot;apply again&quot;"));
    CHECK(!contains(sent[2].bodyHtml, "<b>not an owner</b>"));
    CHECK(contains(sent[2].bodyText, "Reason: " + reason));
    CHECK(!contains(sent[2].bodyText, "{{"));

    // A rejected (org, client) pair may be filed again. The re-file is a NEW
    // pending request, so the managers are notified again (mails 4+5);
    // approving it must NOT echo the earlier reason.
    auto refiled = fileRequest(s.member, s.slug, appId);
    REQUIRE(statusIs(refiled.resp, ::drogon::k200OK));
    REQUIRE(refiled.id > 0);
    CHECK(refiled.id != filed.id);
    CHECK(fake->waitForCount(5).size() == 5);

    auto approved = decide(s.admin, s.slug, refiled.id, "approve");
    REQUIRE(approved != nullptr);
    CHECK(statusIs(approved, ::drogon::k200OK));

    sent = fake->waitForCount(6);
    REQUIRE(sent.size() == 6);
    CHECK(sent[5].to == s.member.email);
    CHECK(contains(sent[5].bodyHtml, "<strong>approved</strong>"));
    CHECK(!contains(sent[5].bodyHtml, "not an owner"));
    CHECK(!contains(sent[5].bodyText, "Reason:"));

    s.teardown();
}

// ---------------------------------------------------------------------------
// 3. Degraded path: every send is refused. Filing and decision still answer
// 200 and leave the expected DB state; each failed dispatch writes one
// notification_failed row naming the cause.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_OrgConsentRequest_Notification_RefusedDeliveryLeavesOutcomeIntact)
{
    ORGNOTICE_SKIP_GUARD;

    Scenario s;
    REQUIRE(s.setup(1));
    const std::string &appId = s.appIds[0];

    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Fail);
    ScopedEmailOverride emailOverride(fake);

    auto filed = fileRequest(s.member, s.slug, appId);
    REQUIRE(filed.resp != nullptr);
    CHECK(statusIs(filed.resp, ::drogon::k200OK));
    REQUIRE(filed.id > 0);
    CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "pending");
    // Attempted for both managers, accepted by neither.
    CHECK(fake->waitForCount(2).size() == 2);

    auto approved = decide(s.owner, s.slug, filed.id, "approve");
    REQUIRE(approved != nullptr);
    CHECK(statusIs(approved, ::drogon::k200OK));
    CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "approved");
    CHECK(fake->waitForCount(3).size() == 3);

    auto audit = waitForNoticeAudit(s.orgId(), 2);
    REQUIRE(audit.size() == 2);
    CHECK(audit[0][0] == ae::kOrgConsentRequestNotificationFailed);
    CHECK(audit[0][1] == "failure");
    CHECK(audit[0][2] == "filed");
    CHECK(audit[0][3] == "2");
    CHECK(audit[0][4] == "delivery_failed");
    CHECK(audit[1][0] == ae::kOrgConsentRequestNotificationFailed);
    CHECK(audit[1][2] == "decided");
    CHECK(audit[1][3] == "1");
    CHECK(audit[1][4] == "delivery_failed");

    s.teardown();
}

// ---------------------------------------------------------------------------
// 4. Mail-relay bound: one requester, six applications, six filings inside
// the window. All six are filed; only the first five notify the managers;
// the sixth is audited as skipped with the budget in the reason.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_OrgConsentRequest_Notification_FiledNoticeStopsAtRequesterBudget)
{
    ORGNOTICE_SKIP_GUARD;

    Scenario s;
    REQUIRE(s.setup(6));

    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    ScopedEmailOverride emailOverride(fake);

    for (const auto &clientId : s.appIds)
    {
        auto filed = fileRequest(s.member, s.slug, clientId);
        REQUIRE(filed.resp != nullptr);
        CHECK(statusIs(filed.resp, ::drogon::k200OK));
        CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "pending");
    }

    // 5 notified filings x 2 managers.
    CHECK(fake->waitForCount(10).size() == 10);
    CHECK(fake->waitForCount(10, kQuiet).size() == 10);

    auto audit = waitForNoticeAudit(s.orgId(), 6);
    REQUIRE(audit.size() == 6);
    std::size_t sentRows = 0;
    std::size_t skippedRows = 0;
    for (const auto &row : audit)
    {
        if (row[0] == ae::kOrgConsentRequestNotificationSent)
        {
            ++sentRows;
            CHECK(row[2] == "filed");
            CHECK(row[3] == "2");
            continue;
        }
        ++skippedRows;
        CHECK(row[0] == ae::kOrgConsentRequestNotificationFailed);
        CHECK(row[1] == "failure");
        CHECK(row[2] == "filed");
        CHECK(row[3] == "0");
        CHECK(row[4] == "requester_budget_exceeded:6");
    }
    CHECK(sentRows == 5);
    CHECK(skippedRows == 1);

    s.teardown();
}

// ---------------------------------------------------------------------------
// 5. A sole manager filing for their own application: nobody else to notify.
// No mail, no audit row, and the filing itself is unaffected.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P2_OrgConsentRequest_Notification_SoleManagerFilingSendsNothing)
{
    ORGNOTICE_SKIP_GUARD;

    Scenario s;
    REQUIRE(s.setup(1));

    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    ScopedEmailOverride emailOverride(fake);

    // The owner is the only manager; the requester is excluded by design.
    // Drop the admin so the org really has a single manager.
    {
        auto adminRows = sqlRows("SELECT id FROM users WHERE username = $1", s.admin.username);
        REQUIRE(adminRows.has_value());
        REQUIRE(!adminRows->empty());
        const int32_t adminId = static_cast<int32_t>(std::stoi((*adminRows)[0][0]));
        REQUIRE(sqlRows(
                  "DELETE FROM organization_members WHERE organization_id = $1 AND user_id = $2",
                  s.orgId(),
                  adminId)
                  .has_value());
    }

    auto filed = fileRequest(s.owner, s.slug, s.appIds[0]);
    REQUIRE(filed.resp != nullptr);
    CHECK(statusIs(filed.resp, ::drogon::k200OK));
    REQUIRE(filed.id > 0);
    CHECK(requestStatus(static_cast<int32_t>(filed.id)) == "pending");

    CHECK(fake->waitForCount(1, kQuiet).empty());
    CHECK(waitForNoticeAudit(s.orgId(), 0).empty());

    s.teardown();
}
