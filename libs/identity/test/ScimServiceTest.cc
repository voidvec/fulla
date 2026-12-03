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
#include <functional>
#include <memory>
#include <optional>
#include <utility>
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


namespace
{
// Faults are local to one service and one repository operation invocation.
class ScriptedScimRepository : public FakeScimRepository
{
  public:
    std::string faultOperation;
    int faultCall = 1;
    ScimRepoError faultError = ScimRepoError::Internal;
    std::vector<std::string> trace;
    std::map<std::string, int> calls;
    std::optional<std::vector<ScimUserRecord>> userRows;
    std::optional<std::vector<ScimGroupRecord>> groupRows;
    bool guardOk = true;
    bool lastAdmin = false;
    bool deferFind = false;
    UserCallback pendingFind;
    std::optional<std::vector<std::string>> lastReplacement;

    bool hit(const std::string &operation)
    {
        trace.push_back(operation);
        return ++calls[operation] == faultCall && faultOperation == operation;
    }

    void findUserByPublicSub(const std::string &id, UserCallback &&cb) override
    {
        if (hit("findUser")) { cb({faultError, "", std::nullopt}); return; }
        if (deferFind) { pendingFind = std::move(cb); return; }
        FakeScimRepository::findUserByPublicSub(id, std::move(cb));
    }
    void listUsers(UserListCallback &&cb) override
    {
        if (hit("listUsers")) { cb({faultError, "", {}}); return; }
        if (userRows) { cb({ScimRepoError::None, "", *userRows}); return; }
        FakeScimRepository::listUsers(std::move(cb));
    }
    void listGroups(GroupListCallback &&cb) override
    {
        if (hit("listGroups")) { cb({faultError, "", {}}); return; }
        if (groupRows) { cb({ScimRepoError::None, "", *groupRows}); return; }
        FakeScimRepository::listGroups(std::move(cb));
    }
    void isLastActiveAdmin(int32_t, BoolCallback &&cb) override
    {
        hit("guard");
        cb(guardOk, lastAdmin);
    }
    void createUser(const ScimUserRecord &record, UserCallback &&cb) override
    {
        if (hit("createUser")) { cb({faultError, "", std::nullopt}); return; }
        FakeScimRepository::createUser(record, std::move(cb));
    }
    void updateUser(const ScimUserRecord &record, UserCallback &&cb) override
    {
        if (hit("updateUser")) { cb({faultError, "", std::nullopt}); return; }
        FakeScimRepository::updateUser(record, std::move(cb));
    }
    void softDeleteUser(int32_t id, VoidCallback &&cb) override
    {
        if (hit("deleteUser")) { cb({faultError, ""}); return; }
        FakeScimRepository::softDeleteUser(id, std::move(cb));
    }
    void findGroupByPublicId(const std::string &id, GroupCallback &&cb) override
    {
        if (hit("findGroup")) { cb({faultError, "", std::nullopt}); return; }
        FakeScimRepository::findGroupByPublicId(id, std::move(cb));
    }
    void createGroup(const ScimGroupRecord &record, const std::vector<std::string> &subs, GroupCallback &&cb) override
    {
        if (hit("createGroup")) { cb({faultError, "", std::nullopt}); return; }
        FakeScimRepository::createGroup(record, subs, std::move(cb));
    }
    void updateGroup(const ScimGroupRecord &record, const std::optional<std::vector<std::string>> &subs, GroupCallback &&cb) override
    {
        lastReplacement = subs;
        if (hit("updateGroup")) { cb({faultError, "", std::nullopt}); return; }
        FakeScimRepository::updateGroup(record, subs, std::move(cb));
    }
    void addGroupMembers(int32_t id, const std::vector<std::string> &subs, VoidCallback &&cb) override
    {
        if (hit("addMembers")) { cb({faultError, ""}); return; }
        FakeScimRepository::addGroupMembers(id, subs, std::move(cb));
    }
    void removeGroupMembers(int32_t id, const std::vector<std::string> &subs, VoidCallback &&cb) override
    {
        if (hit("removeMembers")) { cb({faultError, ""}); return; }
        FakeScimRepository::removeGroupMembers(id, subs, std::move(cb));
    }
    void deleteGroup(int32_t id, VoidCallback &&cb) override
    {
        if (hit("deleteGroup")) { cb({faultError, ""}); return; }
        FakeScimRepository::deleteGroup(id, std::move(cb));
    }
};

struct ScimServiceProbe
{
    std::shared_ptr<ScriptedScimRepository> repo = std::make_shared<ScriptedScimRepository>();
    std::vector<std::string> effects;
    std::shared_ptr<ScimService> service;
    ScimActorContext actor{"client", "coverage-client", "192.0.2.1", "coverage", "request-1"};
    std::string userId = "coverage-user";
    std::string groupId = "coverage-group";

