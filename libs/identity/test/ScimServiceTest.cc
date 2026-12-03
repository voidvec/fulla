// ScimServiceTest.cc -- P2-6 SCIM 2.0 unit tests (Filter, Patch, Schema, Service).

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/common/ports/IUuidGenerator.h>
#include <fulla/identity/ScimFilter.h>
#include <fulla/identity/ScimPatch.h>
#include <fulla/identity/ScimSchema.h>
#include <fulla/identity/ScimService.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{

using namespace fulla::identity;
namespace ae = fulla::common::observability::audit_events;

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

class FakeCrypto : public fulla::common::ports::ICryptoProvider
{
  public:
    std::vector<unsigned char> sha256(const std::string &) override
    {
        return std::vector<unsigned char>(32, 0xAB);
    }
    std::string sha256Hex(const std::string &data) override
    {
        return "hex_" + std::to_string(data.size());
    }
    bool secureRandomBytes(unsigned char *buf, size_t len) override
    {
        for (size_t i = 0; i < len; ++i)
        {
            buf[i] = static_cast<unsigned char>((i + 7) & 0xFF);
        }
        return true;
    }
    std::string base64UrlEncode(const unsigned char *, size_t len) override
    {
        return "b64_" + std::to_string(len);
    }
    std::string base64UrlEncode(const std::string &data) override
    {
        return "b64_" + data;
    }
    std::vector<unsigned char> base64UrlDecode(const std::string &) override
    {
        return {};
    }
    std::vector<unsigned char> hmacSha256(const std::string &, const std::string &) override
    {
        return std::vector<unsigned char>(32, 0xCD);
    }
    std::vector<unsigned char> pbkdf2HmacSha256(const std::string &,
                                                const std::string &,
                                                int,
                                                size_t keyLen) override
    {
        return std::vector<unsigned char>(keyLen, 0xEF);
    }
    std::vector<unsigned char> rsaSign(const std::string &,
                                       const std::string &,
                                       const std::string &) override
    {
        return {};
    }
};

class FakeUuidGen : public fulla::common::ports::IUuidGenerator
{
  public:
    std::string generate() override
    {
        return "00000000-0000-4000-8000-00000000000" + std::to_string(++counter_);
    }

  private:
    int counter_ = 0;
};

class FakeScimRepository : public IScimRepository
{
  public:
    std::set<int32_t> adminIds;

