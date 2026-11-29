#pragma once

// P2-2b: admin CRUD over webhook subscriptions (`webhook_subscriptions`).
// Scope conventions use dedicated webhooks:read / webhooks:write scopes
// (impliedBy admin), keeping audit exfiltration separate from roles:write.
// Every mutation refreshes WebhookDeliveryService's enabled snapshot.
// Signing secrets are generated server-side and returned in plaintext ONLY
// on create and rotate-secret responses.

#include <drogon/HttpController.h>

#include <functional>
#include <memory>
#include <string>

namespace fulla::identity
{
class WebhookDeliveryService;
}

namespace fulla::drogon::controllers
{

class WebhookAdminController : public ::drogon::HttpController<WebhookAdminController, false>
{
  public:
    static void initApiDocs();

    void setService(std::shared_ptr<fulla::identity::WebhookDeliveryService> service)
    {
        service_ = std::move(service);
    }

    METHOD_LIST_BEGIN
    ADD_METHOD_TO(
      WebhookAdminController::list,
      "/api/admin/webhooks", ::drogon::Get,
      "fulla::drogon::filters::AuthorizationFilter");
    ADD_METHOD_TO(
      WebhookAdminController::getOne,
      "/api/admin/webhooks/{webhookId}", ::drogon::Get,
      "fulla::drogon::filters::AuthorizationFilter");
    ADD_METHOD_TO(
      WebhookAdminController::create,
      "/api/admin/webhooks", ::drogon::Post,
      "fulla::drogon::filters::AuthorizationFilter");
    ADD_METHOD_TO(
      WebhookAdminController::update,
      "/api/admin/webhooks/{webhookId}", ::drogon::Put,
      "fulla::drogon::filters::AuthorizationFilter");
    ADD_METHOD_TO(
      WebhookAdminController::rotateSecret,
      "/api/admin/webhooks/{webhookId}/rotate-secret", ::drogon::Post,
      "fulla::drogon::filters::AuthorizationFilter");
    ADD_METHOD_TO(
      WebhookAdminController::remove,
      "/api/admin/webhooks/{webhookId}", ::drogon::Delete,
      "fulla::drogon::filters::AuthorizationFilter");
    METHOD_LIST_END

    void list(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void getOne(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &webhookId);
    void create(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void update(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &webhookId);
    void rotateSecret(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &webhookId);
    void remove(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &webhookId);

  private:
    static void initApiDocsImpl();
    std::shared_ptr<fulla::identity::WebhookDeliveryService> service_;
};

}  // namespace fulla::drogon::controllers