    ScimServiceProbe()
    {
        ScimUserRecord user;
        user.publicSub = userId;
        user.username = "coverage@example.invalid";
        user.email = user.username;
        repo->FakeScimRepository::createUser(user, [](ScimUserResult r) {
            EXPECT_EQ(r.error, ScimRepoError::None);
            EXPECT_TRUE(r.user.has_value());
        });
        ScimGroupRecord group;
        group.publicId = groupId;
        group.displayName = "Coverage";
        repo->FakeScimRepository::createGroup(group, {userId}, [](ScimGroupResult r) {
            EXPECT_EQ(r.error, ScimRepoError::None);
            EXPECT_TRUE(r.group.has_value());
        });
        service = std::make_shared<ScimService>(
          repo, std::make_shared<FakeCrypto>(), std::make_shared<FakeUuidGen>(),
          [this](int32_t id, const std::string &sub) {
              EXPECT_EQ(id, 1);
              EXPECT_EQ(sub, userId);
              effects.push_back("deprovision");
              repo->trace.push_back("deprovision");
          },
          [this](const fulla::common::observability::AuditEvent &event) {
              EXPECT_EQ(event.outcome, "success");
              EXPECT_EQ(event.actorId, actor.actorId);
              effects.push_back("audit");
              repo->trace.push_back("audit");
          });
    }

    template <typename Invoke>
    ScimHttpResult call(Invoke invoke)
    {
        int completions = 0;
        std::optional<ScimHttpResult> result;
        invoke([&](ScimHttpResult value) {
            ++completions;
            result = std::move(value);
            repo->trace.push_back("complete");
        });
        EXPECT_EQ(completions, 1);
        EXPECT_TRUE(result.has_value());
        if (!result) { ScimHttpResult missing; missing.statusCode = -1; return missing; }
        return std::move(*result);
    }
};

Json::Value coverageUserBody(bool active = true)
{
    Json::Value body(Json::objectValue);
    body["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:User");
    body["userName"] = "coverage@example.invalid";
    body["active"] = active;
    body["displayName"] = "Updated";
    return body;
}
Json::Value coverageGroupBody()
{
    Json::Value body(Json::objectValue);
    body["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:Group");
    body["displayName"] = "Updated group";
    return body;
}
Json::Value coveragePatch(const std::string &operation, const std::string &path,
                          const Json::Value &value)
{
    Json::Value body(Json::objectValue), op(Json::objectValue);
    op["op"] = operation;
    op["path"] = path;
    if (operation != "remove") op["value"] = value;
    body["schemas"].append("urn:ietf:params:scim:api:messages:2.0:PatchOp");
    body["Operations"].append(op);
    return body;
}
Json::Value coverageMember(const std::string &id)
{
    Json::Value array(Json::arrayValue), member(Json::objectValue);
    member["value"] = id;
    array.append(member);
    return array;
}
}  // namespace

