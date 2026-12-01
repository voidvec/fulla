// tests/unit/services/EmailTemplateServiceTest.cc
//
// P1-2 (#278): unit tests for the email-template engine's pure helpers —
// {{var}} substitution with HTML escaping, the save-time content policy,
// and Accept-Language locale resolution. The DB fallback chain and the
// HTTP admin surface are covered by AdminEmailTemplateApiHttpTest
// (integration, Postgres-gated).
//
// P2-5a (I18): the built-in consent-request templates (approval-class: no
// branding, no link variable) and broadcast() -- render once, deliver to N
// addresses, report exactly once, whatever the transport does.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <fulla/drogon/services/EmailTemplateService.h>
#include <fulla/drogon/utils/EmailService.h>

#include "../../common/FakeEmailService.h"

#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using fulla::drogon::services::EmailTemplateService;
using fulla::test::email::FakeEmailService;

namespace
{
std::map<std::string, std::string> vars(std::initializer_list<std::pair<std::string, std::string>> init)
{
    std::map<std::string, std::string> m;
    for (const auto &p : init)
        m.emplace(p.first, p.second);
    return m;
}

constexpr std::chrono::seconds kBroadcastDeadline{5};

struct BroadcastOutcome
{
    bool allDelivered = false;
    int reports = 0;  // completions observed, including the first
};

// Drives broadcast() and waits for its completion. render() may answer
// synchronously (memory mode) or from an IO-loop callback (DB mode), so the
// test never assumes either. A short grace period after the first report
// lets a wrongful second one show up in `reports`.
BroadcastOutcome broadcastAndWait(
  const std::string &key,
  const std::string &locale,
  const std::vector<std::string> &tos,
  const std::map<std::string, std::string> &v,
  bool throwingCallback = false
)
{
    auto first = std::make_shared<std::promise<bool>>();
    auto reports = std::make_shared<std::atomic<int>>(0);
    auto future = first->get_future();
    EmailTemplateService::broadcast(
      key,
      locale,
      tos,
      v,
      [first, reports, throwingCallback](bool allDelivered) {
          if (reports->fetch_add(1) == 0)
              first->set_value(allDelivered);
          if (throwingCallback)
              throw std::runtime_error("delivery callback blew up");
      });
    BroadcastOutcome out;
    if (future.wait_for(kBroadcastDeadline) != std::future_status::ready)
        return out;  // never reported: reports stays 0
    out.allDelivered = future.get();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    out.reports = reports->load();
    return out;
}
}  // namespace

// ---------------------------------------------------------------------------
// htmlEscape
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P1_EmailTemplate_HtmlEscape_EscapesAllSpecials)
{
    CHECK(
      EmailTemplateService::htmlEscape(R"(<a href="x" class='y'>&</a>)") ==
      R"(&lt;a href=&quot;x&quot; class=&#39;y&#39;&gt;&amp;&lt;/a&gt;)");
}

// ---------------------------------------------------------------------------
// renderTemplateString
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P1_EmailTemplate_Render_SubstitutesAndEscapesInHtml)
{
    auto v = vars({{"org_name", R"("Acme" <& Friends>)"}});
    std::string out =
      EmailTemplateService::renderTemplateString("<p>{{org_name}}</p>", v, true);
    CHECK(out == "<p>&quot;Acme&quot; &lt;&amp; Friends&gt;</p>");
}

DROGON_TEST(Unit_P1_EmailTemplate_Render_PlainTextKeepsRawValues)
{
    auto v = vars({{"link", "https://example.com/verify?token=a&b=c"}});
    std::string out = EmailTemplateService::renderTemplateString("Click: {{link}}", v, false);
    CHECK(out == "Click: https://example.com/verify?token=a&b=c");
}

DROGON_TEST(Unit_P1_EmailTemplate_Render_UnknownPlaceholderKeptVerbatim)
{
    auto v = vars({{"known", "value"}});
    std::string out = EmailTemplateService::renderTemplateString("{{known}} {{typo}}", v, false);
    CHECK(out == "value {{typo}}");
}

