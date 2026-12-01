#include <fulla/drogon/controllers/RegistrationInvitationController.h>
#include <fulla/drogon/admin/UserAdminService.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/services/RegistrationInvitationService.h>

#include <memory>

namespace fulla::drogon::controllers
{
namespace
{
namespace openapi = ::fulla::drogon::observability::openapi;

// #43 resource-scope authorization: the invitation console rides the
// user-management scopes (admin super-scope satisfies either).
openapi::EndpointInfo invitationEp(
  const char *path,
  const char *method,
  const char *summary,
  const char *description,
  std::vector<std::string> requiredScopes
)
{
    openapi::EndpointInfo ep;
    ep.path = path;
    ep.method = method;
    ep.summary = summary;
    ep.description = description;
    ep.tags = {"Admin", "Users"};
    ep.requiresAuth = true;
    ep.requiredScopes = std::move(requiredScopes);
    ep.impliedBy = {"admin"};
    return ep;
}
}  // namespace

void RegistrationInvitationController::initApiDocs()
{
    static std::once_flag docsOnce;
    std::call_once(docsOnce, [] { initApiDocsImpl(); });
}

void RegistrationInvitationController::initApiDocsImpl()
{
    openapi::OpenApiGenerator::addEndpoint(invitationEp(
      "/api/admin/registration-invitations",
      "POST",
      "Create Registration Invitation",
      "Issue an invitation code for invite-only registration (P2-5c). Body: email "
      "(optional; when set only a registration with exactly that address may redeem), "
      "max_uses (default 1, cap 1000), expires_in_hours (default 48, max 8760). The raw "
      "code is returned ONCE in this response (code_hash only is stored) and must be "
      "delivered out-of-band. Audit: registration_invitation_created.",
      {"users:write"}));
    openapi::OpenApiGenerator::addEndpoint(invitationEp(
      "/api/admin/registration-invitations",
      "GET",
      "List Registration Invitations",
      "List the most recent invitations (id, bound email, max_uses, used_count, "
      "expires_at, revoked, timestamps). Never carries the raw code or its hash.",
      {"users:read"}));
    openapi::OpenApiGenerator::addEndpoint(invitationEp(
      "/api/admin/registration-invitations/{invitationId}",
      "DELETE",
      "Revoke Registration Invitation",
      "Revoke an invitation (idempotent: revoking twice answers 200 but audits once). "
      "A revoked code can no longer be redeemed. Audit: "
      "registration_invitation_revoked on the first call.",
      {"users:write"}));
}

using InvitationService = ::fulla::drogon::services::RegistrationInvitationService;

void RegistrationInvitationController::create(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    InvitationService::create(req, sharedCb);
}

void RegistrationInvitationController::list(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    InvitationService::list(req, sharedCb);
}

void RegistrationInvitationController::revoke(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &invitationId
)
{
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    InvitationService::revoke(req, sharedCb, invitationId);
}

}  // namespace fulla::drogon::controllers
