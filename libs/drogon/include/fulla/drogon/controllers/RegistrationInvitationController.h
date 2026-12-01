#pragma once

// P2-5c: admin surface for system-level registration invitations
// (/api/admin/registration-invitations). The redemption gate itself lives in
// SessionController::registerUser via RegistrationInvitationService; this
// controller is the create / list / revoke console API.
//
// Scope: admin-gated like the rest of /api/admin/* (AuthorizationFilter +
// the /api/admin/.* rbac rule); the OpenAPI registration pins users:write
// (create/revoke) and users:read (list), impliedBy admin.

#include <drogon/HttpController.h>

namespace fulla::drogon::controllers
{

class RegistrationInvitationController
  : public ::drogon::HttpController<RegistrationInvitationController, false>
{
  public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(
      RegistrationInvitationController::create,
      "/api/admin/registration-invitations",
      ::drogon::Post,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      RegistrationInvitationController::list,
      "/api/admin/registration-invitations",
      ::drogon::Get,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      RegistrationInvitationController::revoke,
      "/api/admin/registration-invitations/{invitationId}",
      ::drogon::Delete,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    METHOD_LIST_END

    void create(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void list(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void revoke(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &invitationId
    );

    // Order-independent endpoint + scope registration (#43), called from
    // main()/test_main() alongside the other controllers' initApiDocs().
    static void initApiDocs();

  private:
    static void initApiDocsImpl();
};

}  // namespace fulla::drogon::controllers
