#include <fulla/identity/ScimService.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/identity/ScimFilter.h>
#include <fulla/identity/ScimPatch.h>
#include <fulla/identity/ScimSchema.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace fulla::identity
{

namespace
{

constexpr int kDefaultPageCount = 100;
constexpr int kMaxPageCount = 200;

ScimHttpResult makeError(int status, const std::string &detail, const std::string &scimType = "")
{
    ScimHttpResult res;
    res.statusCode = status;
    res.body = ScimSchema::serializeError(status, detail, scimType);
    return res;
}

ScimHttpResult mapRepoError(ScimRepoError err, const std::string &detail)
{
    switch (err)
    {
        case ScimRepoError::NotFound:
            return makeError(404, detail.empty() ? "Resource not found" : detail);
        case ScimRepoError::Conflict:
            return makeError(409, detail.empty() ? "Resource conflict" : detail, "uniqueness");
        case ScimRepoError::InvalidReference:
            return makeError(400, detail.empty() ? "Invalid member reference" : detail,
                             "invalidValue");
        case ScimRepoError::Internal:
        case ScimRepoError::None:
        default:
            return makeError(500, detail.empty() ? "Internal SCIM error" : detail);
    }
}

void clampPaging(int startIndex, int count, size_t &outStart1Based, size_t &outCount)
{
    outStart1Based = (startIndex < 1) ? 1U : static_cast<size_t>(startIndex);
    if (count < 0)
    {
        outCount = 0;
    }
    else if (count == 0)
    {
        outCount = static_cast<size_t>(kDefaultPageCount);
    }
    else
    {
        outCount = static_cast<size_t>((std::min)(count, kMaxPageCount));
    }
}

std::string trimTrailingSlash(const std::string &url)
{
    if (!url.empty() && url.back() == '/')
    {
        return url.substr(0, url.size() - 1);
    }
    return url;
}

}  // namespace

ScimService::ScimService(std::shared_ptr<IScimRepository> repo,
                         std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
                         std::shared_ptr<fulla::common::ports::IUuidGenerator> uuidGen,
                         DeprovisionHook onUserDeprovisioned,
                         AuditHook onAudit)
    : repo_(std::move(repo)),
      crypto_(std::move(crypto)),
      uuidGen_(std::move(uuidGen)),
      onUserDeprovisioned_(std::move(onUserDeprovisioned)),
      onAudit_(std::move(onAudit))
{
}

void ScimService::emitAudit(const ScimActorContext &actor,
                            const char *action,
                            const std::string &targetType,
                            const std::string &targetId,
                            const Json::Value &details)
{
    if (!onAudit_)
    {
        return;
    }
    fulla::common::observability::AuditEvent ev;
    ev.actorType = actor.actorType.empty() ? "client" : actor.actorType;
    ev.actorId = actor.actorId;
    ev.action = action;
    ev.targetType = targetType;
    ev.targetId = targetId;
    ev.outcome = "success";
    ev.ip = actor.ip;
    ev.userAgent = actor.userAgent;
    ev.requestId = actor.requestId;
    ev.details = details;
    onAudit_(ev);
}

void ScimService::listUsers(const std::string &filterExpr,
                            int startIndex,
                            int count,
                            const std::string &baseUrl,
                            ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimFilter filter;
    std::string filterErr;
    if (!ScimFilter::parse(filterExpr, filter, filterErr))
    {
        (*sharedCb)(makeError(400, filterErr, "invalidFilter"));
        return;
    }
    // #584 (RFC 7644 §3.4.2.2): an attribute path the server cannot evaluate
    // must be rejected with scimType: invalidPath, not silently matched-empty.
    if (!filter.pathsValidForUser(filterErr))
    {
        (*sharedCb)(makeError(400, filterErr, "invalidPath"));
        return;
    }

    size_t start1 = 1;
    size_t pageCount = kDefaultPageCount;
    clampPaging(startIndex, count, start1, pageCount);

    auto self = shared_from_this();
    repo_->listUsers([self, filter, start1, pageCount, baseUrl, sharedCb](ScimUserListResult res) {
        if (res.error != ScimRepoError::None)
        {
            (*sharedCb)(mapRepoError(res.error, res.detail));
            return;
        }
        std::vector<ScimUserRecord> matched;
        matched.reserve(res.users.size());
        for (auto &u : res.users)
        {
            if (filter.matchesUser(u, baseUrl))
            {
                matched.push_back(std::move(u));
            }
        }

        const size_t total = matched.size();
        const size_t offset = (start1 > 0) ? (start1 - 1) : 0;
        std::vector<Json::Value> page;
        if (offset < total && pageCount > 0)
        {
            const size_t end = (std::min)(total, offset + pageCount);
            page.reserve(end - offset);
            for (size_t i = offset; i < end; ++i)
            {
                page.push_back(ScimSchema::serializeUser(matched[i], baseUrl));
            }
        }

        ScimHttpResult ok;
        ok.statusCode = 200;
        ok.body = ScimSchema::serializeListResponse(page, total, start1);
        (*sharedCb)(std::move(ok));
    });
}

void ScimService::getUser(const std::string &publicSub,
                          const std::string &baseUrl,
                          ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    if (publicSub.empty())
    {
        (*sharedCb)(makeError(404, "User not found"));
        return;
    }
    auto self = shared_from_this();
    repo_->findUserByPublicSub(publicSub, [self, baseUrl, sharedCb](ScimUserResult res) {
        if (res.error != ScimRepoError::None || !res.user.has_value())
        {
            (*sharedCb)(mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                      : res.error,
                                     res.detail));
            return;
        }
        ScimHttpResult ok;
        ok.statusCode = 200;
        ok.body = ScimSchema::serializeUser(*res.user, baseUrl);
        (*sharedCb)(std::move(ok));
    });
}

