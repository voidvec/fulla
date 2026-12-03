#include <fulla/identity/ScimPatch.h>

#include <algorithm>
#include <cctype>
#include <string>

namespace fulla::identity
{

namespace
{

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

bool parseBoolLenient(const Json::Value &v, bool &out)
{
    if (v.isBool())
    {
        out = v.asBool();
        return true;
    }
    if (v.isString())
    {
        const std::string lower = toLowerAscii(v.asString());
        if (lower == "true")
        {
            out = true;
            return true;
        }
        if (lower == "false")
        {
            out = false;
            return true;
        }
    }
    return false;
}

bool extractEmailFromValue(const Json::Value &val, std::string &outEmail)
{
    if (val.isString())
    {
        outEmail = toLowerAscii(val.asString());
        return true;
    }
    if (val.isObject() && val.isMember("value") && val["value"].isString())
    {
        outEmail = toLowerAscii(val["value"].asString());
        return true;
    }
    if (val.isArray() && !val.empty())
    {
        // Prefer primary email if marked, else first string entry.
        for (const auto &entry : val)
        {
            if (entry.isObject() && entry.isMember("primary") && entry["primary"].isBool() &&
                entry["primary"].asBool() && entry.isMember("value") && entry["value"].isString())
            {
                outEmail = toLowerAscii(entry["value"].asString());
                return true;
            }
        }
        for (const auto &entry : val)
        {
            if (entry.isObject() && entry.isMember("value") && entry["value"].isString())
            {
                outEmail = toLowerAscii(entry["value"].asString());
                return true;
            }
        }
    }
    return false;
}

// Extract member value from path like `members[value eq "<uuid>"]`.
bool extractMemberFilterValue(const std::string &path, std::string &outSub)
{
    const std::string lower = toLowerAscii(path);
    auto open = lower.find("members[");
    if (open == std::string::npos)
    {
        return false;
    }
    auto eqPos = lower.find("eq", open + 8);
    if (eqPos == std::string::npos)
    {
        return false;
    }
    auto firstQuote = path.find('"', eqPos + 2);
    if (firstQuote == std::string::npos)
    {
        return false;
    }
    auto secondQuote = path.find('"', firstQuote + 1);
    if (secondQuote == std::string::npos || secondQuote <= firstQuote + 1)
    {
        return false;
    }
    outSub = path.substr(firstQuote + 1, secondQuote - firstQuote - 1);
    return true;
}

bool extractMemberSubs(const Json::Value &val, std::vector<std::string> &out)
{
    if (val.isArray())
    {
        for (const auto &item : val)
        {
            if (item.isObject() && item.isMember("value") && item["value"].isString())
            {
                const std::string sub = item["value"].asString();
                if (!sub.empty())
                {
                    out.push_back(sub);
                }
            }
            else if (item.isString() && !item.asString().empty())
            {
                out.push_back(item.asString());
            }
            else
            {
                return false;
            }
        }
        return true;
    }
    if (val.isObject() && val.isMember("value") && val["value"].isString())
    {
        const std::string sub = val["value"].asString();
        if (!sub.empty())
        {
            out.push_back(sub);
        }
        return true;
    }
    return false;
}

bool applySingleUserField(const std::string &rawKey,
                          const std::string &op,
                          const Json::Value &val,
                          ScimUserRecord &user,
                          std::string &errorOut)
{
    std::string key = toLowerAscii(rawKey);
    // Strip optional schema URN prefix
    auto lastColon = key.rfind(':');
    if (lastColon != std::string::npos && key.rfind("urn:", 0) == 0)
    {
        key = key.substr(lastColon + 1);
    }

    if (key == "active")
    {
        if (op == "remove")
        {
            user.active = false;
            return true;
        }
        bool b = false;
        if (!parseBoolLenient(val, b))
        {
            errorOut = "SCIM patch 'active' requires a boolean value";
            return false;
        }
        user.active = b;
        return true;
    }
    if (key == "username")
    {
        if (op == "remove" || !val.isString() || val.asString().empty())
        {
            errorOut = "SCIM patch 'userName' must be a non-empty string";
            return false;
        }
        user.username = val.asString();
        return true;
    }
    if (key == "externalid")
    {
        if (op == "remove" || val.isNull())
        {
            user.externalId.clear();
            return true;
        }
        if (!val.isString())
        {
            errorOut = "SCIM patch 'externalId' must be a string";
            return false;
        }
        user.externalId = val.asString();
        return true;
    }
    if (key == "displayname" || key == "name.formatted")
    {
        if (op == "remove" || val.isNull())
        {
            user.displayName.clear();
            return true;
        }
        if (!val.isString())
        {
            errorOut = "SCIM patch 'displayName' must be a string";
            return false;
        }
        user.displayName = val.asString();
        return true;
    }
    if (key == "name")
    {
        if (op == "remove" || val.isNull())
        {
            user.displayName.clear();
            return true;
        }
        if (val.isObject())
        {
            if (val.isMember("formatted") && val["formatted"].isString())
            {
                user.displayName = val["formatted"].asString();
            }
            else
            {
                std::string given =
                  (val.isMember("givenName") && val["givenName"].isString())
                    ? val["givenName"].asString()
                    : "";
                std::string family =
                  (val.isMember("familyName") && val["familyName"].isString())
                    ? val["familyName"].asString()
                    : "";
                if (!given.empty() && !family.empty())
                    user.displayName = given + " " + family;
                else if (!given.empty())
                    user.displayName = given;
                else if (!family.empty())
                    user.displayName = family;
            }
            return true;
        }
        errorOut = "SCIM patch 'name' must be an object";
        return false;
    }
    if (key == "name.givenname" || key == "name.familyname")
    {
        if (op != "remove" && val.isString() && !val.asString().empty())
        {
            if (user.displayName.empty())
            {
                user.displayName = val.asString();
            }
            else if (key == "name.familyname" &&
                     user.displayName.find(val.asString()) == std::string::npos)
            {
                user.displayName += " " + val.asString();
            }
            else if (key == "name.givenname" &&
                     user.displayName.find(val.asString()) == std::string::npos)
            {
                user.displayName = val.asString() + " " + user.displayName;
            }
        }
        return true;
    }
    if (key == "emails" || key == "emails.value" || key.rfind("emails[", 0) == 0)
    {
        if (op == "remove")
        {
            // Keep existing email if remove targets non-primary; fulla requires
            // a non-empty email column.
            return true;
        }
        std::string extracted;
        if (!extractEmailFromValue(val, extracted) || extracted.empty())
        {
            errorOut = "SCIM patch 'emails' requires a valid email string or object";
            return false;
        }
        user.email = extracted;
        return true;
    }

    // Ignore unrecognized optional enterprise extension fields gracefully so
    // Entra ID / Okta default mappings (title, department, preferredLanguage)
    // do not break provisioning.
    return true;
}

}  // namespace

bool ScimPatch::parseOperations(const Json::Value &body,
                                std::vector<ScimPatchOp> &opsOut,
                                std::string &errorOut)
{
    opsOut.clear();
    errorOut.clear();
    if (!body.isObject())
    {
        errorOut = "PATCH body must be a JSON object";
        return false;
    }
    if (!body.isMember("Operations") || !body["Operations"].isArray() ||
        body["Operations"].empty())
    {
        errorOut = "PATCH body must include a non-empty 'Operations' array";
        return false;
    }
    for (const auto &entry : body["Operations"])
    {
        if (!entry.isObject() || !entry.isMember("op") || !entry["op"].isString())
        {
            errorOut = "Each PATCH operation must be an object with a string 'op'";
            return false;
        }
        ScimPatchOp op;
        op.op = toLowerAscii(entry["op"].asString());
        if (op.op != "add" && op.op != "replace" && op.op != "remove")
        {
            errorOut = "Unsupported PATCH op: '" + entry["op"].asString() + "'";
            return false;
        }
        if (entry.isMember("path"))
        {
            if (!entry["path"].isString())
            {
                errorOut = "PATCH operation 'path' must be a string";
                return false;
            }
            op.path = entry["path"].asString();
        }
        if (entry.isMember("value"))
        {
            op.value = entry["value"];
        }
        if ((op.op == "add" || op.op == "replace") && !entry.isMember("value"))
        {
            errorOut = "PATCH '" + op.op + "' operation requires 'value'";
            return false;
        }
        if (op.op == "remove" && op.path.empty())
        {
            errorOut = "PATCH 'remove' operation requires 'path'";
            return false;
        }
        opsOut.push_back(std::move(op));
    }
    return true;
}

bool ScimPatch::applyUserPatch(const std::vector<ScimPatchOp> &ops,
                               ScimUserRecord &userInOut,
                               std::string &errorOut)
{
    errorOut.clear();
    for (const auto &op : ops)
    {
        if (op.path.empty())
        {
            if (!op.value.isObject())
            {
                errorOut = "PATCH operation without 'path' requires an object 'value'";
                return false;
            }
            for (const auto &memberName : op.value.getMemberNames())
            {
                if (!applySingleUserField(memberName, op.op, op.value[memberName], userInOut,
                                          errorOut))
                {
                    return false;
                }
            }
        }
        else
        {
            if (!applySingleUserField(op.path, op.op, op.value, userInOut, errorOut))
            {
                return false;
            }
        }
    }
    return true;
}

bool ScimPatch::buildGroupPatchPlan(const std::vector<ScimPatchOp> &ops,
                                    ScimGroupPatchPlan &planOut,
                                    std::string &errorOut)
{
    planOut = ScimGroupPatchPlan{};
    errorOut.clear();

    for (const auto &op : ops)
    {
        if (op.path.empty())
        {
            if (!op.value.isObject())
            {
                errorOut = "Group PATCH operation without 'path' requires an object 'value'";
                return false;
            }
            for (const auto &k : op.value.getMemberNames())
            {
                const std::string lowerKey = toLowerAscii(k);
                const Json::Value &v = op.value[k];
                if (lowerKey == "displayname")
                {
                    if (!v.isString() || v.asString().empty())
                    {
                        errorOut = "Group 'displayName' must be a non-empty string";
                        return false;
                    }
                    planOut.displayName = v.asString();
                }
                else if (lowerKey == "externalid")
                {
                    if (v.isNull())
                    {
                        planOut.clearExternalId = true;
                        planOut.externalId.reset();
                    }
                    else if (v.isString())
                    {
                        planOut.externalId = v.asString();
                        planOut.clearExternalId = false;
                    }
                    else
                    {
                        errorOut = "Group 'externalId' must be a string";
                        return false;
                    }
                }
                else if (lowerKey == "members")
                {
                    std::vector<std::string> subs;
                    if (!extractMemberSubs(v, subs))
                    {
                        errorOut = "Invalid 'members' value in Group PATCH";
                        return false;
                    }
                    if (op.op == "replace")
                    {
                        planOut.replaceMembers = true;
                        planOut.replacedMemberSubs = std::move(subs);
                    }
                    else if (op.op == "add")
                    {
                        planOut.addMemberSubs.insert(planOut.addMemberSubs.end(), subs.begin(),
                                                     subs.end());
                    }
                }
            }
            continue;
        }

        const std::string lowerPath = toLowerAscii(op.path);
        if (lowerPath == "displayname")
        {
            if (op.op == "remove" || !op.value.isString() || op.value.asString().empty())
            {
                errorOut = "Group 'displayName' must be a non-empty string";
                return false;
            }
            planOut.displayName = op.value.asString();
        }
        else if (lowerPath == "externalid")
        {
            if (op.op == "remove" || op.value.isNull())
            {
                planOut.clearExternalId = true;
                planOut.externalId.reset();
            }
            else if (op.value.isString())
            {
                planOut.externalId = op.value.asString();
                planOut.clearExternalId = false;
            }
            else
            {
                errorOut = "Group 'externalId' must be a string";
                return false;
            }
        }
        else if (lowerPath == "members")
        {
            if (op.op == "remove")
            {
                if (op.value.isNull())
                {
                    planOut.replaceMembers = true;
                    planOut.replacedMemberSubs.clear();
                }
                else
                {
                    std::vector<std::string> subs;
                    if (!extractMemberSubs(op.value, subs))
                    {
                        errorOut = "Invalid 'members' value in remove operation";
                        return false;
                    }
                    planOut.removeMemberSubs.insert(planOut.removeMemberSubs.end(), subs.begin(),
                                                    subs.end());
                }
            }
            else if (op.op == "replace")
            {
                std::vector<std::string> subs;
                if (!extractMemberSubs(op.value, subs))
                {
                    errorOut = "Invalid 'members' value in replace operation";
                    return false;
                }
                planOut.replaceMembers = true;
                planOut.replacedMemberSubs = std::move(subs);
            }
            else if (op.op == "add")
            {
                std::vector<std::string> subs;
                if (!extractMemberSubs(op.value, subs))
                {
                    errorOut = "Invalid 'members' value in add operation";
                    return false;
                }
                planOut.addMemberSubs.insert(planOut.addMemberSubs.end(), subs.begin(), subs.end());
            }
        }
        else if (lowerPath.rfind("members[", 0) == 0)
        {
            std::string sub;
            if (!extractMemberFilterValue(op.path, sub))
            {
                errorOut = "Unsupported member filter path: '" + op.path + "'";
                return false;
            }
            if (op.op == "remove")
            {
                planOut.removeMemberSubs.push_back(sub);
            }
            else
            {
                errorOut = "Only 'remove' is supported on filtered members path";
                return false;
            }
        }
    }

    return true;
}

}  // namespace fulla::identity
