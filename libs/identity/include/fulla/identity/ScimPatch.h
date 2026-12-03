#pragma once

// P2-6: RFC 7644 Section 3.5.2 SCIM 2.0 PatchOp parser and applier.
// Tolerates case variations sent by Entra ID ("Add", "Replace", "Remove",
// string booleans "True"/"False") and Okta (value-filtered paths such as
// members[value eq "<uuid>"] and emails[type eq "work"].value).

#include <fulla/identity/IScimRepository.h>

#include <json/json.h>

#include <optional>
#include <string>
#include <vector>

namespace fulla::identity
{

struct ScimPatchOp
{
    std::string op;    // normalized lowercase: "add", "replace", "remove"
    std::string path;  // optional
    Json::Value value; // optional
};

struct ScimGroupPatchPlan
{
    std::optional<std::string> displayName;
    std::optional<std::string> externalId;
    bool clearExternalId = false;
    bool replaceMembers = false;
    std::vector<std::string> replacedMemberSubs;
    std::vector<std::string> addMemberSubs;
    std::vector<std::string> removeMemberSubs;
};

class ScimPatch
{
  public:
    static bool parseOperations(const Json::Value &body,
                                std::vector<ScimPatchOp> &opsOut,
                                std::string &errorOut);

    static bool applyUserPatch(const std::vector<ScimPatchOp> &ops,
                               ScimUserRecord &userInOut,
                               std::string &errorOut);

    static bool buildGroupPatchPlan(const std::vector<ScimPatchOp> &ops,
                                    ScimGroupPatchPlan &planOut,
                                    std::string &errorOut);
};

}  // namespace fulla::identity