void ScimService::createUser(const Json::Value &body,
                             const std::string &baseUrl,
                             const ScimActorContext &actor,
                             ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimParsedUserInput parsed;
    std::string parseErr;
    if (!ScimSchema::parseUserPayload(body, parsed, parseErr))
    {
        (*sharedCb)(makeError(400, parseErr, "invalidSyntax"));
        return;
    }

    ScimUserRecord record;
    record.publicSub = uuidGen_ ? uuidGen_->generate() : "";
    record.username = parsed.username;
    record.email = parsed.email;
    record.displayName = parsed.displayName;
    record.externalId = parsed.externalId;
    record.active = parsed.active;
    record.lockedUntil = parsed.active ? 0 : kScimLockedForeverSentinel;
    record.emailVerified = true;

    // Generate an unguessable random password hash placeholder so SCIM-created
    // users satisfy the NOT NULL password_hash/salt columns without exposing a
    // usable static password.
    std::array<unsigned char, 32> rndBytes{};
    if (crypto_ && crypto_->secureRandomBytes(rndBytes.data(), rndBytes.size()))
    {
        record.salt = crypto_->base64UrlEncode(rndBytes.data(), 16);
        record.passwordHash =
          "scim_unusable$" +
          crypto_->sha256Hex(record.salt + ":" +
                             crypto_->base64UrlEncode(rndBytes.data() + 16, 16));
    }
    else
    {
        record.salt = "scim_salt_" + record.publicSub;
        record.passwordHash = "scim_unusable$" + record.publicSub;
    }

    auto self = shared_from_this();
    repo_->createUser(record, [self, baseUrl, actor, sharedCb](ScimUserResult res) {
        if (res.error != ScimRepoError::None || !res.user.has_value())
        {
            (*sharedCb)(mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::Internal
                                                                      : res.error,
                                     res.detail));
            return;
        }
        Json::Value details(Json::objectValue);
        details["username"] = res.user->username;
        details["email"] = res.user->email;
        details["active"] = res.user->active;
        if (!res.user->externalId.empty())
        {
            details["external_id"] = res.user->externalId;
        }
        self->emitAudit(actor, fulla::common::observability::audit_events::kScimUserProvisioned,
                        "user", res.user->publicSub, details);

        ScimHttpResult created;
        created.statusCode = 201;
        created.location = trimTrailingSlash(baseUrl) + "/scim/v2/Users/" + res.user->publicSub;
        created.body = ScimSchema::serializeUser(*res.user, baseUrl);
        (*sharedCb)(std::move(created));
    });
}

