#pragma once

// P2-6: In-memory implementation of fulla::identity::IScimRepository for unit
// tests and FULLA_MEMORY_TESTS_ONLY builds.

#include <fulla/identity/IScimRepository.h>

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace fulla::storage::memory
{

class MemoryScimRepository : public fulla::identity::IScimRepository
{
  public:
    MemoryScimRepository() = default;

    // Test helper to mark an internal user id as an admin for last-admin guard tests.
    void setAdminUserIds(std::set<int32_t> adminUserIds);

    void findUserByPublicSub(const std::string &publicSub, UserCallback &&cb) override;
    void listUsers(UserListCallback &&cb) override;
    void createUser(const fulla::identity::ScimUserRecord &record, UserCallback &&cb) override;
    void updateUser(const fulla::identity::ScimUserRecord &record, UserCallback &&cb) override;
    void softDeleteUser(int32_t internalUserId, VoidCallback &&cb) override;
    void isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb) override;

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

  private:
    fulla::identity::ScimUserRecord hydrateUserLocked(const fulla::identity::ScimUserRecord &u) const;
    fulla::identity::ScimGroupRecord hydrateGroupLocked(
      const fulla::identity::ScimGroupRecord &g) const;

    mutable std::mutex mutex_;
    int32_t nextUserId_ = 1;
    int32_t nextGroupId_ = 1;
    std::map<int32_t, fulla::identity::ScimUserRecord> users_;
    std::set<int32_t> deletedUsers_;
    std::set<int32_t> adminUsers_;
    std::map<int32_t, fulla::identity::ScimGroupRecord> groups_;
    std::map<int32_t, std::set<int32_t>> groupMembers_;
};

}  // namespace fulla::storage::memory
