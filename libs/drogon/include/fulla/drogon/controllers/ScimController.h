#pragma once

// P2-6: SCIM 2.0 HTTP controller (RFC 7643 / RFC 7644).
// Serves discovery endpoints (/scim/v2/ServiceProviderConfig, /ResourceTypes,
// /Schemas) and Bearer-token / resource-scope protected /scim/v2/Users and
// /scim/v2/Groups endpoints.

#include <drogon/HttpController.h>

#include <functional>
#include <memory>
#include <string>

namespace fulla::identity
{
class ScimService;
}

namespace fulla::drogon::controllers
{

class ScimController : public ::drogon::HttpController<ScimController, false>
{
  public:
    static void initApiDocs();
    static void invalidateUserCache(int32_t internalUserId, const std::string &publicSub);

    void setService(std::shared_ptr<fulla::identity::ScimService> service)
    {
        service_ = std::move(service);
    }

    METHOD_LIST_BEGIN
    // Discovery endpoints (RFC 7644 Section 4) - public read-only metadata
    ADD_METHOD_TO(
      ScimController::serviceProviderConfig,
      "/scim/v2/ServiceProviderConfig", ::drogon::Get);
    ADD_METHOD_TO(
      ScimController::resourceTypes,
      "/scim/v2/ResourceTypes", ::drogon::Get);
    ADD_METHOD_TO(
      ScimController::schemas,
      "/scim/v2/Schemas", ::drogon::Get);

    // Users endpoints (Bearer + ResourceScopeRegistry scim:read / scim:write)
    ADD_METHOD_TO(
      ScimController::listUsers,
      "/scim/v2/Users", ::drogon::Get,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::createUser,
      "/scim/v2/Users", ::drogon::Post,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::getUser,
      "/scim/v2/Users/{id}", ::drogon::Get,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::replaceUser,
      "/scim/v2/Users/{id}", ::drogon::Put,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::patchUser,
      "/scim/v2/Users/{id}", ::drogon::Patch,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::deleteUser,
      "/scim/v2/Users/{id}", ::drogon::Delete,
      "fulla::drogon::filters::OAuth2AuthFilter");

    // Groups endpoints (Bearer + ResourceScopeRegistry scim:read / scim:write)
    ADD_METHOD_TO(
      ScimController::listGroups,
      "/scim/v2/Groups", ::drogon::Get,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::createGroup,
      "/scim/v2/Groups", ::drogon::Post,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::getGroup,
      "/scim/v2/Groups/{id}", ::drogon::Get,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::replaceGroup,
      "/scim/v2/Groups/{id}", ::drogon::Put,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::patchGroup,
      "/scim/v2/Groups/{id}", ::drogon::Patch,
      "fulla::drogon::filters::OAuth2AuthFilter");
    ADD_METHOD_TO(
      ScimController::deleteGroup,
      "/scim/v2/Groups/{id}", ::drogon::Delete,
      "fulla::drogon::filters::OAuth2AuthFilter");
    METHOD_LIST_END

    void serviceProviderConfig(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void resourceTypes(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void schemas(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);

    void listUsers(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void createUser(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void getUser(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void replaceUser(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void patchUser(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void deleteUser(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);

    void listGroups(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void createGroup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback);
    void getGroup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void replaceGroup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void patchGroup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);
    void deleteGroup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
      const std::string &id);

  private:
    static void initApiDocsImpl();
    std::shared_ptr<fulla::identity::ScimService> service_;
};

}  // namespace fulla::drogon::controllers