void ScimService::applyUserUpdateWithGuard(ScimUserRecord current,
                                           ScimUserRecord updated,
                                           const std::string &baseUrl,
                                           const ScimActorContext &actor,
                                           std::shared_ptr<ResultCallback> sharedCb)
{
    const bool deprovisioning = current.active && !updated.active;
    updated.lockedUntil = updated.active ? 0 : kScimLockedForeverSentinel;

    auto self = shared_from_this();
    auto commitUpdate = [self, updated, deprovisioning, baseUrl, actor, sharedCb]() {
        self->repo_->updateUser(
          updated, [self, deprovisioning, baseUrl, actor, sharedCb](ScimUserResult res) {
              if (res.error != ScimRepoError::None || !res.user.has_value())
              {
                  (*sharedCb)(
                    mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::Internal
                                                                  : res.error,
                                 res.detail));
                  return;
              }
              if (deprovisioning && self->onUserDeprovisioned_)
              {
                  self->onUserDeprovisioned_(res.user->internalId, res.user->publicSub);
              }
              Json::Value details(Json::objectValue);
              details["username"] = res.user->username;
              details["email"] = res.user->email;
              details["active"] = res.user->active;
              self->emitAudit(
                actor,
                deprovisioning ? fulla::common::observability::audit_events::kScimUserDeprovisioned
                               : fulla::common::observability::audit_events::kScimUserUpdated,
                "user", res.user->publicSub, details);

              ScimHttpResult ok;
              ok.statusCode = 200;
              ok.body = ScimSchema::serializeUser(*res.user, baseUrl);
              (*sharedCb)(std::move(ok));
          });
    };

    if (!deprovisioning)
    {
        commitUpdate();
        return;
    }

    // Last-active-admin guard: prevent SCIM from disabling the sole remaining admin.
    repo_->isLastActiveAdmin(
      current.internalId, [sharedCb, commitUpdate](bool ok, bool isLastAdmin) {
          if (!ok)
          {
              (*sharedCb)(makeError(500, "Failed to evaluate last-admin guard"));
              return;
          }
          if (isLastAdmin)
          {
              (*sharedCb)(
                makeError(409, "Cannot deprovision the last active admin", "mutability"));
              return;
          }
          commitUpdate();
      });
}

void ScimService::replaceUser(const std::string &publicSub,
                              const Json::Value &body,
                              const std::string &baseUrl,
                              const ScimActorContext &actor,
                              ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimParsedUserInput parsed;
    std::string parseErr;
    if (!ScimSchema::parseUserPayload(body, parsed, parseErr))
    {
        (*sharedCb)(makeError(400, parseErr, "invalidSyntax"));
        return;
    }

    auto self = shared_from_this();
    repo_->findUserByPublicSub(
      publicSub, [self, parsed, baseUrl, actor, sharedCb](ScimUserResult found) {
          if (found.error != ScimRepoError::None || !found.user.has_value())
          {
              (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : found.error,
                                       found.detail));
              return;
          }
          ScimUserRecord updated = *found.user;
          updated.username = parsed.username;
          updated.email = parsed.email;
          updated.displayName = parsed.displayName;
          updated.externalId = parsed.externalId;
          updated.active = parsed.active;
          self->applyUserUpdateWithGuard(*found.user, std::move(updated), baseUrl, actor, sharedCb);
      });
}

void ScimService::patchUser(const std::string &publicSub,
                            const Json::Value &body,
                            const std::string &baseUrl,
                            const ScimActorContext &actor,
                            ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    std::vector<ScimPatchOp> ops;
    std::string patchErr;
    if (!ScimPatch::parseOperations(body, ops, patchErr))
    {
        (*sharedCb)(makeError(400, patchErr, "invalidSyntax"));
        return;
    }

    auto self = shared_from_this();
    repo_->findUserByPublicSub(
      publicSub, [self, ops = std::move(ops), baseUrl, actor, sharedCb](ScimUserResult found) {
          if (found.error != ScimRepoError::None || !found.user.has_value())
          {
              (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : found.error,
                                       found.detail));
              return;
          }
          ScimUserRecord updated = *found.user;
          std::string applyErr;
          if (!ScimPatch::applyUserPatch(ops, updated, applyErr))
          {
              (*sharedCb)(makeError(400, applyErr, "invalidValue"));
              return;
          }
          self->applyUserUpdateWithGuard(*found.user, std::move(updated), baseUrl, actor, sharedCb);
      });
}

