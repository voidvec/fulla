#pragma once

#include <drogon/HttpController.h>
#include <string>

class OAuth2Plugin;

namespace fulla::drogon::controllers
{

class DelegationPolicyAdminController
    : public ::drogon::HttpController<DelegationPolicyAdminController, false>
{
  public:
    void setPlugin(::OAuth2Plugin *plugin)
    {
        plugin_ = plugin;
    }

    METHOD_LIST_BEGIN
    ADD_METHOD_TO(
      DelegationPolicyAdminController::listPolicies,
      "/api/admin/delegation-policies",
      ::drogon::Get,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      DelegationPolicyAdminController::createPolicy,
      "/api/admin/delegation-policies",
      ::drogon::Post,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      DelegationPolicyAdminController::getPolicy,
      "/api/admin/delegation-policies/{id}",
      ::drogon::Get,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      DelegationPolicyAdminController::updatePolicy,
      "/api/admin/delegation-policies/{id}",
      ::drogon::Put,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    ADD_METHOD_TO(
      DelegationPolicyAdminController::deletePolicy,
      "/api/admin/delegation-policies/{id}",
      ::drogon::Delete,
      "fulla::drogon::filters::AuthorizationFilter"
    );
    METHOD_LIST_END

    void listPolicies(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void createPolicy(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

    void getPolicy(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id
    );

    void updatePolicy(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id
    );

    void deletePolicy(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id
    );

    static void initApiDocs();

  private:
    ::OAuth2Plugin *resolvePlugin() const;
    static void initApiDocsImpl();

    ::OAuth2Plugin *plugin_ = nullptr;
};

}  // namespace fulla::drogon::controllers