    void findUserByPublicSub(const std::string &publicSub, UserCallback &&cb) override
    {
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) == 0 && u.publicSub == publicSub)
            {
                cb({ScimRepoError::None, "", hydrateUser(u)});
                return;
            }
        }
        cb({ScimRepoError::NotFound, "User not found", std::nullopt});
    }

    void listUsers(UserListCallback &&cb) override
    {
        ScimUserListResult res;
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) == 0)
            {
                res.users.push_back(hydrateUser(u));
            }
        }
        cb(std::move(res));
    }

    void createUser(const ScimUserRecord &record, UserCallback &&cb) override
    {
        for (const auto &[id, u] : users_)
        {
            if (deletedUsers_.count(id) > 0)
                continue;
            if (u.username == record.username ||
                toLowerAscii(u.email) == toLowerAscii(record.email) ||
                (!record.externalId.empty() && u.externalId == record.externalId))
            {
                cb({ScimRepoError::Conflict, "Conflict", std::nullopt});
                return;
            }
        }
        ScimUserRecord copy = record;
        copy.internalId = nextUserId_++;
        copy.createdAt = "2026-12-03T00:00:00Z";
        copy.updatedAt = "2026-12-03T00:00:00Z";
        users_[copy.internalId] = copy;
        cb({ScimRepoError::None, "", hydrateUser(copy)});
    }

    void updateUser(const ScimUserRecord &record, UserCallback &&cb) override
    {
        auto it = users_.find(record.internalId);
        if (it == users_.end() || deletedUsers_.count(record.internalId) > 0)
        {
            cb({ScimRepoError::NotFound, "User not found", std::nullopt});
            return;
        }
        for (const auto &[id, u] : users_)
        {
            if (id == record.internalId || deletedUsers_.count(id) > 0)
                continue;
            if (u.username == record.username ||
                toLowerAscii(u.email) == toLowerAscii(record.email) ||
                (!record.externalId.empty() && u.externalId == record.externalId))
            {
                cb({ScimRepoError::Conflict, "Conflict", std::nullopt});
                return;
            }
        }
        ScimUserRecord copy = record;
        copy.createdAt = it->second.createdAt;
        copy.updatedAt = "2026-12-03T00:01:00Z";
        it->second = copy;
        cb({ScimRepoError::None, "", hydrateUser(copy)});
    }

    void softDeleteUser(int32_t internalUserId, VoidCallback &&cb) override
    {
        if (users_.count(internalUserId) == 0 || deletedUsers_.count(internalUserId) > 0)
        {
            cb({ScimRepoError::NotFound, "User not found"});
            return;
        }
        deletedUsers_.insert(internalUserId);
        for (auto &[gid, members] : groupMembers_)
        {
            members.erase(internalUserId);
        }
        cb({ScimRepoError::None, ""});
    }

    void isLastActiveAdmin(int32_t internalUserId, BoolCallback &&cb) override
    {
        if (adminIds.count(internalUserId) == 0)
        {
            cb(true, false);
            return;
        }
        int others = 0;
        for (int32_t aid : adminIds)
        {
            if (aid == internalUserId || deletedUsers_.count(aid) > 0)
                continue;
            auto it = users_.find(aid);
            if (it != users_.end() && it->second.active)
                ++others;
        }
        cb(true, others == 0);
    }

    void findGroupByPublicId(const std::string &publicId, GroupCallback &&cb) override
    {
        for (const auto &[id, g] : groups_)
        {
            if (g.publicId == publicId)
            {
                cb({ScimRepoError::None, "", hydrateGroup(g)});
                return;
            }
        }
        cb({ScimRepoError::NotFound, "Group not found", std::nullopt});
    }

    void listGroups(GroupListCallback &&cb) override
    {
        ScimGroupListResult res;
        for (const auto &[id, g] : groups_)
        {
            res.groups.push_back(hydrateGroup(g));
        }
        cb(std::move(res));
    }

    void createGroup(const ScimGroupRecord &record,
                     const std::vector<std::string> &memberPublicSubs,
                     GroupCallback &&cb) override
    {
        for (const auto &[id, g] : groups_)
        {
            if (g.displayName == record.displayName)
            {
                cb({ScimRepoError::Conflict, "Conflict", std::nullopt});
                return;
            }
        }
        std::set<int32_t> resolved;
        if (!resolveSubs(memberPublicSubs, resolved))
        {
            cb({ScimRepoError::InvalidReference, "Invalid member", std::nullopt});
            return;
        }
        ScimGroupRecord copy = record;
        copy.internalId = nextGroupId_++;
        copy.createdAt = "2026-12-03T00:00:00Z";
        copy.updatedAt = "2026-12-03T00:00:00Z";
        groups_[copy.internalId] = copy;
        groupMembers_[copy.internalId] = std::move(resolved);
        cb({ScimRepoError::None, "", hydrateGroup(copy)});
    }

    void updateGroup(const ScimGroupRecord &record,
                     const std::optional<std::vector<std::string>> &replaceMemberPublicSubs,
                     GroupCallback &&cb) override
    {
        auto it = groups_.find(record.internalId);
        if (it == groups_.end())
        {
            cb({ScimRepoError::NotFound, "Group not found", std::nullopt});
            return;
        }
        if (replaceMemberPublicSubs.has_value())
        {
            std::set<int32_t> resolved;
            if (!resolveSubs(*replaceMemberPublicSubs, resolved))
            {
                cb({ScimRepoError::InvalidReference, "Invalid member", std::nullopt});
                return;
            }
            groupMembers_[record.internalId] = std::move(resolved);
        }
        it->second.displayName = record.displayName;
        it->second.externalId = record.externalId;
        cb({ScimRepoError::None, "", hydrateGroup(it->second)});
    }

    void addGroupMembers(int32_t groupId,
                         const std::vector<std::string> &memberPublicSubs,
                         VoidCallback &&cb) override
    {
        std::set<int32_t> resolved;
        if (!resolveSubs(memberPublicSubs, resolved))
        {
            cb({ScimRepoError::InvalidReference, "Invalid member"});
            return;
        }
        groupMembers_[groupId].insert(resolved.begin(), resolved.end());
        cb({ScimRepoError::None, ""});
    }

    void removeGroupMembers(int32_t groupId,
                            const std::vector<std::string> &memberPublicSubs,
                            VoidCallback &&cb) override
    {
        for (const auto &sub : memberPublicSubs)
        {
            for (const auto &[uid, u] : users_)
            {
                if (u.publicSub == sub)
                    groupMembers_[groupId].erase(uid);
            }
        }
        cb({ScimRepoError::None, ""});
    }

    void deleteGroup(int32_t groupId, VoidCallback &&cb) override
    {
        if (groups_.erase(groupId) == 0)
        {
            cb({ScimRepoError::NotFound, "Group not found"});
            return;
        }
        groupMembers_.erase(groupId);
        cb({ScimRepoError::None, ""});
    }

  private:
    bool resolveSubs(const std::vector<std::string> &subs, std::set<int32_t> &out) const
    {
        for (const auto &sub : subs)
        {
            bool found = false;
            for (const auto &[uid, u] : users_)
            {
                if (deletedUsers_.count(uid) == 0 && u.publicSub == sub)
                {
                    out.insert(uid);
                    found = true;
                    break;
                }
            }
            if (!found)
                return false;
        }
        return true;
    }

    ScimUserRecord hydrateUser(const ScimUserRecord &u) const
    {
        ScimUserRecord copy = u;
        copy.groups.clear();
        for (const auto &[gid, members] : groupMembers_)
        {
            if (members.count(u.internalId) > 0)
            {
                auto git = groups_.find(gid);
                if (git != groups_.end())
                    copy.groups.push_back({git->second.publicId, git->second.displayName});
            }
        }
        return copy;
    }

    ScimGroupRecord hydrateGroup(const ScimGroupRecord &g) const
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
                    copy.members.push_back(
                      {uid, uit->second.publicSub, uit->second.displayName, uit->second.username});
                }
            }
        }
        return copy;
    }

    int32_t nextUserId_ = 1;
    int32_t nextGroupId_ = 1;
    std::map<int32_t, ScimUserRecord> users_;
    std::set<int32_t> deletedUsers_;
    std::map<int32_t, ScimGroupRecord> groups_;
    std::map<int32_t, std::set<int32_t>> groupMembers_;
};

}  // namespace