void ScimService::deleteUser(const std::string &publicSub,
                             const ScimActorContext &actor,
                             ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    auto self = shared_from_this();
    repo_->findUserByPublicSub(publicSub, [self, actor, sharedCb](ScimUserResult found) {
        if (found.error != ScimRepoError::None || !found.user.has_value())
        {
            (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                        : found.error,
                                     found.detail));
            return;
        }
        const int32_t internalId = found.user->internalId;
        const std::string sub = found.user->publicSub;
        const std::string username = found.user->username;

        self->repo_->isLastActiveAdmin(
          internalId, [self, internalId, sub, username, actor, sharedCb](bool ok, bool lastAdmin) {
              if (!ok)
              {
                  (*sharedCb)(makeError(500, "Failed to evaluate last-admin guard"));
                  return;
              }
              if (lastAdmin)
              {
                  (*sharedCb)(
                    makeError(409, "Cannot delete the last active admin", "mutability"));
                  return;
              }
              self->repo_->softDeleteUser(
                internalId, [self, internalId, sub, username, actor, sharedCb](ScimVoidResult del) {
                    if (del.error != ScimRepoError::None)
                    {
                        (*sharedCb)(mapRepoError(del.error, del.detail));
                        return;
                    }
                    if (self->onUserDeprovisioned_)
                    {
                        self->onUserDeprovisioned_(internalId, sub);
                    }
                    Json::Value details(Json::objectValue);
                    details["username"] = username;
                    self->emitAudit(actor,
                                    fulla::common::observability::audit_events::kScimUserDeleted,
                                    "user", sub, details);

                    ScimHttpResult noContent;
                    noContent.statusCode = 204;
                    noContent.noContent = true;
                    (*sharedCb)(std::move(noContent));
                });
          });
    });
}

// ---- Groups ----------------------------------------------------------------

void ScimService::listGroups(const std::string &filterExpr,
                             int startIndex,
                             int count,
                             const std::string &baseUrl,
                             ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimFilter filter;
    std::string filterErr;
    if (!ScimFilter::parse(filterExpr, filter, filterErr))
    {
        (*sharedCb)(makeError(400, filterErr, "invalidFilter"));
        return;
    }
    // #584 (RFC 7644 §3.4.2.2): see listUsers.
    if (!filter.pathsValidForGroup(filterErr))
    {
        (*sharedCb)(makeError(400, filterErr, "invalidPath"));
        return;
    }

    size_t start1 = 1;
    size_t pageCount = kDefaultPageCount;
    clampPaging(startIndex, count, start1, pageCount);

    auto self = shared_from_this();
    repo_->listGroups([self, filter, start1, pageCount, baseUrl, sharedCb](ScimGroupListResult res) {
        if (res.error != ScimRepoError::None)
        {
            (*sharedCb)(mapRepoError(res.error, res.detail));
            return;
        }
        std::vector<ScimGroupRecord> matched;
        matched.reserve(res.groups.size());
        for (auto &g : res.groups)
        {
            if (filter.matchesGroup(g, baseUrl))
            {
                matched.push_back(std::move(g));
            }
        }

        const size_t total = matched.size();
        const size_t offset = (start1 > 0) ? (start1 - 1) : 0;
        std::vector<Json::Value> page;
        if (offset < total && pageCount > 0)
        {
            const size_t end = (std::min)(total, offset + pageCount);
            page.reserve(end - offset);
            for (size_t i = offset; i < end; ++i)
            {
                page.push_back(ScimSchema::serializeGroup(matched[i], baseUrl));
            }
        }

        ScimHttpResult ok;
        ok.statusCode = 200;
        ok.body = ScimSchema::serializeListResponse(page, total, start1);
        (*sharedCb)(std::move(ok));
    });
}

void ScimService::getGroup(const std::string &publicId,
                           const std::string &baseUrl,
                           ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    if (publicId.empty())
    {
        (*sharedCb)(makeError(404, "Group not found"));
        return;
    }
    auto self = shared_from_this();
    repo_->findGroupByPublicId(publicId, [self, baseUrl, sharedCb](ScimGroupResult res) {
        if (res.error != ScimRepoError::None || !res.group.has_value())
        {
            (*sharedCb)(mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                      : res.error,
                                     res.detail));
            return;
        }
        ScimHttpResult ok;
        ok.statusCode = 200;
        ok.body = ScimSchema::serializeGroup(*res.group, baseUrl);
        (*sharedCb)(std::move(ok));
    });
}

