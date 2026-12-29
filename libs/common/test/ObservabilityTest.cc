#include <fulla/common/observability/ITracer.h>
#include <fulla/common/observability/StructuredLogger.h>
#include <fulla/common/observability/TraceContext.h>

#include <gtest/gtest.h>
#include <json/json.h>

#include <sstream>
#include <string>

namespace fulla::common::observability
{
namespace
{

TEST(TraceContextTest, ParsesValidW3cTraceparentAndRejectsMalformed)
{
    const std::string valid = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
    auto parsed = parseTraceparent(valid);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->traceId, "4bf92f3577b34da6a3ce929d0e0e4736");
    EXPECT_EQ(parsed->parentSpanId, "00f067aa0ba902b7");
    EXPECT_TRUE(parsed->sampled);

    parsed->spanId = "1122334455667788";
    EXPECT_EQ(
      formatTraceparent(*parsed),
      "00-4bf92f3577b34da6a3ce929d0e0e4736-1122334455667788-01"
    );

    // Reject all-zero trace_id, all-zero parent_id, wrong version, uppercase hex, wrong length.
    EXPECT_FALSE(parseTraceparent("00-00000000000000000000000000000000-00f067aa0ba902b7-01").has_value());
    EXPECT_FALSE(parseTraceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-0000000000000000-01").has_value());
    EXPECT_FALSE(parseTraceparent("ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01").has_value());
    EXPECT_FALSE(parseTraceparent("00-4BF92F3577B34DA6A3CE929D0E0E4736-00f067aa0ba902b7-01").has_value());
    EXPECT_FALSE(parseTraceparent("not-a-traceparent").has_value());
}

TEST(TraceContextTest, NormalizesDynamicRouteSegmentsToLowCardinality)
{
    EXPECT_EQ(normalizeHttpRouteTemplate("/api/admin/users/12345"), "/api/admin/users/:id");
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/api/admin/clients/550e8400-e29b-41d4-a716-446655440000?foo=bar"),
      "/api/admin/clients/:id"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/.well-known/openid-configuration"),
      "/.well-known/openid-configuration"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/oauth2/token?secret=abc"),
      "/oauth2/token"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/api/verify-email/resend-by-email"),
      "/api/verify-email/resend-by-email"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/api/verify-email/resend"),
      "/api/verify-email/resend"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/api/password-reset/request"),
      "/api/password-reset/request"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/api/password-reset/confirm"),
      "/api/password-reset/confirm"
    );
    EXPECT_EQ(
      normalizeHttpRouteTemplate("/oauth2/password/change"),
      "/oauth2/password/change"
    );
}

TEST(StructuredLoggerTest, SanitizesSecretsAndFormatsTrustedJsonEnvelope)
{
    const std::string dirty =
      "Auth failed for Bearer eyJhbGciOiJSUzI1NiJ9.secret.sig "
      "client_secret=super-secret-123 password=my-pass\n"
      "-----BEGIN PRIVATE KEY-----\nMIIEvQIBADAN\n-----END PRIVATE KEY-----";
    const std::string clean = sanitizeLogMessage(dirty);
    EXPECT_EQ(clean.find("eyJhbGci"), std::string::npos);
    EXPECT_EQ(clean.find("super-secret-123"), std::string::npos);
    EXPECT_EQ(clean.find("my-pass"), std::string::npos);
    EXPECT_EQ(clean.find("MIIEvQIBADAN"), std::string::npos);
    EXPECT_NE(clean.find("[REDACTED]"), std::string::npos);
    EXPECT_NE(clean.find("[REDACTED_PEM]"), std::string::npos);
    EXPECT_EQ(clean.find('\n'), std::string::npos);

    RequestContext ctx;
    ctx.requestId = "req-abc-123";
    ctx.trace.traceId = "4bf92f3577b34da6a3ce929d0e0e4736";
    ctx.trace.spanId = "00f067aa0ba902b7";

    const std::string jsonLine = formatStructuredLogJson(
      fulla::common::ports::LogLevel::Info,
      "oauth2.token",
      "token issued for Bearer tok-secret-999",
      &ctx,
      {{"http.status_code", "200"}, {"request_id", "attacker-override-ignored"}}
    );

    Json::Value parsed;
    Json::CharReaderBuilder rb;
    std::string errs;
    std::istringstream iss(jsonLine);
    ASSERT_TRUE(Json::parseFromStream(rb, iss, &parsed, &errs));
    EXPECT_EQ(parsed["level"].asString(), "INFO");
    EXPECT_EQ(parsed["component"].asString(), "oauth2.token");
    EXPECT_EQ(parsed["request_id"].asString(), "req-abc-123");
    EXPECT_EQ(parsed["trace_id"].asString(), "4bf92f3577b34da6a3ce929d0e0e4736");
    EXPECT_EQ(parsed["span_id"].asString(), "00f067aa0ba902b7");
    EXPECT_EQ(parsed["http.status_code"].asString(), "200");
    EXPECT_EQ(parsed["message"].asString().find("tok-secret-999"), std::string::npos);
    EXPECT_FALSE(parsed["timestamp"].asString().empty());

    // F-15: bootstrap password colon form, MFA secret, PKCE verifier, token-exchange
    // tokens, and raw auth headers must all be redacted.
    const std::string extraDirty =
      "created admin with password: BootPass999! mfa_secret=JBSWY3DPEHPK3PXP "
      "code_verifier=pkce-val-123 subject_token=subj-tok-456 Authorization: Basic abcdef";
    const std::string extraClean = sanitizeLogMessage(extraDirty);
    EXPECT_EQ(extraClean.find("BootPass999!"), std::string::npos);
    EXPECT_EQ(extraClean.find("JBSWY3DPEHPK3PXP"), std::string::npos);
    EXPECT_EQ(extraClean.find("pkce-val-123"), std::string::npos);
    EXPECT_EQ(extraClean.find("subj-tok-456"), std::string::npos);
    EXPECT_EQ(extraClean.find("abcdef"), std::string::npos);
}

}  // namespace
}  // namespace fulla::common::observability