TEST(ScimServiceCoverageTest, ListsFilterBeforePagingAndClampOnlySupportedPositivePages)
{
    ScimServiceProbe p;
    p.repo->userRows.emplace();
    p.repo->groupRows.emplace();
    for (int i = 0; i < 201; ++i)
    {
        ScimUserRecord user;
        user.publicSub = "u-" + std::to_string(i);
        user.username = (i < 2 ? "selected-" : "other-") + std::to_string(i);
        p.repo->userRows->push_back(user);
        ScimGroupRecord group;
        group.publicId = "g-" + std::to_string(i);
        group.displayName = user.username;
        p.repo->groupRows->push_back(group);
    }
    for (bool groups : {false, true})
    {
        SCOPED_TRACE(groups);
        auto list = [&](const std::string &filter, int start, int count) {
            return p.call([&](ScimService::ResultCallback cb) {
                if (groups) p.service->listGroups(filter, start, count, "https://issuer/", std::move(cb));
                else p.service->listUsers(filter, start, count, "https://issuer/", std::move(cb));
            });
        };
        auto result = list(groups ? "displayName sw \"selected\"" : "userName sw \"selected\"", 2, 1);
        EXPECT_EQ(result.statusCode, 200);
        EXPECT_EQ(result.body["totalResults"].asUInt64(), 2U);
        ASSERT_EQ(result.body["Resources"].size(), 1U);
        EXPECT_EQ(result.body["Resources"][0]["id"].asString(), groups ? "g-1" : "u-1");
        result = list("", -1, 201);
        EXPECT_EQ(result.body["startIndex"].asUInt64(), 1U);
        EXPECT_EQ(result.body["itemsPerPage"].asUInt64(), 200U);
        result = list("", 300, 1);
        EXPECT_EQ(result.body["totalResults"].asUInt64(), 201U);
        EXPECT_TRUE(result.body["Resources"].empty());
        p.repo->trace.clear();
        result = list("(", 1, 1);
        EXPECT_EQ(result.statusCode, 400);
        EXPECT_EQ(result.body["scimType"].asString(), "invalidFilter");
        EXPECT_EQ(p.repo->trace, std::vector<std::string>{"complete"});
    }
}

TEST(ScimServiceCoverageTest, RepositoryErrorsMapToProtocolErrorsWithoutSuccessEffects)
{
    const std::vector<std::pair<ScimRepoError, int>> errors = {
      {ScimRepoError::NotFound, 404}, {ScimRepoError::Conflict, 409},
      {ScimRepoError::InvalidReference, 400}, {ScimRepoError::Internal, 500}};
    for (const auto &entry : errors)
    {
        for (const std::string operation : {"listUsers", "listGroups", "findUser", "findGroup",
                                           "createUser", "createGroup"})
        {
            SCOPED_TRACE(operation + std::to_string(entry.second));
            ScimServiceProbe p;
            p.repo->faultOperation = operation;
            p.repo->faultError = entry.first;
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (operation == "listUsers") p.service->listUsers("", 1, 1, "", std::move(cb));
                else if (operation == "listGroups") p.service->listGroups("", 1, 1, "", std::move(cb));
                else if (operation == "findUser") p.service->getUser(p.userId, "", std::move(cb));
                else if (operation == "findGroup") p.service->getGroup(p.groupId, "", std::move(cb));
                else if (operation == "createUser") p.service->createUser(coverageUserBody(), "", p.actor, std::move(cb));
                else p.service->createGroup(coverageGroupBody(), "", p.actor, std::move(cb));
            });
            EXPECT_EQ(result.statusCode, entry.second);
            EXPECT_EQ(result.body["status"].asString(), std::to_string(entry.second));
            EXPECT_FALSE(result.body["detail"].asString().empty());
            if (entry.second == 409)
            {
                EXPECT_EQ(result.body["scimType"].asString(), "uniqueness");
            }
            if (entry.second == 400)
            {
                EXPECT_EQ(result.body["scimType"].asString(), "invalidValue");
            }
            EXPECT_TRUE(p.effects.empty());
            EXPECT_EQ(p.repo->trace, (std::vector<std::string>{operation, "complete"}));
        }
    }
}