void ScimService::createGroup(const Json::Value &body,
                              const std::string &baseUrl,
                              const ScimActorContext &actor,
                              ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimParsedGroupInput parsed;
    std::string parseErr;
    if (!ScimSchema::parseGroupPayload(body, parsed, parseErr))
    {
        (*sharedCb)(makeError(400, parseErr, "invalidSyntax"));
        return;
    }

    ScimGroupRecord record;
    record.publicId = uuidGen_ ? uuidGen_->generate() : "";
    record.displayName = parsed.displayName;
    record.externalId = parsed.externalId;

    auto self = shared_from_this();
    repo_->createGroup(
      record, parsed.memberPublicSubs, [self, baseUrl, actor, sharedCb](ScimGroupResult res) {
          if (res.error != ScimRepoError::None || !res.group.has_value())
          {
              (*sharedCb)(mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::Internal
                                                                        : res.error,
                                       res.detail));
              return;
          }
          Json::Value details(Json::objectValue);
          details["display_name"] = res.group->displayName;
          details["member_count"] = static_cast<Json::UInt64>(res.group->members.size());
          self->emitAudit(actor, fulla::common::observability::audit_events::kScimGroupCreated,
                          "group", res.group->publicId, details);

          ScimHttpResult created;
          created.statusCode = 201;
          created.location = trimTrailingSlash(baseUrl) + "/scim/v2/Groups/" + res.group->publicId;
          created.body = ScimSchema::serializeGroup(*res.group, baseUrl);
          (*sharedCb)(std::move(created));
      });
}

void ScimService::replaceGroup(const std::string &publicId,
                               const Json::Value &body,
                               const std::string &baseUrl,
                               const ScimActorContext &actor,
                               ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    ScimParsedGroupInput parsed;
    std::string parseErr;
    if (!ScimSchema::parseGroupPayload(body, parsed, parseErr))
    {
        (*sharedCb)(makeError(400, parseErr, "invalidSyntax"));
        return;
    }

    auto self = shared_from_this();
    repo_->findGroupByPublicId(
      publicId, [self, parsed, baseUrl, actor, sharedCb](ScimGroupResult found) {
          if (found.error != ScimRepoError::None || !found.group.has_value())
          {
              (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : found.error,
                                       found.detail));
              return;
          }
          ScimGroupRecord updated = *found.group;
          updated.displayName = parsed.displayName;
          updated.externalId = parsed.externalId;
          std::optional<std::vector<std::string>> membersOpt;
          if (parsed.hasMembersField)
          {
              membersOpt = parsed.memberPublicSubs;
          }
          self->repo_->updateGroup(
            updated, membersOpt, [self, baseUrl, actor, sharedCb](ScimGroupResult res) {
                if (res.error != ScimRepoError::None || !res.group.has_value())
                {
                    (*sharedCb)(
                      mapRepoError(res.error == ScimRepoError::None ? ScimRepoError::Internal
                                                                    : res.error,
                                   res.detail));
                    return;
                }
                Json::Value details(Json::objectValue);
                details["display_name"] = res.group->displayName;
                details["member_count"] = static_cast<Json::UInt64>(res.group->members.size());
                self->emitAudit(actor,
                                fulla::common::observability::audit_events::kScimGroupUpdated,
                                "group", res.group->publicId, details);

                ScimHttpResult ok;
                ok.statusCode = 200;
                ok.body = ScimSchema::serializeGroup(*res.group, baseUrl);
                (*sharedCb)(std::move(ok));
            });
      });
}