DROGON_TEST(Unit_P1_EmailTemplate_Render_UnbalancedBracesLeftAlone)
{
    auto v = vars({{"a", "x"}});
    // An opener without a closing "{{" pair is literal text.
    CHECK(EmailTemplateService::renderTemplateString("{{a} } {{ ", v, false) == "{{a} } {{ ");
}

DROGON_TEST(Unit_P1_EmailTemplate_Render_NoVarsReturnsTemplate)
{
    std::string tpl = "plain body with {{nothing}} to fill";
    CHECK(EmailTemplateService::renderTemplateString(tpl, {}, true) == tpl);
}

// ---------------------------------------------------------------------------
// validateTemplateContentWith — tag / scheme blacklist
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P1_EmailTemplate_Policy_RejectsScriptTag)
{
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "Subject", "<p>hi</p><script>alert(1)</script>", "hi", {})
            .empty());
}

DROGON_TEST(Unit_P1_EmailTemplate_Policy_RejectsIframeFormObjectEmbedBase)
{
    for (const char *bad :
         {"<iframe src=\"https://x\"></iframe>",
          "<form action=\"/phish\"><input></form>",
          "<object data=\"https://x\"></object>",
          "<embed src=\"https://x\">",
          "<base href=\"https://evil.example/\">"})
    {
        CHECK(!EmailTemplateService::validateTemplateContentWith("Subject", bad, "hi", {}).empty());
    }
}

DROGON_TEST(Unit_P1_EmailTemplate_Policy_CaseInsensitiveTagDetection)
{
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "Subject", "<ScRiPt>alert(1)</sCrIpT>", "hi", {})
            .empty());
}

DROGON_TEST(Unit_P1_EmailTemplate_Policy_RejectsDangerousSchemes)
{
    for (const char *bad :
         {"<a href=\"javascript:alert(1)\">x</a>",
          "<a href=\"data:text/html;base64,x\">x</a>",
          "<a href=\"vbscript:msg\">x</a>"})
    {
        CHECK(!EmailTemplateService::validateTemplateContentWith("Subject", bad, "hi", {}).empty());
    }
    // Also scanned in subject and plain-text part (defense in depth).
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "hello <script>", "<p>ok</p>", "hi", {})
            .empty());
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "hello", "<p>ok</p>", "see javascript:void(0)", {})
            .empty());
}

// ---------------------------------------------------------------------------
// validateTemplateContentWith — outbound href allowlist
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P1_EmailTemplate_Policy_HrefDomainAllowlist)
{
    const std::vector<std::string> allow = {"portal.example.com", "docs.example.org"};

    // Allowed: exact host and subdomain, http or https.
    CHECK(EmailTemplateService::validateTemplateContentWith(
            "S", "<a href=\"https://portal.example.com/x\">x</a>", "t", allow)
            .empty());
    CHECK(EmailTemplateService::validateTemplateContentWith(
            "S", "<a href=\"http://www.portal.example.com/\">x</a>", "t", allow)
            .empty());
    // Variable placeholder links are engine-supplied — skipped.
    CHECK(EmailTemplateService::validateTemplateContentWith(
            "S", "<a href=\"{{verify_link}}\">x</a>", "t", allow)
            .empty());
    // Anchors / relative / mailto are not outbound.
    CHECK(EmailTemplateService::validateTemplateContentWith(
            "S", "<a href=\"#top\">x</a> <a href=\"/path\">x</a> <a href=\"mailto:a@b.c\">x</a>",
            "t", allow)
            .empty());

    // Rejected: foreign domain, unlisted domain, port smuggling, userinfo
    // smuggling, and any absolute link with an EMPTY allowlist.
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=\"https://evil.example.com/\">x</a>", "t", allow)
            .empty());
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=\"https://portal.example.com.evil.io/\">x</a>", "t", allow)
            .empty());
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=\"https://evil.example@portal.example.com/\">x</a>", "t", allow)
            .empty());
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=\"https://portal.example.com/\">x</a>", "t", {})
            .empty());
    // Unknown non-variable scheme (e.g. ftp) is rejected outright.
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=\"ftp://portal.example.com/f\">x</a>", "t", allow)
            .empty());
}

