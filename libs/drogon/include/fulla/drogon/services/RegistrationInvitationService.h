#pragma once

// P2-5c: system-level invite-only registration (roadmap M10).
//
// custom_config.registration.invite_only (default FALSE -- every existing
// deployment keeps open registration) gates /api/register on admin-issued
// invitation codes stored in registration_invitations (V048).
//
// Redemption contract (driven by SessionController::registerUser):
//   1. consume(db, rawCode, email)   -- ATOMIC reservation. A conditional
//      UPDATE ... RETURNING (the documented exemption) re-checks expiry,
//      revocation, remaining uses and the bound address under the row lock:
//      only the first max_uses registrations with matching addresses win;
//      every loser (raced exhaustion, mismatched address, unusable code)
//      reports consumed=false BEFORE any user row is written. One refusal
//      code for every reason (VALIDATION_INVITE_CODE_INVALID) --
//      anti-enumeration, the AUTH_INVALID_CREDENTIALS discipline.
//   2. On a registration failure after the reservation, compensate(db,
//      rawCode) returns the use. A crash between consume and register burns
//      one use -- accepted (documented) for an invitation system.
//   3. auditRedemption attributes last_used_by and writes the
//      registration_invitation_used event once the user row is durable.
//
// Admin surface (create / list / revoke) follows the organization-invitation
// security posture: the raw code exists only in the create response (hashed
// at rest via TokenCrypto::hashToken), the list never carries it, and every
// admin action is audited. Memory deployments answer 404 (the getDbClient()
// Debug-assert hazard -- the EmailTemplateAdminService pattern).

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/orm/DbClient.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace fulla::drogon::services
{

class RegistrationInvitationService
{
  public:
    using ResponseCallback =
      std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>>;

    // ---- redemption side (no HTTP semantics; used by registerUser) ----

    /// custom_config.registration.invite_only, default false. Reads config
    /// only -- safe in memory mode. The test seam (below) overrides it.
    static bool inviteOnlyEnabled();

    /// Test seam: pin the gate on/off regardless of config (integration
    /// tests cannot rewrite the server's config file at runtime). Pass
    /// nullopt to return to config-driven behavior. Not thread-safe with
    /// concurrent register traffic -- install BEFORE the requests, exactly
    /// like setEmailServiceForTesting.
    static void setInviteOnlyForTesting(std::optional<bool> overrideValue);

    /// Atomic reservation: bumps used_count only while the row is still
    /// live, under max_uses, AND (when the invitation binds an address)
    /// presented with that exact normalized address -- the bound-email rule
    /// rides in the same conditional UPDATE, so a mismatched registration
    /// consumes nothing. `consumed=false` covers every race loss and every
    /// unusable-code reason (one refusal code, anti-enumeration).
    /// `invitationId` feeds the redemption audit.
    static void consume(
      const ::drogon::orm::DbClientPtr &db,
      const std::string &rawCode,
      const std::string &registrationEmail,
      std::function<void(bool consumed, int32_t invitationId)> &&done
    );

    /// Best-effort return of one use after a failed registration. Never
    /// throws, never reports: a lost compensation only burns a use.
    static void compensate(const ::drogon::orm::DbClientPtr &db, const std::string &rawCode);

    /// Best-effort attribution (last_used_by via the unique registration
    /// address) + the `registration_invitation_used` audit row, run after
    /// the registering user row is durable. `req` feeds the audit's IP /
    /// user agent; it must still be alive at this point.
    static void auditRedemption(
      const ::drogon::orm::DbClientPtr &db,
      const ::drogon::HttpRequestPtr &req,
      const std::string &rawCode,
      const std::string &registrationEmail,
      int32_t invitationId
    );

    // ---- admin surface (HTTP handlers) ----

    /// POST /api/admin/registration-invitations {email?, max_uses?,
    /// expires_in_hours?} -> 201 {id, code (raw, once), ...}.
    static void create(const ::drogon::HttpRequestPtr &req, ResponseCallback cb);

    /// GET /api/admin/registration-invitations -> 200 {invitations, total}.
    /// Never carries the raw code or its hash.
    static void list(const ::drogon::HttpRequestPtr &req, ResponseCallback cb);

    /// DELETE /api/admin/registration-invitations/{invitationId} -> 200;
    /// idempotent revocation (a revoked invitation answers 200 again but
    /// audits nothing).
    static void revoke(
      const ::drogon::HttpRequestPtr &req,
      ResponseCallback cb,
      const std::string &invitationId
    );
};

}  // namespace fulla::drogon::services
