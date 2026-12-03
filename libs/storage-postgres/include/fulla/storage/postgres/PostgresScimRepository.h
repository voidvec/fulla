#pragma once

// P2-6: Postgres implementation of fulla::identity::IScimRepository.
// Uses async callback + Mapper + Criteria strictly per .claude/rules/db-operations.md.

#include <fulla/identity/IScimRepository.h>

#include <drogon/orm/DbClient.h>

#include <memory>

namespace fulla::storage::postgres
{

class PostgresScimRepository
    : public fulla::identity::IScimRepository,
      public std::enable_shared_from_this<PostgresScimRepository>
{
  public:
    explicit PostgresScimRepository(::drogon::orm::DbClientPtr dbClient);

    // ---- Users -------------------------------------------------------------
    void findUserByPublicSub(const std::string &publicSub, UserCallback &&cb) override;
    void listUsers(UserListCallback &&cb) override;
    void createUser(const fulla::identity::ScimUserRecord &record, UserCallback &&cb) override;
    void updateUser(const fulla::identity::ScimUserRecord &record, UserCallback &&cb) override;
    void softDeleteUser(int32_t internalUserId, VoidCallback &&cb) override;
    void isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb) override;

    // ---- Groups ------------------------------------------------------------
    void findGroupByPublicId(const std::string &publicId, GroupCallback &&cb) override;
    void listGroups(GroupListCallback &&cb) override;
    void createGroup(const fulla::identity::ScimGroupRecord &record,
                     const std::vector<std::string> &memberPublicSubs,
                     GroupCallback &&cb) override;
    void updateGroup(const fulla::identity::ScimGroupRecord &record,
                     const std::optional<std::vector<std::string>> &replaceMemberPublicSubs,
                     GroupCallback &&cb) override;
    void addGroupMembers(int32_t groupId,
                         const std::vector<std::string> &memberPublicSubs,
                         VoidCallback &&cb) override;
    void removeGroupMembers(int32_t groupId,
                            const std::vector<std::string> &memberPublicSubs,
                            VoidCallback &&cb) override;
    void deleteGroup(int32_t groupId, VoidCallback &&cb) override;

    // Best-effort revocation of all OAuth2 access & refresh tokens owned by
    // the deprovisioned/deleted user (invoked by IdentityAssembly on Leaver).
    void revokeTokensForUser(const std::string &publicSub);

  private:
    void resolveUsersByPublicSubs(
      const std::vector<std::string> &publicSubs,
      std::function<void(fulla::identity::ScimRepoError,
                         std::string,
                         std::vector<int32_t>)> &&cb);

    void attachGroupsToUsers(std::vector<fulla::identity::ScimUserRecord> users,
                             std::shared_ptr<UserListCallback> sharedCb);

    void attachMembersToGroups(std::vector<fulla::identity::ScimGroupRecord> groups,
                               std::shared_ptr<GroupListCallback> sharedCb);

    ::drogon::orm::DbClientPtr db_;
};

}  // namespace fulla::storage::postgres
