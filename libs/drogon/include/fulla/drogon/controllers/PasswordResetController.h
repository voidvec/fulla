#pragma once

// M3 Task 20 (fulla-sdk-refactor): relocated from
// OAuth2Server/controllers/PasswordResetController.h into
// fulla::drogon::controllers.

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>
#include <memory>

namespace fulla::identity
{
class ISessionStore;
}

namespace fulla::drogon::controllers
{

class PasswordResetController : public ::drogon::HttpController<PasswordResetController, false>
{
  public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(PasswordResetController::request, "/api/password-reset/request", ::drogon::Post);
    ADD_METHOD_TO(PasswordResetController::confirm, "/api/password-reset/confirm", ::drogon::Post);
    METHOD_LIST_END

    void request(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void confirm(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void setSessionStore(std::shared_ptr<fulla::identity::ISessionStore> store);

  private:
    // Pilot 1 (CR-3.1): coroutine twins invoked via dispatchCoro when
    // CoroSwitch::isMigratedRoutesEnabled() is true (defined in
    // PasswordResetController.coro.cc).
    ::drogon::Task<::drogon::HttpResponsePtr> requestCoro(const ::drogon::HttpRequestPtr &req);
    ::drogon::Task<::drogon::HttpResponsePtr> confirmCoro(const ::drogon::HttpRequestPtr &req);
};

}  // namespace fulla::drogon::controllers