DROGON_TEST(Unit_P1_EmailTemplate_Policy_HrefAttributeDetectionNotFooledByPrefix)
{
    // "xhref=" is not an href attribute — not treated as a link (and not a
    // bypass either: a real href= still follows in the same value).
    CHECK(EmailTemplateService::validateTemplateContentWith(
            "S", "<span data-xhref=\"https://evil.example.com/\">x</span>", "t", {})
            .empty());
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a xhref=\"a\" href=\"https://evil.example.com/\">x</a>", "t", {})
            .empty());
    // Unquoted href values are still scanned.
    CHECK(!EmailTemplateService::validateTemplateContentWith(
              "S", "<a href=https://evil.example.com/>x</a>", "t", {})
            .empty());
}

// ---------------------------------------------------------------------------
// resolveLocale
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P1_EmailTemplate_ResolveLocale)
{
    auto makeReq = [](const char *acceptLanguage) {
        auto req = ::drogon::HttpRequest::newHttpRequest();
        if (acceptLanguage)
            req->addHeader("Accept-Language", acceptLanguage);
        return req;
    };
    CHECK(EmailTemplateService::resolveLocale(makeReq("zh-CN,zh;q=0.9,en;q=0.8")) == "zh-CN");
    CHECK(EmailTemplateService::resolveLocale(makeReq("zh")) == "zh-CN");
    CHECK(EmailTemplateService::resolveLocale(makeReq("zh-TW,en;q=0.5")) == "zh-CN");
    CHECK(EmailTemplateService::resolveLocale(makeReq("en-US,en;q=0.9")) == "en");
    CHECK(EmailTemplateService::resolveLocale(makeReq("fr-FR,fr;q=0.9")) == "en");
    CHECK(EmailTemplateService::resolveLocale(makeReq(nullptr)) == "en");
    CHECK(EmailTemplateService::resolveLocale(nullptr) == "en");
}

// ---------------------------------------------------------------------------
// P2-5a: built-in consent-request templates
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P2_EmailTemplate_BuiltIn_ConsentRequestTemplates_SubstituteEveryVariable)
{
    const std::vector<std::pair<std::string, std::string>> keys = {
      {EmailTemplateService::kKeyOrgConsentRequestFiled, "requester_username"},
      {EmailTemplateService::kKeyOrgConsentRequestDecided, "decision"},
    };
    for (const auto &entry : keys)
    {
        for (const char *locale : {"en", "zh-CN"})
        {
            auto tpl = EmailTemplateService::builtInTemplate(entry.first, locale);
            CHECK(!tpl.subject.empty());
            CHECK(!tpl.bodyHtml.empty());
            CHECK(!tpl.bodyText.empty());
            // Every consent-request template names the org and the
            // application, plus the variable that is specific to its event.
            CHECK(tpl.bodyHtml.find("{{org_name}}") != std::string::npos);
            CHECK(tpl.bodyHtml.find("{{client_id}}") != std::string::npos);
            CHECK(tpl.bodyText.find("{{org_name}}") != std::string::npos);
            CHECK(tpl.bodyText.find(entry.second) != std::string::npos);

            auto v = vars({{"org_name", R"("Acme" <& Friends>)"},
                           {"client_id", "app_0123456789abcdef"},
                           {"requester_username", "alice"},
                           {"decision", "approved"},
                           {"reject_reason", "Reason: not an owner"}});
            const std::string html =
              EmailTemplateService::renderTemplateString(tpl.bodyHtml, v, true);
            const std::string text =
              EmailTemplateService::renderTemplateString(tpl.bodyText, v, false);
            // Nothing left to fill ...
            CHECK(html.find("{{") == std::string::npos);
            CHECK(text.find("{{") == std::string::npos);
            // ... and the HTML part escaped the free-text org name while the
            // plain-text part kept it verbatim.
            CHECK(html.find("&quot;Acme&quot; &lt;&amp; Friends&gt;") != std::string::npos);
            CHECK(html.find("<& Friends>") == std::string::npos);
            CHECK(text.find("\"Acme\" <& Friends>") != std::string::npos);
        }
    }
}

