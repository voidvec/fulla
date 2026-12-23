// PostgresScimRepository.cc -- P2-6 SCIM 2.0 Postgres storage.
//
// All DB access uses async-callback Mapper + Criteria (.claude/rules/db-operations.md).
// No raw SQL, no single-query JOINs. Every Mapper construction (including nested
// callbacks) has its own try/catch and reports failure via the shared callback.

#include <fulla/storage/postgres/PostgresScimRepository.h>
#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/storage/postgres/models/Oauth2AccessTokens.h>
#include <fulla/storage/postgres/models/Oauth2RefreshTokens.h>
#include <fulla/storage/postgres/models/Roles.h>
#include <fulla/storage/postgres/models/ScimGroupMembers.h>
#include <fulla/storage/postgres/models/ScimGroups.h>
#include <fulla/storage/postgres/models/UserRoles.h>
#include <fulla/storage/postgres/models/Users.h>

#include <drogon/drogon.h>
#include <drogon/orm/Criteria.h>
#include <drogon/orm/Mapper.h>
#include <trantor/utils/Date.h>
#include <trantor/utils/Logger.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fulla::storage::postgres
{

namespace
{

using ::drogon::orm::CompareOperator;
using ::drogon::orm::Criteria;
using ::drogon::orm::DrogonDbException;
using ::drogon::orm::Mapper;
using ::drogon::orm::Result;
using drogon_model::fulla_db::Roles;
using drogon_model::fulla_db::ScimGroupMembers;
using drogon_model::fulla_db::ScimGroups;
using drogon_model::fulla_db::UserRoles;
using drogon_model::fulla_db::Users;
using namespace fulla::identity;

int64_t nowEpochSeconds()
{
    return static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch())
        .count());
}

void syncEmailBlindIndex(Users &row, const std::string &email)
{
    const char *rawKey =
      fulla::common::config::ConfigManager::getProcessEnv("FULLA_EMAIL_BLIND_INDEX_KEY");
    if (rawKey && rawKey[0] != '\0' && !email.empty())
    {
        if (auto key = fulla::common::crypto::decodeHexKey32(rawKey); key.has_value())
        {
            if (auto idx = fulla::common::crypto::computeEmailBlindIndex(*key, email);
                idx.has_value())
            {
                row.setEmailBlindIndex(*idx);
                return;
            }
        }
    }
    row.setEmailBlindIndexToNull();
}

std::string formatIso8601(const trantor::Date &d)
{
    if (d.microSecondsSinceEpoch() <= 0)
    {
        return "";
    }
    return d.toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ", false);
}

ScimUserRecord toUserRecord(const Users &row)
{
    ScimUserRecord r;
    r.internalId = row.getValueOfId();
    r.publicSub = row.getValueOfPublicSub();
    r.username = row.getValueOfUsername();
    r.email = row.getValueOfEmail();
    r.displayName = row.getValueOfDisplayName();
    r.externalId = row.getValueOfScimExternalId();
    r.passwordHash = row.getValueOfPasswordHash();
    r.salt = row.getValueOfSalt();
    r.lockedUntil = row.getValueOfLockedUntil();
    r.active = (r.lockedUntil < kScimLockedForeverSentinel);
    r.emailVerified = row.getValueOfEmailVerified();
    if (row.getCreatedAt())
    {
        r.createdAt = formatIso8601(*row.getCreatedAt());
    }
    if (row.getUpdatedAt())
    {
        r.updatedAt = formatIso8601(*row.getUpdatedAt());
    }
    return r;
}

ScimGroupRecord toGroupRecord(const ScimGroups &row)
{
    ScimGroupRecord r;
    r.internalId = row.getValueOfId();
    r.publicId = row.getValueOfPublicId();
    r.displayName = row.getValueOfDisplayName();
    r.externalId = row.getValueOfExternalId();
    if (row.getOrgId())
    {
        r.orgId = *row.getOrgId();
    }
    if (row.getCreatedAt())
    {
        r.createdAt = formatIso8601(*row.getCreatedAt());
    }
    if (row.getUpdatedAt())
    {
        r.updatedAt = formatIso8601(*row.getUpdatedAt());
    }
    return r;
}

// Locale-independent conflict classification using PG constraint names
// (Windows PG emits GBK messages so English substrings like "duplicate key"
// cannot be relied on).
bool isUniqueConstraintError(const std::string &msg)
{
    return msg.find("users_username_key") != std::string::npos ||
           msg.find("users_email_key") != std::string::npos ||
           msg.find("idx_users_email_unique") != std::string::npos ||
           msg.find("idx_users_public_sub") != std::string::npos ||
           msg.find("idx_users_scim_external_id_active") != std::string::npos ||
           msg.find("scim_groups_display_name_key") != std::string::npos ||
           msg.find("scim_groups_public_id_key") != std::string::npos ||
           msg.find("idx_scim_groups_external_id") != std::string::npos ||
           msg.find("uq_scim_group_members_group_user") != std::string::npos;
}

std::vector<std::string> dedupStrings(const std::vector<std::string> &in)
{
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto &s : in)
    {
        if (!s.empty() && seen.insert(s).second)
        {
            out.push_back(s);
        }
    }
    return out;
}

}  // namespace

PostgresScimRepository::PostgresScimRepository(::drogon::orm::DbClientPtr dbClient)
    : db_(std::move(dbClient))
{
}