TEST(ScimFilterTest, ParsesAndEvaluatesCommonEntraAndOktaFilters)
{
    ScimUserRecord alice;
    alice.publicSub = "sub-1";
    alice.username = "alice@contoso.com";
    alice.email = "alice@contoso.com";
    alice.displayName = "Alice Engineer";
    alice.externalId = "entra-oid-001";
    alice.active = true;

    ScimFilter f;
    std::string err;

    ASSERT_TRUE(ScimFilter::parse("userName eq \"ALICE@contoso.com\"", f, err));
    EXPECT_TRUE(f.matchesUser(alice));

    ASSERT_TRUE(ScimFilter::parse(
      "externalId eq \"entra-oid-001\" and (active eq true or emails[type eq \"work\"].value sw \"bob\")",
      f, err));
    EXPECT_TRUE(f.matchesUser(alice));

    ASSERT_TRUE(ScimFilter::parse("not (displayName co \"Manager\")", f, err));
    EXPECT_TRUE(f.matchesUser(alice));

    ASSERT_TRUE(ScimFilter::parse("externalId pr and active eq false", f, err));
    EXPECT_FALSE(f.matchesUser(alice));

    EXPECT_FALSE(ScimFilter::parse("userName bogus \"x\"", f, err));
    EXPECT_FALSE(err.empty());

    // Deeply nested parentheses and repeated 'not' must be bounded (DoS guard)
    std::string deepParens(40, '(');
    deepParens += "active eq true";
    deepParens += std::string(40, ')');
    EXPECT_FALSE(ScimFilter::parse(deepParens, f, err));
    EXPECT_NE(err.find("maximum nesting depth"), std::string::npos);

    std::string deepNot;
    for (int i = 0; i < 40; ++i)
        deepNot += "not ";
    deepNot += "active eq true";
    EXPECT_FALSE(ScimFilter::parse(deepNot, f, err));
    EXPECT_NE(err.find("maximum nesting depth"), std::string::npos);
}