TEST(ScimServiceCoverageTest, MissingRecordsAndInvalidBodiesCannotReachMutations)
{
    for (bool groups : {false, true})
    {
        for (const std::string action : {"get", "replace", "patch", "delete", "create"})
        {
            ScimServiceProbe p;
            p.repo->faultOperation = groups ? "findGroup" : "findUser";
            p.repo->faultError = ScimRepoError::None;
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (groups)
                {
                    if (action == "get") p.service->getGroup("", "", std::move(cb));
                    else if (action == "replace") p.service->replaceGroup(p.groupId, coverageGroupBody(), "", p.actor, std::move(cb));
                    else if (action == "patch") p.service->patchGroup(p.groupId, coveragePatch("replace", "displayName", "Updated"), "", p.actor, std::move(cb));
                    else if (action == "delete") p.service->deleteGroup(p.groupId, p.actor, std::move(cb));
                    else p.service->createGroup(Json::Value(), "", p.actor, std::move(cb));
                }
                else
                {
                    if (action == "get") p.service->getUser("", "", std::move(cb));
                    else if (action == "replace") p.service->replaceUser(p.userId, coverageUserBody(), "", p.actor, std::move(cb));
                    else if (action == "patch") p.service->patchUser(p.userId, coveragePatch("replace", "active", false), "", p.actor, std::move(cb));
                    else if (action == "delete") p.service->deleteUser(p.userId, p.actor, std::move(cb));
                    else p.service->createUser(Json::Value(), "", p.actor, std::move(cb));
                }
            });
            EXPECT_EQ(result.statusCode, action == "create" ? 400 : 404);
            EXPECT_TRUE(p.effects.empty());
            EXPECT_EQ(p.repo->trace.back(), "complete");
            EXPECT_LE(p.repo->trace.size(), 2U);
        }
    }
}

TEST(ScimServiceCoverageTest, UserGuardAndWriteFailuresHaveNoHooksOrAudit)
{
    for (const std::string action : {"replace", "patch", "delete"})
    {
        for (const std::string stage : {"guardFailure", "lastAdmin", "writeFailure", "missingWrite"})
        {
            if (action == "delete" && stage == "missingWrite") continue;
            SCOPED_TRACE(action + stage);
            ScimServiceProbe p;
            if (stage == "guardFailure") p.repo->guardOk = false;
            else if (stage == "lastAdmin") p.repo->lastAdmin = true;
            else
            {
                p.repo->faultOperation = action == "delete" ? "deleteUser" : "updateUser";
                p.repo->faultError = stage == "missingWrite" ? ScimRepoError::None : ScimRepoError::Internal;
            }
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (action == "replace") p.service->replaceUser(p.userId, coverageUserBody(false), "", p.actor, std::move(cb));
                else if (action == "patch") p.service->patchUser(p.userId, coveragePatch("replace", "active", false), "", p.actor, std::move(cb));
                else p.service->deleteUser(p.userId, p.actor, std::move(cb));
            });
            EXPECT_EQ(result.statusCode, stage == "lastAdmin" ? 409 : 500);
            if (stage == "lastAdmin")
            {
                EXPECT_EQ(result.body["scimType"].asString(), "mutability");
            }
            EXPECT_TRUE(p.effects.empty());
            std::vector<std::string> expected{"findUser", "guard"};
            if (stage == "writeFailure" || stage == "missingWrite") expected.push_back(action == "delete" ? "deleteUser" : "updateUser");
            expected.push_back("complete");
            EXPECT_EQ(p.repo->trace, expected);
        }
    }
}

