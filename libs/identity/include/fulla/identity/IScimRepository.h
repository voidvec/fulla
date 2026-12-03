#pragma once

// P2-6: Framework-agnostic repository port for SCIM 2.0 provisioning
// (/scim/v2/Users and /scim/v2/Groups). Domain layer (libs/identity):
// zero Drogon/ORM dependencies.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fulla::identity
{

// Sentinel epoch (year ~2286) shared with UserAdminService to denote a
// permanently disabled/deprovisioned user account (SCIM active = false).
inline constexpr int64_t kScimLockedForeverSentinel = 9999999999LL;

enum class ScimRepoError
{
    None,
    NotFound,
    Conflict,
    InvalidReference,
    Internal
};

struct ScimGroupRef
{
    std::string publicId;
    std::string displayName;
};

struct ScimMemberRef
{
    int32_t internalUserId = 0;
    std::string userPublicSub;
    std::string displayName;
    std::string username;
};

struct ScimUserRecord
{
    int32_t internalId = 0;
    std::string publicSub;
    std::string username;
    std::string email;
    std::string displayName;
    std::string externalId;
    std::string passwordHash;
    std::string salt;
    bool active = true;
    int64_t lockedUntil = 0;
    bool emailVerified = false;
    std::string createdAt;
    std::string updatedAt;
    std::vector<ScimGroupRef> groups;
};

struct ScimGroupRecord
{
    int32_t internalId = 0;
    std::string publicId;
    std::string displayName;
    std::string externalId;
    std::optional<int32_t> orgId;
    std::string createdAt;
    std::string updatedAt;
    std::vector<ScimMemberRef> members;
};

struct ScimUserResult
{
    ScimRepoError error = ScimRepoError::None;
    std::string detail;
    std::optional<ScimUserRecord> user;
};

struct ScimUserListResult
{
    ScimRepoError error = ScimRepoError::None;
    std::string detail;
    std::vector<ScimUserRecord> users;
};

struct ScimGroupResult
{
    ScimRepoError error = ScimRepoError::None;
    std::string detail;
    std::optional<ScimGroupRecord> group;
};

struct ScimGroupListResult
{
    ScimRepoError error = ScimRepoError::None;
    std::string detail;
    std::vector<ScimGroupRecord> groups;
};

struct ScimVoidResult
{
    ScimRepoError error = ScimRepoError::None;
    std::string detail;
};

class IScimRepository
{
  public:
    virtual ~IScimRepository() = default;

    using UserCallback = std::function<void(ScimUserResult)>;
    using UserListCallback = std::function<void(ScimUserListResult)>;
    using GroupCallback = std::function<void(ScimGroupResult)>;
    using GroupListCallback = std::function<void(ScimGroupListResult)>;
    using VoidCallback = std::function<void(ScimVoidResult)>;
    using BoolCallback = std::function<void(bool ok, bool value)>;

    // ---- Users -------------------------------------------------------------
    virtual void findUserByPublicSub(const std::string &publicSub, UserCallback &&cb) = 0;
    virtual void listUsers(UserListCallback &&cb) = 0;
    virtual void createUser(const ScimUserRecord &record, UserCallback &&cb) = 0;
    virtual void updateUser(const ScimUserRecord &record, UserCallback &&cb) = 0;
    virtual void softDeleteUser(int32_t internalUserId, VoidCallback &&cb) = 0;
    virtual void isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb) = 0;

    // ---- Groups ------------------------------------------------------------
    virtual void findGroupByPublicId(const std::string &publicId, GroupCallback &&cb) = 0;
    virtual void listGroups(GroupListCallback &&cb) = 0;
    virtual void createGroup(const ScimGroupRecord &record,
                             const std::vector<std::string> &memberPublicSubs,
                             GroupCallback &&cb) = 0;
    virtual void updateGroup(const ScimGroupRecord &record,
                             const std::optional<std::vector<std::string>> &replaceMemberPublicSubs,
                             GroupCallback &&cb) = 0;
    virtual void addGroupMembers(int32_t groupId,
                                 const std::vector<std::string> &memberPublicSubs,
                                 VoidCallback &&cb) = 0;
    virtual void removeGroupMembers(int32_t groupId,
                                    const std::vector<std::string> &memberPublicSubs,
                                    VoidCallback &&cb) = 0;
    virtual void deleteGroup(int32_t groupId, VoidCallback &&cb) = 0;
};

}  // namespace fulla::identity