TEST(ScimPatchTest, HandlesEntraCapitalizedOpsAndOktaMemberFilterPaths)
{
    Json::Value userPatch(Json::objectValue);
    Json::Value ops(Json::arrayValue);
    {
        Json::Value op1(Json::objectValue);
        op1["op"] = "Replace";
        op1["path"] = "active";
        op1["value"] = "False";
        ops.append(op1);
    }
    {
        Json::Value op2(Json::objectValue);
        op2["op"] = "Replace";
        op2["path"] = "emails[type eq \"work\"].value";
        op2["value"] = "alice.new@contoso.com";
        ops.append(op2);
    }
    userPatch["Operations"] = ops;

    std::vector<ScimPatchOp> parsed;
    std::string err;
    ASSERT_TRUE(ScimPatch::parseOperations(userPatch, parsed, err));

    ScimUserRecord rec;
    rec.username = "alice";
    rec.email = "alice@contoso.com";
    rec.active = true;
    ASSERT_TRUE(ScimPatch::applyUserPatch(parsed, rec, err));
    EXPECT_FALSE(rec.active);
    EXPECT_EQ(rec.email, "alice.new@contoso.com");

    // Group PATCH with Okta-style members[value eq "..."] removal
    Json::Value groupPatch(Json::objectValue);
    Json::Value gOps(Json::arrayValue);
    {
        Json::Value op(Json::objectValue);
        op["op"] = "remove";
        op["path"] = "members[value eq \"sub-1\"]";
        gOps.append(op);
    }
    groupPatch["Operations"] = gOps;
    ASSERT_TRUE(ScimPatch::parseOperations(groupPatch, parsed, err));
    ScimGroupPatchPlan plan;
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan(parsed, plan, err));
    ASSERT_EQ(plan.removeMemberSubs.size(), 1U);
    EXPECT_EQ(plan.removeMemberSubs[0], "sub-1");
}