TEST(ScimServiceCoverageTest, SuccessfulUserUpdateOrdersHooksAndDoesNotRepeatDeprovision)
{
    ScimServiceProbe p;
    auto update = [&](bool active) {
        return p.call([&](ScimService::ResultCallback cb) {
            p.service->replaceUser(p.userId, coverageUserBody(active), "https://issuer/", p.actor, std::move(cb));
        });
    };
    auto result = update(false);
    EXPECT_EQ(result.statusCode, 200);
    EXPECT_FALSE(result.body["active"].asBool());
    EXPECT_EQ(p.repo->trace, (std::vector<std::string>{"findUser", "guard", "updateUser", "deprovision", "audit", "complete"}));
    for (bool active : {false, true})
    {
        p.repo->trace.clear(); p.effects.clear();
        result = update(active);
        EXPECT_EQ(result.statusCode, 200);
        EXPECT_EQ(result.body["active"].asBool(), active);
        EXPECT_EQ(p.effects, std::vector<std::string>{"audit"});
        EXPECT_EQ(p.repo->trace, (std::vector<std::string>{"findUser", "updateUser", "audit", "complete"}));
    }
}

TEST(ScimServiceCoverageTest, GroupReplaceDistinguishesAbsentAndEmptyMembers)
{
    ScimServiceProbe p;
    auto body = coverageGroupBody();
    auto replace = [&] {
        return p.call([&](ScimService::ResultCallback cb) {
            p.service->replaceGroup(p.groupId, body, "https://issuer/", p.actor, std::move(cb));
        });
    };
    auto result = replace();
    EXPECT_EQ(result.statusCode, 200);
    EXPECT_FALSE(p.repo->lastReplacement.has_value());
    EXPECT_EQ(result.body["members"].size(), 1U);
    body["members"] = Json::Value(Json::arrayValue);
    result = replace();
    EXPECT_EQ(result.statusCode, 200);
    ASSERT_TRUE(p.repo->lastReplacement.has_value());
    EXPECT_TRUE(p.repo->lastReplacement->empty());
    EXPECT_TRUE(result.body["members"].isArray());
    EXPECT_TRUE(result.body["members"].empty());
}

TEST(ScimServiceCoverageTest, SingleGroupPatchStopsAtTheFailingStage)
{
    for (const std::string stage : {"updateGroup", "addMembers", "removeMembers", "reload", "missingReload"})
    {
        SCOPED_TRACE(stage);
        ScimServiceProbe p;
        p.repo->faultOperation = stage == "reload" || stage == "missingReload" ? "findGroup" : stage;
        if (stage == "reload" || stage == "missingReload") p.repo->faultCall = 2;
        if (stage == "missingReload") p.repo->faultError = ScimRepoError::None;
        auto body = stage == "removeMembers" ? coveragePatch("remove", "members[value eq \"coverage-user\"]", Json::Value())
                                             : coveragePatch("add", "members", coverageMember(p.userId));
        auto result = p.call([&](ScimService::ResultCallback cb) {
            p.service->patchGroup(p.groupId, body, "", p.actor, std::move(cb));
        });
        EXPECT_EQ(result.statusCode, 500);
        EXPECT_TRUE(p.effects.empty());
        std::vector<std::string> expected{"findGroup", "updateGroup"};
        if (stage == "removeMembers") expected.push_back("removeMembers");
        else if (stage != "updateGroup") expected.push_back("addMembers");
        if (stage == "reload" || stage == "missingReload") expected.push_back("findGroup");
        expected.push_back("complete");
        EXPECT_EQ(p.repo->trace, expected);
    }
}

TEST(ScimServiceCoverageTest, GroupWriteAndDeleteFailuresCannotEmitSuccessAudit)
{
    for (const std::string action : {"create", "replace", "delete"})
    {
        for (bool missing : {false, true})
        {
            if (missing && action == "delete") continue;
            ScimServiceProbe p;
            p.repo->faultOperation = action == "create" ? "createGroup" : action == "replace" ? "updateGroup" : "deleteGroup";
            p.repo->faultError = missing ? ScimRepoError::None : ScimRepoError::Internal;
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (action == "create") p.service->createGroup(coverageGroupBody(), "", p.actor, std::move(cb));
                else if (action == "replace") p.service->replaceGroup(p.groupId, coverageGroupBody(), "", p.actor, std::move(cb));
                else p.service->deleteGroup(p.groupId, p.actor, std::move(cb));
            });
            EXPECT_EQ(result.statusCode, 500);
            EXPECT_TRUE(p.effects.empty());
        }
    }
}