DROGON_TEST(Unit_P2_EmailTemplate_BuiltIn_ConsentRequestTemplates_CarryNoBrandOrLink)
{
    // Roadmap D8: approval-class mail never carries org branding, and no
    // template variable may land in an href -- so the templates define no
    // link at all.
    const std::vector<std::string> keys = {
      EmailTemplateService::kKeyOrgConsentRequestFiled,
      EmailTemplateService::kKeyOrgConsentRequestDecided,
    };
    for (const auto &key : keys)
    {
        for (const char *locale : {"en", "zh-CN"})
        {
            auto tpl = EmailTemplateService::builtInTemplate(key, locale);
            CHECK(tpl.bodyHtml.find("href") == std::string::npos);
            CHECK(tpl.bodyHtml.find("<img") == std::string::npos);
            CHECK(tpl.bodyHtml.find("logo") == std::string::npos);
            CHECK(tpl.bodyText.find("http://") == std::string::npos);
            CHECK(tpl.bodyText.find("https://") == std::string::npos);
            // The subject is static text (no free-text value in a header).
            CHECK(tpl.subject.find("{{") == std::string::npos);
            // The built-in copy is also what the V047 seed stores: it must
            // pass the save-time policy with an EMPTY link allowlist.
            CHECK(EmailTemplateService::validateTemplateContentWith(
                    tpl.subject, tpl.bodyHtml, tpl.bodyText, {})
                    .empty());
        }
    }
}

DROGON_TEST(Unit_P2_EmailTemplate_BuiltIn_UnknownKeyIsEmpty)
{
    auto tpl = EmailTemplateService::builtInTemplate("no_such_template", "en");
    CHECK(tpl.subject.empty());
    CHECK(tpl.bodyHtml.empty());
    CHECK(tpl.bodyText.empty());
}