TEST(ScimServiceTest, FullJoinerMoverLeaverLifecycleWithDeprovisionAndAuditHooks)
{
    auto repo = std::make_shared<FakeScimRepository>();
    auto crypto = std::make_shared<FakeCrypto>();
    auto uuidGen = std::make_shared<FakeUuidGen>();

    std::vector<std::string> deprovisionedSubs;
    std::vector<std::string> auditActions;

    auto service = std::make_shared<ScimService>(
      repo, crypto, uuidGen,
      [&](int32_t, const std::string &sub) { deprovisionedSubs.push_back(sub); },
      [&](const fulla::common::observability::AuditEvent &ev) {
          auditActions.push_back(ev.action);
      });

    ScimActorContext actor;
    actor.actorType = "client";
    actor.actorId = "entra-scim-client";

    // 1. Joiner: create user
    Json::Value createBody(Json::objectValue);
    createBody["userName"] = "alice@contoso.com";
    createBody["externalId"] = "ext-alice";
    createBody["displayName"] = "Alice Joiner";
    createBody["active"] = true;

    ScimHttpResult createdUser;
    service->createUser(createBody, "https://auth.example.com", actor,
                        [&](ScimHttpResult r) { createdUser = std::move(r); });
    ASSERT_EQ(createdUser.statusCode, 201);
    const std::string aliceId = createdUser.body["id"].asString();
    ASSERT_FALSE(aliceId.empty());
    EXPECT_EQ(createdUser.location, "https://auth.example.com/scim/v2/Users/" + aliceId);

    // Duplicate userName returns 409 uniqueness
    ScimHttpResult dupRes;
    service->createUser(createBody, "https://auth.example.com", actor,
                        [&](ScimHttpResult r) { dupRes = std::move(r); });
    EXPECT_EQ(dupRes.statusCode, 409);
    EXPECT_EQ(dupRes.body["scimType"].asString(), "uniqueness");

    // 2. Group provisioning + membership
    Json::Value grpBody(Json::objectValue);
    grpBody["displayName"] = "Engineering";
    grpBody["externalId"] = "ext-eng";
    ScimHttpResult createdGroup;
    service->createGroup(grpBody, "https://auth.example.com", actor,
                         [&](ScimHttpResult r) { createdGroup = std::move(r); });
    ASSERT_EQ(createdGroup.statusCode, 201);
    const std::string groupId = createdGroup.body["id"].asString();

    Json::Value addMemberPatch(Json::objectValue);
    Json::Value addOps(Json::arrayValue);
    Json::Value addOp(Json::objectValue);
    addOp["op"] = "Add";
    addOp["path"] = "members";
    Json::Value membersArr(Json::arrayValue);
    Json::Value m1(Json::objectValue);
    m1["value"] = aliceId;
    membersArr.append(m1);
    addOp["value"] = membersArr;
    addOps.append(addOp);
    addMemberPatch["Operations"] = addOps;

    ScimHttpResult patchedGroup;
    service->patchGroup(groupId, addMemberPatch, "https://auth.example.com", actor,
                        [&](ScimHttpResult r) { patchedGroup = std::move(r); });
    ASSERT_EQ(patchedGroup.statusCode, 200);
    ASSERT_EQ(patchedGroup.body["members"].size(), 1U);
    EXPECT_EQ(patchedGroup.body["members"][0]["value"].asString(), aliceId);

    // Verify user back-reference to group
    ScimHttpResult fetchedUser;
    service->getUser(aliceId, "https://auth.example.com",
                     [&](ScimHttpResult r) { fetchedUser = std::move(r); });
    ASSERT_EQ(fetchedUser.statusCode, 200);
    ASSERT_EQ(fetchedUser.body["groups"].size(), 1U);
    EXPECT_EQ(fetchedUser.body["groups"][0]["value"].asString(), groupId);

    // 3. Mover + Leaver: deactivate user via PATCH active=false
    Json::Value leaverPatch(Json::objectValue);
    Json::Value lOps(Json::arrayValue);
    Json::Value lOp(Json::objectValue);
    lOp["op"] = "Replace";
    lOp["value"] = Json::Value(Json::objectValue);
    lOp["value"]["active"] = false;
    lOp["value"]["displayName"] = "Alice Leaver";
    lOps.append(lOp);
    leaverPatch["Operations"] = lOps;

    ScimHttpResult deprovRes;
    service->patchUser(aliceId, leaverPatch, "https://auth.example.com", actor,
                       [&](ScimHttpResult r) { deprovRes = std::move(r); });
    ASSERT_EQ(deprovRes.statusCode, 200);
    EXPECT_FALSE(deprovRes.body["active"].asBool());
    ASSERT_EQ(deprovisionedSubs.size(), 1U);
    EXPECT_EQ(deprovisionedSubs[0], aliceId);

    // 4. Last-active-admin guard blocks deprovisioning sole admin
    repo->adminIds.insert(1);
    Json::Value reenable(Json::objectValue);
    Json::Value rOps(Json::arrayValue);
    Json::Value rOp(Json::objectValue);
    rOp["op"] = "replace";
    rOp["path"] = "active";
    rOp["value"] = true;
    rOps.append(rOp);
    reenable["Operations"] = rOps;
    ScimHttpResult reenabledRes;
    service->patchUser(aliceId, reenable, "https://auth.example.com", actor,
                       [&](ScimHttpResult r) { reenabledRes = std::move(r); });
    ASSERT_EQ(reenabledRes.statusCode, 200);
    EXPECT_TRUE(reenabledRes.body["active"].asBool());

    ScimHttpResult blockedDeprov;
    service->patchUser(aliceId, leaverPatch, "https://auth.example.com", actor,
                       [&](ScimHttpResult r) { blockedDeprov = std::move(r); });
    EXPECT_EQ(blockedDeprov.statusCode, 409);

    // Remove admin status and verify DELETE soft-deletes user (204)
    repo->adminIds.clear();
    ScimHttpResult delRes;
    service->deleteUser(aliceId, actor, [&](ScimHttpResult r) { delRes = std::move(r); });
    EXPECT_EQ(delRes.statusCode, 204);
    EXPECT_TRUE(delRes.noContent);

    ScimHttpResult afterDel;
    service->getUser(aliceId, "https://auth.example.com",
                     [&](ScimHttpResult r) { afterDel = std::move(r); });
    EXPECT_EQ(afterDel.statusCode, 404);

    // Verify audit actions emitted
    EXPECT_NE(std::find(auditActions.begin(), auditActions.end(), ae::kScimUserProvisioned),
              auditActions.end());
    EXPECT_NE(std::find(auditActions.begin(), auditActions.end(), ae::kScimUserDeprovisioned),
              auditActions.end());
    EXPECT_NE(std::find(auditActions.begin(), auditActions.end(), ae::kScimUserDeleted),
              auditActions.end());
    EXPECT_NE(std::find(auditActions.begin(), auditActions.end(), ae::kScimGroupCreated),
              auditActions.end());
}