void PostgresScimRepository::attachGroupsToUsers(std::vector<ScimUserRecord> users,
                                                 std::shared_ptr<UserListCallback> sharedCb)
{
    if (users.empty())
    {
        ScimUserListResult res;
        res.users = std::move(users);
        (*sharedCb)(std::move(res));
        return;
    }
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", {}});
        return;
    }

    std::vector<int32_t> userIds;
    userIds.reserve(users.size());
    for (const auto &u : users)
    {
        userIds.push_back(u.internalId);
    }

    auto db = db_;
    try
    {
        Mapper<ScimGroupMembers> gmMapper(db);
        gmMapper.findBy(
          Criteria(ScimGroupMembers::Cols::_user_id, CompareOperator::In, userIds),
          [db, users = std::move(users), sharedCb](std::vector<ScimGroupMembers> links) mutable {
              if (links.empty())
              {
                  ScimUserListResult ok;
                  ok.users = std::move(users);
                  (*sharedCb)(std::move(ok));
                  return;
              }
              std::set<int32_t> groupIdSet;
              for (const auto &l : links)
              {
                  groupIdSet.insert(l.getValueOfGroupId());
              }
              std::vector<int32_t> groupIds(groupIdSet.begin(), groupIdSet.end());
              try
              {
                  Mapper<ScimGroups> gMapper(db);
                  gMapper.findBy(
                    Criteria(ScimGroups::Cols::_id, CompareOperator::In, groupIds),
                    [users = std::move(users), links = std::move(links),
                     sharedCb](std::vector<ScimGroups> groupRows) mutable {
                        std::unordered_map<int32_t, ScimGroupRef> gMap;
                        for (const auto &g : groupRows)
                        {
                            gMap[g.getValueOfId()] = {g.getValueOfPublicId(),
                                                      g.getValueOfDisplayName()};
                        }
                        std::unordered_map<int32_t, std::vector<ScimGroupRef>> byUser;
                        for (const auto &l : links)
                        {
                            auto it = gMap.find(l.getValueOfGroupId());
                            if (it != gMap.end())
                            {
                                byUser[l.getValueOfUserId()].push_back(it->second);
                            }
                        }
                        for (auto &u : users)
                        {
                            auto it = byUser.find(u.internalId);
                            if (it != byUser.end())
                            {
                                u.groups = std::move(it->second);
                            }
                        }
                        ScimUserListResult ok;
                        ok.users = std::move(users);
                        (*sharedCb)(std::move(ok));
                    },
                    [sharedCb](const DrogonDbException &e) {
                        LOG_ERROR << "PostgresScimRepository::attachGroupsToUsers groups query: "
                                  << e.base().what();
                        (*sharedCb)({ScimRepoError::Internal, "Failed to load user groups", {}});
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "PostgresScimRepository::attachGroupsToUsers Mapper<ScimGroups>: "
                            << e.what();
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
              }
              catch (...)
              {
                  LOG_ERROR << "PostgresScimRepository::attachGroupsToUsers Mapper<ScimGroups> "
                               "unknown error";
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::attachGroupsToUsers links query: "
                        << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to load group memberships", {}});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::attachGroupsToUsers Mapper<ScimGroupMembers>: "
                  << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
    catch (...)
    {
        LOG_ERROR
          << "PostgresScimRepository::attachGroupsToUsers Mapper<ScimGroupMembers> unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
}

void PostgresScimRepository::attachMembersToGroups(std::vector<ScimGroupRecord> groups,
                                                   std::shared_ptr<GroupListCallback> sharedCb)
{
    if (groups.empty())
    {
        ScimGroupListResult res;
        res.groups = std::move(groups);
        (*sharedCb)(std::move(res));
        return;
    }
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", {}});
        return;
    }

    std::vector<int32_t> groupIds;
    groupIds.reserve(groups.size());
    for (const auto &g : groups)
    {
        groupIds.push_back(g.internalId);
    }

    auto db = db_;
    try
    {
        Mapper<ScimGroupMembers> gmMapper(db);
        gmMapper.findBy(
          Criteria(ScimGroupMembers::Cols::_group_id, CompareOperator::In, groupIds),
          [db, groups = std::move(groups), sharedCb](std::vector<ScimGroupMembers> links) mutable {
              if (links.empty())
              {
                  ScimGroupListResult ok;
                  ok.groups = std::move(groups);
                  (*sharedCb)(std::move(ok));
                  return;
              }
              std::set<int32_t> userIdSet;
              for (const auto &l : links)
              {
                  userIdSet.insert(l.getValueOfUserId());
              }
              std::vector<int32_t> userIds(userIdSet.begin(), userIdSet.end());
              try
              {
                  Mapper<Users> uMapper(db);
                  uMapper.findBy(
                    Criteria(Users::Cols::_id, CompareOperator::In, userIds) &&
                      Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
                    [groups = std::move(groups), links = std::move(links),
                     sharedCb](std::vector<Users> userRows) mutable {
                        std::unordered_map<int32_t, ScimMemberRef> uMap;
                        for (const auto &u : userRows)
                        {
                            ScimMemberRef ref;
                            ref.internalUserId = u.getValueOfId();
                            ref.userPublicSub = u.getValueOfPublicSub();
                            ref.displayName = u.getValueOfDisplayName();
                            ref.username = u.getValueOfUsername();
                            uMap[ref.internalUserId] = std::move(ref);
                        }
                        std::unordered_map<int32_t, std::vector<ScimMemberRef>> byGroup;
                        for (const auto &l : links)
                        {
                            auto it = uMap.find(l.getValueOfUserId());
                            if (it != uMap.end())
                            {
                                byGroup[l.getValueOfGroupId()].push_back(it->second);
                            }
                        }
                        for (auto &g : groups)
                        {
                            auto it = byGroup.find(g.internalId);
                            if (it != byGroup.end())
                            {
                                g.members = std::move(it->second);
                            }
                        }
                        ScimGroupListResult ok;
                        ok.groups = std::move(groups);
                        (*sharedCb)(std::move(ok));
                    },
                    [sharedCb](const DrogonDbException &e) {
                        LOG_ERROR << "PostgresScimRepository::attachMembersToGroups users query: "
                                  << e.base().what();
                        (*sharedCb)({ScimRepoError::Internal, "Failed to load group members", {}});
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "PostgresScimRepository::attachMembersToGroups Mapper<Users>: "
                            << e.what();
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
              }
              catch (...)
              {
                  LOG_ERROR
                    << "PostgresScimRepository::attachMembersToGroups Mapper<Users> unknown error";
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::attachMembersToGroups links query: "
                        << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to load group memberships", {}});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::attachMembersToGroups Mapper<ScimGroupMembers>: "
                  << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::attachMembersToGroups Mapper<ScimGroupMembers> "
                     "unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
}

void PostgresScimRepository::findUserByPublicSub(const std::string &publicSub, UserCallback &&cb)
{
    auto sharedCb = std::make_shared<UserCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    auto self = shared_from_this();
    try
    {
        Mapper<Users> mapper(db_);
        mapper.findBy(
          Criteria(Users::Cols::_public_sub, CompareOperator::EQ, publicSub) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [self, sharedCb](std::vector<Users> rows) {
              if (rows.empty())
              {
                  (*sharedCb)({ScimRepoError::NotFound, "User not found", std::nullopt});
                  return;
              }
              std::vector<ScimUserRecord> one;
              one.push_back(toUserRecord(rows.front()));
              auto listCb = std::make_shared<UserListCallback>(
                [sharedCb](ScimUserListResult listRes) {
                    if (listRes.error != ScimRepoError::None || listRes.users.empty())
                    {
                        (*sharedCb)({listRes.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : listRes.error,
                                     listRes.detail, std::nullopt});
                        return;
                    }
                    (*sharedCb)({ScimRepoError::None, "", std::move(listRes.users.front())});
                });
              self->attachGroupsToUsers(std::move(one), listCb);
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::findUserByPublicSub: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to query user", std::nullopt});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::findUserByPublicSub Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::findUserByPublicSub Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
}

void PostgresScimRepository::listUsers(UserListCallback &&cb)
{
    auto sharedCb = std::make_shared<UserListCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", {}});
        return;
    }
    auto self = shared_from_this();
    try
    {
        Mapper<Users> mapper(db_);
        mapper.orderBy(Users::Cols::_id)
          .findBy(
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
            [self, sharedCb](std::vector<Users> rows) {
                std::vector<ScimUserRecord> out;
                out.reserve(rows.size());
                for (const auto &r : rows)
                {
                    out.push_back(toUserRecord(r));
                }
                self->attachGroupsToUsers(std::move(out), sharedCb);
            },
            [sharedCb](const DrogonDbException &e) {
                LOG_ERROR << "PostgresScimRepository::listUsers: " << e.base().what();
                (*sharedCb)({ScimRepoError::Internal, "Failed to list users", {}});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::listUsers Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::listUsers Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
}

void PostgresScimRepository::createUser(const ScimUserRecord &record, UserCallback &&cb)
{
    auto sharedCb = std::make_shared<UserCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    Users row;
    row.setPublicSub(record.publicSub);
    row.setUsername(record.username);
    row.setEmail(record.email);
    syncEmailBlindIndex(row, record.email);
    row.setPasswordHash(record.passwordHash);
    row.setSalt(record.salt);
    row.setEmailVerified(record.emailVerified);
    row.setLockedUntil(record.lockedUntil);
    row.setFailedLoginCount(0);
    if (!record.displayName.empty())
    {
        row.setDisplayName(record.displayName);
    }
    if (!record.externalId.empty())
    {
        row.setScimExternalId(record.externalId);
    }
    row.setUpdatedAt(trantor::Date::now());

    try
    {
        Mapper<Users> mapper(db_);
        mapper.insert(
          row,
          [sharedCb](Users inserted) {
              (*sharedCb)({ScimRepoError::None, "", toUserRecord(inserted)});
          },
          [sharedCb](const DrogonDbException &e) {
              const std::string msg = e.base().what();
              if (isUniqueConstraintError(msg))
              {
                  (*sharedCb)({ScimRepoError::Conflict,
                               "User with the same userName, email, or externalId already exists",
                               std::nullopt});
                  return;
              }
              LOG_ERROR << "PostgresScimRepository::createUser: " << msg;
              (*sharedCb)({ScimRepoError::Internal, "Failed to create user", std::nullopt});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::createUser Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::createUser Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
}

void PostgresScimRepository::updateUser(const ScimUserRecord &record, UserCallback &&cb)
{
    auto sharedCb = std::make_shared<UserCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    auto self = shared_from_this();
    auto db = db_;
    try
    {
        Mapper<Users> mapper(db);
        mapper.findBy(
          Criteria(Users::Cols::_id, CompareOperator::EQ, record.internalId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [self, db, record, sharedCb](std::vector<Users> rows) {
              if (rows.empty())
              {
                  (*sharedCb)({ScimRepoError::NotFound, "User not found", std::nullopt});
                  return;
              }
              Users row = rows.front();
              row.setUsername(record.username);
              row.setEmail(record.email);
              syncEmailBlindIndex(row, record.email);
              if (record.displayName.empty())
              {
                  row.setDisplayNameToNull();
              }
              else
              {
                  row.setDisplayName(record.displayName);
              }
              if (record.externalId.empty())
              {
                  row.setScimExternalIdToNull();
              }
              else
              {
                  row.setScimExternalId(record.externalId);
              }
              row.setLockedUntil(record.lockedUntil);
              if (record.active)
              {
                  row.setFailedLoginCount(0);
              }
              row.setUpdatedAt(trantor::Date::now());

              try
              {
                  Mapper<Users> updateMapper(db);
                  updateMapper.update(
                    row,
                    [self, pubSub = row.getValueOfPublicSub(), sharedCb](const size_t) {
                        self->findUserByPublicSub(pubSub, [sharedCb](ScimUserResult r) {
                            (*sharedCb)(std::move(r));
                        });
                    },
                    [sharedCb](const DrogonDbException &e) {
                        const std::string msg = e.base().what();
                        if (isUniqueConstraintError(msg))
                        {
                            (*sharedCb)({ScimRepoError::Conflict,
                                         "User conflict on userName, email, or externalId",
                                         std::nullopt});
                            return;
                        }
                        LOG_ERROR << "PostgresScimRepository::updateUser: " << msg;
                        (*sharedCb)({ScimRepoError::Internal, "Failed to update user",
                                     std::nullopt});
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "PostgresScimRepository::updateUser updateMapper: " << e.what();
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
              }
              catch (...)
              {
                  LOG_ERROR << "PostgresScimRepository::updateUser updateMapper unknown error";
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::updateUser findBy: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to load user", std::nullopt});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::updateUser Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::updateUser Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
}

void PostgresScimRepository::softDeleteUser(int32_t internalUserId, VoidCallback &&cb)
{
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable"});
        return;
    }
    auto db = db_;
    try
    {
        Mapper<Users> mapper(db);
        mapper.findBy(
          Criteria(Users::Cols::_id, CompareOperator::EQ, internalUserId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [db, internalUserId, sharedCb](std::vector<Users> rows) {
              if (rows.empty())
              {
                  (*sharedCb)({ScimRepoError::NotFound, "User not found"});
                  return;
              }
              Users row = rows.front();
              row.setDeletedAt(trantor::Date::now());
              row.setLockedUntil(kScimLockedForeverSentinel);
              row.setUpdatedAt(trantor::Date::now());

              try
              {
                  Mapper<Users> updateMapper(db);
                  updateMapper.update(
                    row,
                    [db, internalUserId, sharedCb](const size_t) {
                        // Clean up SCIM group memberships for the soft-deleted user.
                        try
                        {
                            Mapper<ScimGroupMembers> gmMapper(db);
                            gmMapper.deleteBy(
                              Criteria(ScimGroupMembers::Cols::_user_id, CompareOperator::EQ,
                                       internalUserId),
                              [sharedCb](const size_t) {
                                  (*sharedCb)({ScimRepoError::None, ""});
                              },
                              [sharedCb](const DrogonDbException &e) {
                                  LOG_WARN << "PostgresScimRepository::softDeleteUser membership "
                                              "cleanup failed: "
                                           << e.base().what();
                                  (*sharedCb)({ScimRepoError::None, ""});
                              });
                        }
                        catch (...)
                        {
                            (*sharedCb)({ScimRepoError::None, ""});
                        }
                    },
                    [sharedCb](const DrogonDbException &e) {
                        LOG_ERROR << "PostgresScimRepository::softDeleteUser update: "
                                  << e.base().what();
                        (*sharedCb)({ScimRepoError::Internal, "Failed to delete user"});
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "PostgresScimRepository::softDeleteUser updateMapper: " << e.what();
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
              }
              catch (...)
              {
                  LOG_ERROR << "PostgresScimRepository::softDeleteUser updateMapper unknown error";
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::softDeleteUser findBy: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to query user"});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::softDeleteUser Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::softDeleteUser Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
    }
}

void PostgresScimRepository::isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb)
{
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)(false, false);
        return;
    }
    auto db = db_;
    try
    {
        Mapper<Roles> roleMapper(db);
        roleMapper.findBy(
          Criteria(Roles::Cols::_name, CompareOperator::EQ, std::string("admin")),
          [db, internalUserId, sharedCb](std::vector<Roles> roleRows) {
              if (roleRows.empty())
              {
                  (*sharedCb)(true, false);
                  return;
              }
              const int32_t adminRoleId = roleRows.front().getValueOfId();
              try
              {
                  Mapper<UserRoles> urMapper(db);
                  urMapper.findBy(
                    Criteria(UserRoles::Cols::_role_id, CompareOperator::EQ, adminRoleId),
                    [db, internalUserId, sharedCb](std::vector<UserRoles> assignments) {
                        bool targetIsAdmin = false;
                        std::vector<int32_t> adminUserIds;
                        adminUserIds.reserve(assignments.size());
                        for (const auto &a : assignments)
                        {
                            const int32_t uid = a.getValueOfUserId();
                            adminUserIds.push_back(uid);
                            if (uid == internalUserId)
                            {
                                targetIsAdmin = true;
                            }
                        }
                        if (!targetIsAdmin)
                        {
                            (*sharedCb)(true, false);
                            return;
                        }
                        try
                        {
                            Mapper<Users> uMapper(db);
                            uMapper.findBy(
                              Criteria(Users::Cols::_id, CompareOperator::In, adminUserIds) &&
                                Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
                              [internalUserId, sharedCb](std::vector<Users> adminUsers) {
                                  const int64_t now = nowEpochSeconds();
                                  int activeOtherAdmins = 0;
                                  for (const auto &u : adminUsers)
                                  {
                                      if (u.getValueOfId() == internalUserId)
                                      {
                                          continue;
                                      }
                                      if (u.getValueOfLockedUntil() <= now)
                                      {
                                          ++activeOtherAdmins;
                                      }
                                  }
                                  (*sharedCb)(true, activeOtherAdmins == 0);
                              },
                              [sharedCb](const DrogonDbException &e) {
                                  LOG_ERROR << "PostgresScimRepository::isLastActiveAdmin users: "
                                            << e.base().what();
                                  (*sharedCb)(false, false);
                              });
                        }
                        catch (...)
                        {
                            (*sharedCb)(false, false);
                        }
                    },
                    [sharedCb](const DrogonDbException &e) {
                        LOG_ERROR << "PostgresScimRepository::isLastActiveAdmin user_roles: "
                                  << e.base().what();
                        (*sharedCb)(false, false);
                    });
              }
              catch (...)
              {
                  (*sharedCb)(false, false);
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::isLastActiveAdmin roles: " << e.base().what();
              (*sharedCb)(false, false);
          });
    }
    catch (...)
    {
        (*sharedCb)(false, false);
    }
}

void PostgresScimRepository::resolveUsersByPublicSubs(
  const std::vector<std::string> &publicSubs,
  std::function<void(ScimRepoError, std::string, std::vector<int32_t>)> &&cb)
{
    using ResolveCb = std::function<void(ScimRepoError, std::string, std::vector<int32_t>)>;
    auto sharedCb = std::make_shared<ResolveCb>(std::move(cb));
    auto uniqueSubs = dedupStrings(publicSubs);
    if (uniqueSubs.empty())
    {
        (*sharedCb)(ScimRepoError::None, "", {});
        return;
    }
    if (!db_)
    {
        (*sharedCb)(ScimRepoError::Internal, "Database client unavailable", {});
        return;
    }
    try
    {
        Mapper<Users> uMapper(db_);
        uMapper.findBy(
          Criteria(Users::Cols::_public_sub, CompareOperator::In, uniqueSubs) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [uniqueSubs, sharedCb](std::vector<Users> rows) {
              if (rows.size() != uniqueSubs.size())
              {
                  (*sharedCb)(ScimRepoError::InvalidReference,
                              "One or more member user IDs do not exist", {});
                  return;
              }
              std::vector<int32_t> ids;
              ids.reserve(rows.size());
              for (const auto &r : rows)
              {
                  ids.push_back(r.getValueOfId());
              }
              (*sharedCb)(ScimRepoError::None, "", std::move(ids));
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::resolveUsersByPublicSubs: " << e.base().what();
              (*sharedCb)(ScimRepoError::Internal, "Failed to resolve group members", {});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::resolveUsersByPublicSubs Mapper: " << e.what();
        (*sharedCb)(ScimRepoError::Internal, "Database unavailable", {});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::resolveUsersByPublicSubs Mapper unknown error";
        (*sharedCb)(ScimRepoError::Internal, "Database unavailable", {});
    }
}

void PostgresScimRepository::findGroupByPublicId(const std::string &publicId, GroupCallback &&cb)
{
    auto sharedCb = std::make_shared<GroupCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    auto self = shared_from_this();
    try
    {
        Mapper<ScimGroups> mapper(db_);
        mapper.findBy(
          Criteria(ScimGroups::Cols::_public_id, CompareOperator::EQ, publicId),
          [self, sharedCb](std::vector<ScimGroups> rows) {
              if (rows.empty())
              {
                  (*sharedCb)({ScimRepoError::NotFound, "Group not found", std::nullopt});
                  return;
              }
              std::vector<ScimGroupRecord> one;
              one.push_back(toGroupRecord(rows.front()));
              auto listCb = std::make_shared<GroupListCallback>(
                [sharedCb](ScimGroupListResult listRes) {
                    if (listRes.error != ScimRepoError::None || listRes.groups.empty())
                    {
                        (*sharedCb)({listRes.error == ScimRepoError::None ? ScimRepoError::NotFound
                                                                          : listRes.error,
                                     listRes.detail, std::nullopt});
                        return;
                    }
                    (*sharedCb)({ScimRepoError::None, "", std::move(listRes.groups.front())});
                });
              self->attachMembersToGroups(std::move(one), listCb);
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::findGroupByPublicId: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to query group", std::nullopt});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::findGroupByPublicId Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::findGroupByPublicId Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
    }
}

void PostgresScimRepository::listGroups(GroupListCallback &&cb)
{
    auto sharedCb = std::make_shared<GroupListCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", {}});
        return;
    }
    auto self = shared_from_this();
    try
    {
        Mapper<ScimGroups> mapper(db_);
        mapper.orderBy(ScimGroups::Cols::_id)
          .findAll(
            [self, sharedCb](std::vector<ScimGroups> rows) {
                std::vector<ScimGroupRecord> out;
                out.reserve(rows.size());
                for (const auto &r : rows)
                {
                    out.push_back(toGroupRecord(r));
                }
                self->attachMembersToGroups(std::move(out), sharedCb);
            },
            [sharedCb](const DrogonDbException &e) {
                LOG_ERROR << "PostgresScimRepository::listGroups: " << e.base().what();
                (*sharedCb)({ScimRepoError::Internal, "Failed to list groups", {}});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::listGroups Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::listGroups Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable", {}});
    }
}

void PostgresScimRepository::createGroup(const ScimGroupRecord &record,
                                         const std::vector<std::string> &memberPublicSubs,
                                         GroupCallback &&cb)
{
    auto sharedCb = std::make_shared<GroupCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    auto self = shared_from_this();
    auto db = db_;
    resolveUsersByPublicSubs(
      memberPublicSubs,
      [self, db, record, sharedCb](ScimRepoError err, std::string detail,
                                   std::vector<int32_t> memberIds) {
          if (err != ScimRepoError::None)
          {
              (*sharedCb)({err, std::move(detail), std::nullopt});
              return;
          }
          ScimGroups row;
          row.setPublicId(record.publicId);
          row.setDisplayName(record.displayName);
          if (!record.externalId.empty())
          {
              row.setExternalId(record.externalId);
          }
          if (record.orgId.has_value())
          {
              row.setOrgId(*record.orgId);
          }
          row.setUpdatedAt(trantor::Date::now());

          try
          {
              Mapper<ScimGroups> gMapper(db);
              gMapper.insert(
                row,
                [self, db, memberIds = std::move(memberIds), sharedCb](ScimGroups inserted) {
                    const int32_t groupId = inserted.getValueOfId();
                    const std::string pubId = inserted.getValueOfPublicId();
                    if (memberIds.empty())
                    {
                        (*sharedCb)({ScimRepoError::None, "", toGroupRecord(inserted)});
                        return;
                    }
                    auto remaining = std::make_shared<std::atomic<size_t>>(memberIds.size());
                    auto failed = std::make_shared<std::atomic<bool>>(false);
                    for (int32_t uid : memberIds)
                    {
                        ScimGroupMembers gm;
                        gm.setGroupId(groupId);
                        gm.setUserId(uid);
                        try
                        {
                            Mapper<ScimGroupMembers> gmMapper(db);
                            gmMapper.insert(
                              gm,
                              [self, pubId, remaining, failed, sharedCb](const ScimGroupMembers &) {
                                  if (failed->load(std::memory_order_acquire))
                                      return;
                                  if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
                                  {
                                      self->findGroupByPublicId(
                                        pubId,
                                        [sharedCb](ScimGroupResult r) { (*sharedCb)(std::move(r)); });
                                  }
                              },
                              [failed, sharedCb](const DrogonDbException &e) {
                                  if (failed->exchange(true, std::memory_order_acq_rel))
                                      return;
                                  LOG_ERROR << "PostgresScimRepository::createGroup insert member: "
                                            << e.base().what();
                                  (*sharedCb)({ScimRepoError::Internal,
                                               "Failed to add group members", std::nullopt});
                              });
                        }
                        catch (...)
                        {
                            if (!failed->exchange(true, std::memory_order_acq_rel))
                            {
                                (*sharedCb)({ScimRepoError::Internal, "Database unavailable",
                                             std::nullopt});
                            }
                            return;
                        }
                    }
                },
                [sharedCb](const DrogonDbException &e) {
                    const std::string msg = e.base().what();
                    if (isUniqueConstraintError(msg))
                    {
                        (*sharedCb)({ScimRepoError::Conflict,
                                     "Group with the same displayName or externalId already exists",
                                     std::nullopt});
                        return;
                    }
                    LOG_ERROR << "PostgresScimRepository::createGroup: " << msg;
                    (*sharedCb)({ScimRepoError::Internal, "Failed to create group", std::nullopt});
                });
          }
          catch (const std::exception &e)
          {
              LOG_ERROR << "PostgresScimRepository::createGroup Mapper: " << e.what();
              (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
          }
          catch (...)
          {
              LOG_ERROR << "PostgresScimRepository::createGroup Mapper unknown error";
              (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
          }
      });
}

void PostgresScimRepository::updateGroup(
  const ScimGroupRecord &record,
  const std::optional<std::vector<std::string>> &replaceMemberPublicSubs,
  GroupCallback &&cb)
{
    auto sharedCb = std::make_shared<GroupCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable", std::nullopt});
        return;
    }
    auto self = shared_from_this();
    auto db = db_;

    auto proceed = [self, db, record, replaceMemberPublicSubs,
                    sharedCb](std::vector<int32_t> newMemberIds) {
        try
        {
            Mapper<ScimGroups> mapper(db);
            mapper.findBy(
              Criteria(ScimGroups::Cols::_id, CompareOperator::EQ, record.internalId),
              [self, db, record, replaceMembers = replaceMemberPublicSubs.has_value(),
               newMemberIds = std::move(newMemberIds),
               sharedCb](std::vector<ScimGroups> rows) mutable {
                  if (rows.empty())
                  {
                      (*sharedCb)({ScimRepoError::NotFound, "Group not found", std::nullopt});
                      return;
                  }
                  ScimGroups row = rows.front();
                  row.setDisplayName(record.displayName);
                  if (record.externalId.empty())
                  {
                      row.setExternalIdToNull();
                  }
                  else
                  {
                      row.setExternalId(record.externalId);
                  }
                  row.setUpdatedAt(trantor::Date::now());

                  try
                  {
                      Mapper<ScimGroups> updateMapper(db);
                      updateMapper.update(
                        row,
                        [self, db, groupId = row.getValueOfId(), pubId = row.getValueOfPublicId(),
                         replaceMembers, newMemberIds = std::move(newMemberIds),
                         sharedCb](const size_t) {
                            if (!replaceMembers)
                            {
                                self->findGroupByPublicId(
                                  pubId, [sharedCb](ScimGroupResult r) { (*sharedCb)(std::move(r)); });
                                return;
                            }
                            try
                            {
                                Mapper<ScimGroupMembers> delMapper(db);
                                delMapper.deleteBy(
                                  Criteria(ScimGroupMembers::Cols::_group_id, CompareOperator::EQ,
                                           groupId),
                                  [self, db, groupId, pubId, newMemberIds = std::move(newMemberIds),
                                   sharedCb](const size_t) {
                                      if (newMemberIds.empty())
                                      {
                                          self->findGroupByPublicId(
                                            pubId, [sharedCb](ScimGroupResult r) {
                                                (*sharedCb)(std::move(r));
                                            });
                                          return;
                                      }
                                      auto remaining =
                                        std::make_shared<std::atomic<size_t>>(newMemberIds.size());
                                      auto failed = std::make_shared<std::atomic<bool>>(false);
                                      for (int32_t uid : newMemberIds)
                                      {
                                          ScimGroupMembers gm;
                                          gm.setGroupId(groupId);
                                          gm.setUserId(uid);
                                          try
                                          {
                                              Mapper<ScimGroupMembers> insMapper(db);
                                              insMapper.insert(
                                                gm,
                                                [self, pubId, remaining, failed,
                                                 sharedCb](const ScimGroupMembers &) {
                                                    if (failed->load(std::memory_order_acquire))
                                                        return;
                                                    if (remaining->fetch_sub(
                                                          1, std::memory_order_acq_rel) == 1)
                                                    {
                                                        self->findGroupByPublicId(
                                                          pubId, [sharedCb](ScimGroupResult r) {
                                                              (*sharedCb)(std::move(r));
                                                          });
                                                    }
                                                },
                                                [failed, sharedCb](const DrogonDbException &e) {
                                                    if (failed->exchange(
                                                          true, std::memory_order_acq_rel))
                                                        return;
                                                    LOG_ERROR
                                                      << "PostgresScimRepository::updateGroup "
                                                         "insert member: "
                                                      << e.base().what();
                                                    (*sharedCb)({ScimRepoError::Internal,
                                                                 "Failed to update group members",
                                                                 std::nullopt});
                                                });
                                          }
                                          catch (...)
                                          {
                                              if (!failed->exchange(
                                                    true, std::memory_order_acq_rel))
                                              {
                                                  (*sharedCb)({ScimRepoError::Internal,
                                                               "Database unavailable",
                                                               std::nullopt});
                                              }
                                              return;
                                          }
                                      }
                                  },
                                  [sharedCb](const DrogonDbException &e) {
                                      LOG_ERROR
                                        << "PostgresScimRepository::updateGroup clear members: "
                                        << e.base().what();
                                      (*sharedCb)({ScimRepoError::Internal,
                                                   "Failed to replace group members",
                                                   std::nullopt});
                                  });
                            }
                            catch (...)
                            {
                                (*sharedCb)({ScimRepoError::Internal, "Database unavailable",
                                             std::nullopt});
                            }
                        },
                        [sharedCb](const DrogonDbException &e) {
                            const std::string msg = e.base().what();
                            if (isUniqueConstraintError(msg))
                            {
                                (*sharedCb)({ScimRepoError::Conflict,
                                             "Group displayName or externalId conflict",
                                             std::nullopt});
                                return;
                            }
                            LOG_ERROR << "PostgresScimRepository::updateGroup: " << msg;
                            (*sharedCb)({ScimRepoError::Internal, "Failed to update group",
                                         std::nullopt});
                        });
                  }
                  catch (...)
                  {
                      (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
                  }
              },
              [sharedCb](const DrogonDbException &e) {
                  LOG_ERROR << "PostgresScimRepository::updateGroup findBy: " << e.base().what();
                  (*sharedCb)({ScimRepoError::Internal, "Failed to load group", std::nullopt});
              });
        }
        catch (...)
        {
            (*sharedCb)({ScimRepoError::Internal, "Database unavailable", std::nullopt});
        }
    };

    if (replaceMemberPublicSubs.has_value())
    {
        resolveUsersByPublicSubs(
          *replaceMemberPublicSubs,
          [proceed, sharedCb](ScimRepoError err, std::string detail, std::vector<int32_t> ids) {
              if (err != ScimRepoError::None)
              {
                  (*sharedCb)({err, std::move(detail), std::nullopt});
                  return;
              }
              proceed(std::move(ids));
          });
    }
    else
    {
        proceed({});
    }
}

void PostgresScimRepository::addGroupMembers(int32_t groupId,
                                             const std::vector<std::string> &memberPublicSubs,
                                             VoidCallback &&cb)
{
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable"});
        return;
    }
    auto db = db_;
    resolveUsersByPublicSubs(
      memberPublicSubs,
      [db, groupId, sharedCb](ScimRepoError err, std::string detail,
                              std::vector<int32_t> userIds) {
          if (err != ScimRepoError::None)
          {
              (*sharedCb)({err, std::move(detail)});
              return;
          }
          if (userIds.empty())
          {
              (*sharedCb)({ScimRepoError::None, ""});
              return;
          }
          auto remaining = std::make_shared<std::atomic<size_t>>(userIds.size());
          auto failed = std::make_shared<std::atomic<bool>>(false);
          for (int32_t uid : userIds)
          {
              ScimGroupMembers gm;
              gm.setGroupId(groupId);
              gm.setUserId(uid);
              try
              {
                  Mapper<ScimGroupMembers> gmMapper(db);
                  gmMapper.insert(
                    gm,
                    [remaining, failed, sharedCb](const ScimGroupMembers &) {
                        if (failed->load(std::memory_order_acquire))
                            return;
                        if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
                        {
                            (*sharedCb)({ScimRepoError::None, ""});
                        }
                    },
                    [remaining, failed, sharedCb](const DrogonDbException &e) {
                        if (failed->load(std::memory_order_acquire))
                            return;
                        // SCIM PATCH add of an already-present member is idempotent.
                        if (isUniqueConstraintError(e.base().what()))
                        {
                            if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
                            {
                                (*sharedCb)({ScimRepoError::None, ""});
                            }
                            return;
                        }
                        if (failed->exchange(true, std::memory_order_acq_rel))
                            return;
                        LOG_ERROR << "PostgresScimRepository::addGroupMembers: "
                                  << e.base().what();
                        (*sharedCb)({ScimRepoError::Internal, "Failed to add group member"});
                    });
              }
              catch (...)
              {
                  if (!failed->exchange(true, std::memory_order_acq_rel))
                  {
                      (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
                  }
                  return;
              }
          }
      });
}

void PostgresScimRepository::removeGroupMembers(int32_t groupId,
                                                const std::vector<std::string> &memberPublicSubs,
                                                VoidCallback &&cb)
{
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable"});
        return;
    }
    auto uniqueSubs = dedupStrings(memberPublicSubs);
    if (uniqueSubs.empty())
    {
        (*sharedCb)({ScimRepoError::None, ""});
        return;
    }
    auto db = db_;
    try
    {
        Mapper<Users> uMapper(db);
        uMapper.findBy(
          Criteria(Users::Cols::_public_sub, CompareOperator::In, uniqueSubs),
          [db, groupId, sharedCb](std::vector<Users> rows) {
              if (rows.empty())
              {
                  (*sharedCb)({ScimRepoError::None, ""});
                  return;
              }
              std::vector<int32_t> uids;
              uids.reserve(rows.size());
              for (const auto &r : rows)
              {
                  uids.push_back(r.getValueOfId());
              }
              try
              {
                  Mapper<ScimGroupMembers> gmMapper(db);
                  gmMapper.deleteBy(
                    Criteria(ScimGroupMembers::Cols::_group_id, CompareOperator::EQ, groupId) &&
                      Criteria(ScimGroupMembers::Cols::_user_id, CompareOperator::In, uids),
                    [sharedCb](const size_t) { (*sharedCb)({ScimRepoError::None, ""}); },
                    [sharedCb](const DrogonDbException &e) {
                        LOG_ERROR << "PostgresScimRepository::removeGroupMembers: "
                                  << e.base().what();
                        (*sharedCb)({ScimRepoError::Internal, "Failed to remove group members"});
                    });
              }
              catch (...)
              {
                  (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
              }
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::removeGroupMembers users: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to resolve members for removal"});
          });
    }
    catch (...)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
    }
}

void PostgresScimRepository::deleteGroup(int32_t groupId, VoidCallback &&cb)
{
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    if (!db_)
    {
        (*sharedCb)({ScimRepoError::Internal, "Database client unavailable"});
        return;
    }
    try
    {
        Mapper<ScimGroups> mapper(db_);
        mapper.deleteBy(
          Criteria(ScimGroups::Cols::_id, CompareOperator::EQ, groupId),
          [sharedCb](const size_t deleted) {
              if (deleted == 0)
              {
                  (*sharedCb)({ScimRepoError::NotFound, "Group not found"});
                  return;
              }
              (*sharedCb)({ScimRepoError::None, ""});
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "PostgresScimRepository::deleteGroup: " << e.base().what();
              (*sharedCb)({ScimRepoError::Internal, "Failed to delete group"});
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "PostgresScimRepository::deleteGroup Mapper: " << e.what();
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
    }
    catch (...)
    {
        LOG_ERROR << "PostgresScimRepository::deleteGroup Mapper unknown error";
        (*sharedCb)({ScimRepoError::Internal, "Database unavailable"});
    }
}

void PostgresScimRepository::revokeTokensForUser(const std::string &publicSub)
{
    if (!db_ || publicSub.empty())
    {
        return;
    }
    const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    // #560: soft-revoke (preserve audit trail) matching BOTH public_sub and
    // legacy numeric internal id, and propagate revoked AT hashes to Redis
    // negative cache so cached introspection fails closed immediately.
    // Documented raw-SQL exemption (db-operations.md): UPDATE ... RETURNING.
    db_->execSqlAsync(
      "UPDATE oauth2_access_tokens SET revoked = true, revoked_at = $1 "
      "WHERE (revoked = false OR revoked IS NULL) "
      "AND (user_id = $2 OR user_id = (SELECT id::text FROM users WHERE public_sub = $2 LIMIT 1)) "
      "RETURNING token",
      [publicSub](const Result &r) {
          if (r.empty())
              return;
          try
          {
              auto redis = ::drogon::app().getRedisClient("default");
              if (!redis)
                  return;
              for (const auto &row : r)
              {
                  const std::string tokHash = row["token"].as<std::string>();
                  if (tokHash.empty())
                      continue;
                  const std::string negKey = "fulla:cache:token:revoked:" + tokHash;
                  const std::string accessKey = "fulla:cache:token:access:" + tokHash;
                  const std::string introspectKey = "fulla:cache:token:introspect:" + tokHash;
                  redis->execCommandAsync(
                    [](const ::drogon::nosql::RedisResult &) {},
                    [](const ::drogon::nosql::RedisException &) {},
                    "SET %s 1 EX 120",
                    negKey.c_str());
                  redis->execCommandAsync(
                    [](const ::drogon::nosql::RedisResult &) {},
                    [](const ::drogon::nosql::RedisException &) {},
                    "DEL %s %s",
                    accessKey.c_str(),
                    introspectKey.c_str());
              }
          }
          catch (...)
          {
              // Redis not configured in DB-only deployments; DB revocation already committed.
          }
      },
      [publicSub](const DrogonDbException &e) {
          LOG_WARN << "SCIM deprovision: access token revocation failed for " << publicSub
                   << ": " << e.base().what();
      },
      nowSecs,
      publicSub);
    db_->execSqlAsync(
      "UPDATE oauth2_refresh_tokens SET revoked = true, revoked_at = $1 "
      "WHERE (revoked = false OR revoked IS NULL) "
      "AND (user_id = $2 OR user_id = (SELECT id::text FROM users WHERE public_sub = $2 LIMIT 1))",
      [](const Result &) {},
      [publicSub](const DrogonDbException &e) {
          LOG_WARN << "SCIM deprovision: refresh token revocation failed for " << publicSub
                   << ": " << e.base().what();
      },
      nowSecs,
      publicSub);
}

}  // namespace fulla::storage::postgres