TEST(ScimServiceCoverageTest, DeferredFindKeepsServiceAliveOnlyUntilCompletion)
{
    auto repo = std::make_shared<ScriptedScimRepository>();
    repo->deferFind = true;
    auto service = std::make_shared<ScimService>(repo, std::make_shared<FakeCrypto>(), std::make_shared<FakeUuidGen>());
    std::weak_ptr<ScimService> weakService = service;
    std::weak_ptr<ScriptedScimRepository> weakRepo = repo;
    int completions = 0;
    std::optional<ScimHttpResult> result;
    service->getUser("deferred-user", "https://issuer", [&](ScimHttpResult value) {
        ++completions;
        result = std::move(value);
    });
    EXPECT_EQ(completions, 0);
    EXPECT_FALSE(result.has_value());
    service.reset();
    EXPECT_FALSE(weakService.expired());
    ASSERT_TRUE(static_cast<bool>(repo->pendingFind));
    auto pending = std::move(repo->pendingFind);
    repo->pendingFind = {};
    ScimUserRecord user;
    user.publicSub = "deferred-user";
    user.username = "deferred@example.invalid";
    pending({ScimRepoError::None, "", user});
    EXPECT_EQ(completions, 1);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->statusCode, 200);
    EXPECT_EQ(result->body["id"].asString(), "deferred-user");
    pending = {};
    EXPECT_TRUE(weakService.expired());
    repo.reset();
    EXPECT_TRUE(weakRepo.expired());
}

TEST(ScimServiceCoverageTest, InvalidMutationInputsStopBeforeWrites)
{
    for (bool groups : {false, true})
    {
        for (const std::string action : {"replace", "patchSyntax", "patchValue"})
        {
            SCOPED_TRACE(action);
            ScimServiceProbe p;
            const auto body = action == "patchValue"
              ? coveragePatch("replace", groups ? "displayName" : "active", 7)
              : Json::Value();
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (groups)
                {
                    if (action == "replace") p.service->replaceGroup(p.groupId, body, "", p.actor, std::move(cb));
                    else p.service->patchGroup(p.groupId, body, "", p.actor, std::move(cb));
                }
                else
                {
                    if (action == "replace") p.service->replaceUser(p.userId, body, "", p.actor, std::move(cb));
                    else p.service->patchUser(p.userId, body, "", p.actor, std::move(cb));
                }
            });
            EXPECT_EQ(result.statusCode, 400);
            EXPECT_EQ(result.body["scimType"].asString(), action == "patchValue" ? "invalidValue" : "invalidSyntax");
            EXPECT_TRUE(p.effects.empty());
            std::vector<std::string> expected;
            if (!groups && action == "patchValue") expected.push_back("findUser");
            expected.push_back("complete");
            EXPECT_EQ(p.repo->trace, expected);
        }
    }
}

TEST(ScimServiceCoverageTest, MissingReadRecordsAre404AndMissingCreateRecordsAre500)
{
    for (bool groups : {false, true})
    {
        for (bool create : {false, true})
        {
            ScimServiceProbe p;
            p.repo->faultOperation = create ? (groups ? "createGroup" : "createUser")
                                            : (groups ? "findGroup" : "findUser");
            p.repo->faultError = ScimRepoError::None;
            auto result = p.call([&](ScimService::ResultCallback cb) {
                if (groups)
                {
                    if (create) p.service->createGroup(coverageGroupBody(), "", p.actor, std::move(cb));
                    else p.service->getGroup(p.groupId, "", std::move(cb));
                }
                else
                {
                    if (create) p.service->createUser(coverageUserBody(), "", p.actor, std::move(cb));
                    else p.service->getUser(p.userId, "", std::move(cb));
                }
            });
            EXPECT_EQ(result.statusCode, create ? 500 : 404);
            EXPECT_TRUE(p.effects.empty());
            EXPECT_EQ(p.repo->trace, (std::vector<std::string>{p.repo->faultOperation, "complete"}));
        }
    }
}
