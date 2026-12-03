#include <fulla/storage/memory/MemoryScimRepository.h>

#include <algorithm>
#include <cctype>

namespace fulla::storage::memory
{

namespace
{

using namespace fulla::identity;

std::string toLowerAscii(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
    {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

}  // namespace

void MemoryScimRepository::setAdminUserIds(std::set<int32_t> adminUserIds)
{
    std::lock_guard<std::mutex> lock(mutex_);
    adminUsers_ = std::move(adminUserIds);
}

ScimUserRecord MemoryScimRepository::hydrateUserLocked(const ScimUserRecord &u) const
{
    ScimUserRecord copy = u;
    copy.groups.clear();
    for (const auto &[gid, members] : groupMembers_)
    {
        if (members.count(u.internalId) > 0)
        {
            auto git = groups_.find(gid);
            if (git != groups_.end())
            {
                copy.groups.push_back({git->second.publicId, git->second.displayName});
            }
        }
    }
    return copy;
}

ScimGroupRecord MemoryScimRepository::hydrateGroupLocked(const ScimGroupRecord &g) const
{
    ScimGroupRecord copy = g;
    copy.members.clear();
    auto mit = groupMembers_.find(g.internalId);
    if (mit != groupMembers_.end())
    {
        for (int32_t uid : mit->second)
        {
            if (deletedUsers_.count(uid) > 0)
                continue;
            auto uit = users_.find(uid);
            if (uit != users_.end())
            {
                ScimMemberRef ref;
                ref.internalUserId = uid;
                ref.userPublicSub = uit->second.publicSub;
                ref.displayName = uit->second.displayName;
                ref.username = uit->second.username;
                copy.members.push_back(std::move(ref));
            }
        }
    }
    return copy;
}

void MemoryScimRepository::findUserByPublicSub(const std::string &publicSub, UserCallback &&cb)
{
    ScimUserResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) == 0 && u.publicSub == publicSub)
            {
                res.user = hydrateUserLocked(u);
                break;
            }
        }
        if (!res.user.has_value())
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "User not found";
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::listUsers(UserListCallback &&cb)
{
    ScimUserListResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) == 0)
            {
                res.users.push_back(hydrateUserLocked(u));
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::createUser(const ScimUserRecord &record, UserCallback &&cb)
{
    ScimUserResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) > 0)
                continue;
            if (u.username == record.username ||
                toLowerAscii(u.email) == toLowerAscii(record.email) ||
                (!record.externalId.empty() && u.externalId == record.externalId))
            {
                res.error = ScimRepoError::Conflict;
                res.detail = "User conflict on userName, email, or externalId";
                break;
            }
        }
        if (res.error == ScimRepoError::None)
        {
            ScimUserRecord copy = record;
            copy.internalId = nextUserId_++;
            copy.createdAt = "2026-12-03T00:00:00Z";
            copy.updatedAt = "2026-12-03T00:00:00Z";
            users_[copy.internalId] = copy;
            res.user = hydrateUserLocked(copy);
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::updateUser(const ScimUserRecord &record, UserCallback &&cb)
{
    ScimUserResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = users_.find(record.internalId);
        if (it == users_.end() || deletedUsers_.count(record.internalId) > 0)
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "User not found";
        }
        else
        {
            for (const auto &[id, u] : users_)
            {
                if (id == record.internalId || deletedUsers_.count(id) > 0)
                    continue;
                if (u.username == record.username ||
                    toLowerAscii(u.email) == toLowerAscii(record.email) ||
                    (!record.externalId.empty() && u.externalId == record.externalId))
                {
                    res.error = ScimRepoError::Conflict;
                    res.detail = "User conflict on userName, email, or externalId";
                    break;
                }
            }
            if (res.error == ScimRepoError::None)
            {
                ScimUserRecord copy = record;
                copy.createdAt = it->second.createdAt;
                copy.updatedAt = "2026-12-03T00:01:00Z";
                it->second = copy;
                res.user = hydrateUserLocked(copy);
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::softDeleteUser(int32_t internalUserId, VoidCallback &&cb)
{
    ScimVoidResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (users_.count(internalUserId) == 0 || deletedUsers_.count(internalUserId) > 0)
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "User not found";
        }
        else
        {
            deletedUsers_.insert(internalUserId);
            for (auto &[gid, members] : groupMembers_)
            {
                members.erase(internalUserId);
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb)
{
    bool lastAdmin = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (adminUsers_.count(internalUserId) > 0)
        {
            int others = 0;
            for (int32_t aid : adminUsers_)
            {
                if (aid == internalUserId || deletedUsers_.count(aid) > 0)
                    continue;
                auto it = users_.find(aid);
                if (it != users_.end() && it->second.active)
                {
                    ++others;
                }
            }
            lastAdmin = (others == 0);
        }
    }
    cb(true, lastAdmin);
}

void MemoryScimRepository::findGroupByPublicId(const std::string &publicId, GroupCallback &&cb)
{
    ScimGroupResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, g] : groups_)
        {
            if (g.publicId == publicId)
            {
                res.group = hydrateGroupLocked(g);
                break;
            }
        }
        if (!res.group.has_value())
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "Group not found";
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::listGroups(GroupListCallback &&cb)
{
    ScimGroupListResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, g] : groups_)
        {
            res.groups.push_back(hydrateGroupLocked(g));
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::createGroup(const ScimGroupRecord &record,
                                       const std::vector<std::string> &memberPublicSubs,
                                       GroupCallback &&cb)
{
    ScimGroupResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[id, g] : groups_)
        {
            if (g.displayName == record.displayName ||
                (!record.externalId.empty() && g.externalId == record.externalId))
            {
                res.error = ScimRepoError::Conflict;
                res.detail = "Group conflict on displayName or externalId";
                break;
            }
        }
        std::set<int32_t> resolvedIds;
        if (res.error == ScimRepoError::None)
        {
            for (const auto &sub : memberPublicSubs)
            {
                bool found = false;
                for (const auto &[uid, u] : users_)
                {
                    if (deletedUsers_.count(uid) == 0 && u.publicSub == sub)
                    {
                        resolvedIds.insert(uid);
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    res.error = ScimRepoError::InvalidReference;
                    res.detail = "Unknown member user ID: " + sub;
                    break;
                }
            }
        }
        if (res.error == ScimRepoError::None)
        {
            ScimGroupRecord copy = record;
            copy.internalId = nextGroupId_++;
            copy.createdAt = "2026-12-03T00:00:00Z";
            copy.updatedAt = "2026-12-03T00:00:00Z";
            groups_[copy.internalId] = copy;
            groupMembers_[copy.internalId] = std::move(resolvedIds);
            res.group = hydrateGroupLocked(copy);
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::updateGroup(
  const ScimGroupRecord &record,
  const std::optional<std::vector<std::string>> &replaceMemberPublicSubs,
  GroupCallback &&cb)
{
    ScimGroupResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = groups_.find(record.internalId);
        if (it == groups_.end())
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "Group not found";
        }
        else
        {
            for (const auto &[id, g] : groups_)
            {
                if (id == record.internalId)
                    continue;
                if (g.displayName == record.displayName ||
                    (!record.externalId.empty() && g.externalId == record.externalId))
                {
                    res.error = ScimRepoError::Conflict;
                    res.detail = "Group conflict on displayName or externalId";
                    break;
                }
            }
            std::set<int32_t> resolvedIds;
            if (res.error == ScimRepoError::None && replaceMemberPublicSubs.has_value())
            {
                for (const auto &sub : *replaceMemberPublicSubs)
                {
                    bool found = false;
                    for (const auto &[uid, u] : users_)
                    {
                        if (deletedUsers_.count(uid) == 0 && u.publicSub == sub)
                        {
                            resolvedIds.insert(uid);
                            found = true;
                            break;
                        }
                    }
                    if (!found)
                    {
                        res.error = ScimRepoError::InvalidReference;
                        res.detail = "Unknown member user ID: " + sub;
                        break;
                    }
                }
            }
            if (res.error == ScimRepoError::None)
            {
                it->second.displayName = record.displayName;
                it->second.externalId = record.externalId;
                it->second.updatedAt = "2026-12-03T00:01:00Z";
                if (replaceMemberPublicSubs.has_value())
                {
                    groupMembers_[record.internalId] = std::move(resolvedIds);
                }
                res.group = hydrateGroupLocked(it->second);
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::addGroupMembers(int32_t groupId,
                                           const std::vector<std::string> &memberPublicSubs,
                                           VoidCallback &&cb)
{
    ScimVoidResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (groups_.count(groupId) == 0)
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "Group not found";
        }
        else
        {
            std::vector<int32_t> ids;
            for (const auto &sub : memberPublicSubs)
            {
                bool found = false;
                for (const auto &[uid, u] : users_)
                {
                    if (deletedUsers_.count(uid) == 0 && u.publicSub == sub)
                    {
                        ids.push_back(uid);
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    res.error = ScimRepoError::InvalidReference;
                    res.detail = "Unknown member user ID: " + sub;
                    break;
                }
            }
            if (res.error == ScimRepoError::None)
            {
                auto &members = groupMembers_[groupId];
                for (int32_t uid : ids)
                {
                    members.insert(uid);
                }
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::removeGroupMembers(int32_t groupId,
                                              const std::vector<std::string> &memberPublicSubs,
                                              VoidCallback &&cb)
{
    ScimVoidResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto git = groupMembers_.find(groupId);
        if (git != groupMembers_.end())
        {
            for (const auto &sub : memberPublicSubs)
            {
                for (const auto &[uid, u] : users_)
                {
                    if (u.publicSub == sub)
                    {
                        git->second.erase(uid);
                    }
                }
            }
        }
    }
    cb(std::move(res));
}

void MemoryScimRepository::deleteGroup(int32_t groupId, VoidCallback &&cb)
{
    ScimVoidResult res;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (groups_.erase(groupId) == 0)
        {
            res.error = ScimRepoError::NotFound;
            res.detail = "Group not found";
        }
        else
        {
            groupMembers_.erase(groupId);
        }
    }
    cb(std::move(res));
}

}  // namespace fulla::storage::memory