void ScimService::patchGroup(const std::string &publicId,
                             const Json::Value &body,
                             const std::string &baseUrl,
                             const ScimActorContext &actor,
                             ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    std::vector<ScimPatchOp> ops;
    std::string parseErr;
    if (!ScimPatch::parseOperations(body, ops, parseErr))
    {
        (*sharedCb)(makeError(400, parseErr, "invalidSyntax"));
        return;
    }

    ScimGroupPatchPlan plan;
    std::string planErr;
    if (!ScimPatch::buildGroupPatchPlan(ops, plan, planErr))
    {
        (*sharedCb)(makeError(400, planErr, "invalidValue"));
        return;
    }

    auto self = shared_from_this();
    repo_->findGroupByPublicId(
      publicId, [self, plan = std::move(plan), baseUrl, actor, sharedCb](ScimGroupResult found) {
          if (found.error != ScimRepoError::None || !found.group.has_value())
          {
              (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : found.error,
                                       found.detail));
              return;
          }

          ScimGroupRecord updated = *found.group;
          const int32_t groupId = updated.internalId;
          const std::string gPublicId = updated.publicId;
          if (plan.displayName.has_value())
          {
              updated.displayName = *plan.displayName;
          }
          if (plan.clearExternalId)
          {
              updated.externalId.clear();
          }
          else if (plan.externalId.has_value())
          {
              updated.externalId = *plan.externalId;
          }

          std::optional<std::vector<std::string>> replaceMembersOpt;
          if (plan.replaceMembers)
          {
              replaceMembersOpt = plan.replacedMemberSubs;
          }

          auto finishAndReload = [self, gPublicId, baseUrl, actor, sharedCb]() {
              self->repo_->findGroupByPublicId(
                gPublicId, [self, baseUrl, actor, sharedCb](ScimGroupResult reloaded) {
                    if (reloaded.error != ScimRepoError::None || !reloaded.group.has_value())
                    {
                        (*sharedCb)(
                          mapRepoError(reloaded.error == ScimRepoError::None
                                         ? ScimRepoError::Internal
                                         : reloaded.error,
                                       reloaded.detail));
                        return;
                    }
                    Json::Value details(Json::objectValue);
                    details["display_name"] = reloaded.group->displayName;
                    details["member_count"] =
                      static_cast<Json::UInt64>(reloaded.group->members.size());
                    self->emitAudit(actor,
                                    fulla::common::observability::audit_events::kScimGroupUpdated,
                                    "group", reloaded.group->publicId, details);

                    ScimHttpResult ok;
                    ok.statusCode = 200;
                    ok.body = ScimSchema::serializeGroup(*reloaded.group, baseUrl);
                    (*sharedCb)(std::move(ok));
                });
          };

          auto stepRemove = [self, groupId, removeSubs = plan.removeMemberSubs, finishAndReload,
                             sharedCb]() {
              if (removeSubs.empty())
              {
                  finishAndReload();
                  return;
              }
              self->repo_->removeGroupMembers(
                groupId, removeSubs, [finishAndReload, sharedCb](ScimVoidResult rmRes) {
                    if (rmRes.error != ScimRepoError::None)
                    {
                        (*sharedCb)(mapRepoError(rmRes.error, rmRes.detail));
                        return;
                    }
                    finishAndReload();
                });
          };

          auto stepAdd = [self, groupId, addSubs = plan.addMemberSubs, stepRemove, sharedCb]() {
              if (addSubs.empty())
              {
                  stepRemove();
                  return;
              }
              self->repo_->addGroupMembers(
                groupId, addSubs, [stepRemove, sharedCb](ScimVoidResult addRes) {
                    if (addRes.error != ScimRepoError::None)
                    {
                        (*sharedCb)(mapRepoError(addRes.error, addRes.detail));
                        return;
                    }
                    stepRemove();
                });
          };

          self->repo_->updateGroup(
            updated, replaceMembersOpt, [stepAdd, sharedCb](ScimGroupResult updRes) {
                if (updRes.error != ScimRepoError::None)
                {
                    (*sharedCb)(mapRepoError(updRes.error, updRes.detail));
                    return;
                }
                stepAdd();
            });
      });
}

void ScimService::deleteGroup(const std::string &publicId,
                              const ScimActorContext &actor,
                              ResultCallback &&cb)
{
    auto sharedCb = std::make_shared<ResultCallback>(std::move(cb));
    auto self = shared_from_this();
    repo_->findGroupByPublicId(publicId, [self, actor, sharedCb](ScimGroupResult found) {
        if (found.error != ScimRepoError::None || !found.group.has_value())
        {
            (*sharedCb)(mapRepoError(found.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                        : found.error,
                                     found.detail));
            return;
        }
        const int32_t groupId = found.group->internalId;
        const std::string gPublicId = found.group->publicId;
        const std::string displayName = found.group->displayName;
        self->repo_->deleteGroup(
          groupId, [self, gPublicId, displayName, actor, sharedCb](ScimVoidResult del) {
              if (del.error != ScimRepoError::None)
              {
                  (*sharedCb)(mapRepoError(del.error, del.detail));
                  return;
              }
              Json::Value details(Json::objectValue);
              details["display_name"] = displayName;
              self->emitAudit(actor,
                              fulla::common::observability::audit_events::kScimGroupDeleted,
                              "group", gPublicId, details);

              ScimHttpResult noContent;
              noContent.statusCode = 204;
              noContent.noContent = true;
              (*sharedCb)(std::move(noContent));
          });
    });
}

}  // namespace fulla::identity
