#pragma once

// P2-6: Framework-agnostic SCIM 2.0 provisioning service (/scim/v2/Users and
// /scim/v2/Groups). Inherits enable_shared_from_this; all async continuations
// capture `auto self = shared_from_this()`.

#include <fulla/common/observability/AuditEvent.h>
#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/common/ports/IUuidGenerator.h>
#include <fulla/identity/IScimRepository.h>

#include <json/json.h>

#include <functional>
#include <memory>
#include <string>

namespace fulla::identity
{

struct ScimActorContext
{
    std::string actorType;
    std::string actorId;
    std::string ip;
    std::string userAgent;
    std::string requestId;
};

struct ScimHttpResult
{
    int statusCode = 200;
    Json::Value body;
    std::string location;
    bool noContent = false;
};

class ScimService : public std::enable_shared_from_this<ScimService>
{
  public:
    using ResultCallback = std::function<void(ScimHttpResult)>;
    using DeprovisionHook =
      std::function<void(int32_t internalUserId, const std::string &publicSub)>;
    using AuditHook = std::function<void(const fulla::common::observability::AuditEvent &)>;

    ScimService(std::shared_ptr<IScimRepository> repo,
                std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
                std::shared_ptr<fulla::common::ports::IUuidGenerator> uuidGen,
                DeprovisionHook onUserDeprovisioned = nullptr,
                AuditHook onAudit = nullptr);

    // ---- Users -------------------------------------------------------------
    void listUsers(const std::string &filterExpr,
                   int startIndex,
                   int count,
                   const std::string &baseUrl,
                   ResultCallback &&cb);

    void getUser(const std::string &publicSub,
                 const std::string &baseUrl,
                 ResultCallback &&cb);

    void createUser(const Json::Value &body,
                    const std::string &baseUrl,
                    const ScimActorContext &actor,
                    ResultCallback &&cb);

    void replaceUser(const std::string &publicSub,
                     const Json::Value &body,
                     const std::string &baseUrl,
                     const ScimActorContext &actor,
                     ResultCallback &&cb);

    void patchUser(const std::string &publicSub,
                   const Json::Value &body,
                   const std::string &baseUrl,
                   const ScimActorContext &actor,
                   ResultCallback &&cb);

    void deleteUser(const std::string &publicSub,
                    const ScimActorContext &actor,
                    ResultCallback &&cb);

    // ---- Groups ------------------------------------------------------------
    void listGroups(const std::string &filterExpr,
                    int startIndex,
                    int count,
                    const std::string &baseUrl,
                    ResultCallback &&cb);

    void getGroup(const std::string &publicId,
                  const std::string &baseUrl,
                  ResultCallback &&cb);

    void createGroup(const Json::Value &body,
                     const std::string &baseUrl,
                     const ScimActorContext &actor,
                     ResultCallback &&cb);

    void replaceGroup(const std::string &publicId,
                      const Json::Value &body,
                      const std::string &baseUrl,
                      const ScimActorContext &actor,
                      ResultCallback &&cb);

    void patchGroup(const std::string &publicId,
                    const Json::Value &body,
                    const std::string &baseUrl,
                    const ScimActorContext &actor,
                    ResultCallback &&cb);

    void deleteGroup(const std::string &publicId,
                     const ScimActorContext &actor,
                     ResultCallback &&cb);

  private:
    void emitAudit(const ScimActorContext &actor,
                   const char *action,
                   const std::string &targetType,
                   const std::string &targetId,
                   const Json::Value &details);

    void applyUserUpdateWithGuard(ScimUserRecord current,
                                  ScimUserRecord updated,
                                  const std::string &baseUrl,
                                  const ScimActorContext &actor,
                                  std::shared_ptr<ResultCallback> sharedCb);

    std::shared_ptr<IScimRepository> repo_;
    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto_;
    std::shared_ptr<fulla::common::ports::IUuidGenerator> uuidGen_;
    DeprovisionHook onUserDeprovisioned_;
    AuditHook onAudit_;
};

}  // namespace fulla::identity