// ---------------------------------------------------------------------------
// P2-5a: broadcast()
// ---------------------------------------------------------------------------

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_FansOutOnceAndReportsOnce)
{
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    auto v = vars({{"org_name", "Acme"},
                   {"client_id", "app_0123456789abcdef"},
                   {"requester_username", "alice"}});
    auto outcome = broadcastAndWait(
      EmailTemplateService::kKeyOrgConsentRequestFiled,
      "en",
      {"owner@example.invalid", "admin@example.invalid"},
      v
    );
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(outcome.reports == 1);
    CHECK(outcome.allDelivered);
    auto sent = fake->sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].to == "owner@example.invalid");
    CHECK(sent[1].to == "admin@example.invalid");
    // One render for every recipient: same subject, same bodies.
    CHECK(sent[0].subject == sent[1].subject);
    CHECK(sent[0].subject == "Organization Consent Request Pending Approval");
    CHECK(sent[0].bodyHtml == sent[1].bodyHtml);
    CHECK(sent[0].bodyText == sent[1].bodyText);
    CHECK(sent[0].bodyHtml.find("{{") == std::string::npos);
    CHECK(sent[0].bodyHtml.find("app_0123456789abcdef") != std::string::npos);
    CHECK(sent[0].bodyHtml.find("<strong>Acme</strong>") != std::string::npos);
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_ZhLocaleRendersZhTemplate)
{
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    auto v = vars({{"org_name", "Acme"},
                   {"client_id", "app_0123456789abcdef"},
                   {"decision", "已通过"},
                   {"reject_reason", ""}});
    auto outcome = broadcastAndWait(
      EmailTemplateService::kKeyOrgConsentRequestDecided,
      "zh-CN",
      {"requester@example.invalid"},
      v
    );
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(outcome.reports == 1);
    CHECK(outcome.allDelivered);
    auto sent = fake->sent();
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].subject == "您的组织授权申请已有审批结果");
    CHECK(sent[0].bodyText.find("已通过") != std::string::npos);
    CHECK(sent[0].bodyText.find("{{") == std::string::npos);
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_TransportAnswersOffThreadStillReportsOnce)
{
    // The SMTP shape: every callback fires from its own detached worker
    // thread. The tally must stay exact under that race.
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::AsyncThread);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    std::vector<std::string> tos;
    for (int i = 0; i < 8; ++i)
        tos.push_back("manager" + std::to_string(i) + "@example.invalid");
    auto outcome = broadcastAndWait(
      EmailTemplateService::kKeyOrgConsentRequestFiled, "en", tos, vars({{"org_name", "Acme"}})
    );
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(outcome.reports == 1);
    CHECK(outcome.allDelivered);
    auto recipients = fake->recipients();
    CHECK(recipients == tos);
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_RefusedDeliveryReportsFalseOnce)
{
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Fail);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    auto outcome = broadcastAndWait(
      EmailTemplateService::kKeyOrgConsentRequestFiled,
      "en",
      {"owner@example.invalid", "admin@example.invalid"},
      vars({{"org_name", "Acme"}})
    );
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(outcome.reports == 1);
    CHECK(!outcome.allDelivered);
    // Every address was attempted; the refusal is per message.
    CHECK(fake->sent().size() == 2);
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_ThrowingTransportIsContained)
{
    // sendEmail() itself throws (e.g. worker-thread creation failed): the
    // exception must not unwind into the render callback's IO loop, and the
    // caller still gets its single completion.
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Throw);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    BroadcastOutcome outcome;
    bool escaped = false;
    try
    {
        outcome = broadcastAndWait(
          EmailTemplateService::kKeyOrgConsentRequestFiled,
          "en",
          {"owner@example.invalid", "admin@example.invalid"},
          vars({{"org_name", "Acme"}})
        );
    }
    catch (...)
    {
        escaped = true;
    }
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    CHECK(!escaped);
    REQUIRE(outcome.reports == 1);
    CHECK(!outcome.allDelivered);
    CHECK(fake->sent().empty());
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_NothingToDeliverReportsFalseWithoutSending)
{
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    // An empty address list never reaches the transport.
    auto empty = broadcastAndWait(EmailTemplateService::kKeyOrgConsentRequestFiled, "en", {}, {});
    // An unknown key has nothing to send either (the fallback chain is empty).
    auto unknown = broadcastAndWait("no_such_template", "en", {"owner@example.invalid"}, {});
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(empty.reports == 1);
    CHECK(!empty.allDelivered);
    REQUIRE(unknown.reports == 1);
    CHECK(!unknown.allDelivered);
    CHECK(fake->sent().empty());
}

DROGON_TEST(Unit_P2_EmailTemplate_Broadcast_ThrowingCallbackIsContained)
{
    // A caller callback that throws on the IO loop (or on the SMTP worker
    // thread) would abort the process; broadcast() logs and swallows it.
    auto fake = std::make_shared<FakeEmailService>(FakeEmailService::Mode::Accept);
    fulla::drogon::utils::setEmailServiceForTesting(fake);

    auto outcome = broadcastAndWait(
      EmailTemplateService::kKeyOrgConsentRequestFiled,
      "en",
      {"owner@example.invalid"},
      vars({{"org_name", "Acme"}}),
      true
    );
    fulla::drogon::utils::setEmailServiceForTesting(nullptr);

    REQUIRE(outcome.reports == 1);
    CHECK(outcome.allDelivered);
    CHECK(fake->sent().size() == 1);
}
