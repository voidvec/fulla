#include <fulla/identity/ScimSchema.h>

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

std::string trimTrailingSlash(const std::string &url)
{
    if (!url.empty() && url.back() == '/')
    {
        return url.substr(0, url.size() - 1);
    }
    return url;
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

}  // namespace

Json::Value ScimSchema::buildServiceProviderConfig(const std::string &baseUrl)
{
    const std::string base = trimTrailingSlash(baseUrl);
    Json::Value doc(Json::objectValue);
    Json::Value schemas(Json::arrayValue);
    schemas.append(kScimSchemaServiceProviderConfig);
    doc["schemas"] = schemas;

    Json::Value patch(Json::objectValue);
    patch["supported"] = true;
    doc["patch"] = patch;

    Json::Value bulk(Json::objectValue);
    bulk["supported"] = false;
    bulk["maxOperations"] = 0;
    bulk["maxPayloadSize"] = 0;
    doc["bulk"] = bulk;

    Json::Value filter(Json::objectValue);
    filter["supported"] = true;
    filter["maxResults"] = 200;
    doc["filter"] = filter;

    Json::Value changePassword(Json::objectValue);
    changePassword["supported"] = false;
    doc["changePassword"] = changePassword;

    Json::Value sort(Json::objectValue);
    sort["supported"] = false;
    doc["sort"] = sort;

    Json::Value etag(Json::objectValue);
    etag["supported"] = false;
    doc["etag"] = etag;

    Json::Value authSchemes(Json::arrayValue);
    Json::Value bearer(Json::objectValue);
    bearer["type"] = "oauthbearertoken";
    bearer["name"] = "OAuth Bearer Token";
    bearer["description"] = "Authentication scheme using the OAuth Bearer Token Standard";
    bearer["specUri"] = "https://www.rfc-editor.org/info/rfc6750";
    bearer["primary"] = true;
    authSchemes.append(bearer);
    doc["authenticationSchemes"] = authSchemes;

    Json::Value meta(Json::objectValue);
    meta["resourceType"] = "ServiceProviderConfig";
    meta["location"] = base + "/scim/v2/ServiceProviderConfig";
    doc["meta"] = meta;

    return doc;
}

Json::Value ScimSchema::buildResourceTypes(const std::string &baseUrl)
{
    const std::string base = trimTrailingSlash(baseUrl);
    std::vector<Json::Value> resources;

    {
        Json::Value user(Json::objectValue);
        Json::Value schemas(Json::arrayValue);
        schemas.append(kScimSchemaResourceType);
        user["schemas"] = schemas;
        user["id"] = "User";
        user["name"] = "User";
        user["endpoint"] = "/Users";
        user["description"] = "User Account";
        user["schema"] = kScimSchemaUser;
        Json::Value meta(Json::objectValue);
        meta["resourceType"] = "ResourceType";
        meta["location"] = base + "/scim/v2/ResourceTypes/User";
        user["meta"] = meta;
        resources.push_back(std::move(user));
    }
    {
        Json::Value group(Json::objectValue);
        Json::Value schemas(Json::arrayValue);
        schemas.append(kScimSchemaResourceType);
        group["schemas"] = schemas;
        group["id"] = "Group";
        group["name"] = "Group";
        group["endpoint"] = "/Groups";
        group["description"] = "Group";
        group["schema"] = kScimSchemaGroup;
        Json::Value meta(Json::objectValue);
        meta["resourceType"] = "ResourceType";
        meta["location"] = base + "/scim/v2/ResourceTypes/Group";
        group["meta"] = meta;
        resources.push_back(std::move(group));
    }

    return serializeListResponse(resources, resources.size(), 1);
}

Json::Value ScimSchema::buildSchemas()
{
    std::vector<Json::Value> resources;

    {
        Json::Value userSchema(Json::objectValue);
        Json::Value schemas(Json::arrayValue);
        schemas.append(kScimSchemaSchema);
        userSchema["schemas"] = schemas;
        userSchema["id"] = kScimSchemaUser;
        userSchema["name"] = "User";
        userSchema["description"] = "User Account";
        Json::Value attrs(Json::arrayValue);
        auto addAttr = [&attrs](const char *name, const char *type, bool multiValued,
                                bool required) {
            Json::Value a(Json::objectValue);
            a["name"] = name;
            a["type"] = type;
            a["multiValued"] = multiValued;
            a["required"] = required;
            a["mutability"] = "readWrite";
            a["returned"] = "default";
            attrs.append(a);
        };
        addAttr("userName", "string", false, true);
        addAttr("displayName", "string", false, false);
        addAttr("active", "boolean", false, false);
        addAttr("emails", "complex", true, false);
        addAttr("groups", "complex", true, false);
        userSchema["attributes"] = attrs;
        resources.push_back(std::move(userSchema));
    }
    {
        Json::Value groupSchema(Json::objectValue);
        Json::Value schemas(Json::arrayValue);
        schemas.append(kScimSchemaSchema);
        groupSchema["schemas"] = schemas;
        groupSchema["id"] = kScimSchemaGroup;
        groupSchema["name"] = "Group";
        groupSchema["description"] = "Group";
        Json::Value attrs(Json::arrayValue);
        auto addAttr = [&attrs](const char *name, const char *type, bool multiValued,
                                bool required) {
            Json::Value a(Json::objectValue);
            a["name"] = name;
            a["type"] = type;
            a["multiValued"] = multiValued;
            a["required"] = required;
            a["mutability"] = "readWrite";
            a["returned"] = "default";
            attrs.append(a);
        };
        addAttr("displayName", "string", false, true);
        addAttr("members", "complex", true, false);
        groupSchema["attributes"] = attrs;
        resources.push_back(std::move(groupSchema));
    }

    return serializeListResponse(resources, resources.size(), 1);
}

Json::Value ScimSchema::serializeUser(const ScimUserRecord &user, const std::string &baseUrl)
{
    const std::string base = trimTrailingSlash(baseUrl);
    Json::Value doc(Json::objectValue);

    Json::Value schemas(Json::arrayValue);
    schemas.append(kScimSchemaUser);
    doc["schemas"] = schemas;

    doc["id"] = user.publicSub;
    if (!user.externalId.empty())
    {
        doc["externalId"] = user.externalId;
    }
    doc["userName"] = user.username;
    if (!user.displayName.empty())
    {
        doc["displayName"] = user.displayName;
        Json::Value name(Json::objectValue);
        name["formatted"] = user.displayName;
        doc["name"] = name;
    }
    doc["active"] = user.active;

    if (!user.email.empty())
    {
        Json::Value emails(Json::arrayValue);
        Json::Value primary(Json::objectValue);
        primary["value"] = user.email;
        primary["type"] = "work";
        primary["primary"] = true;
        emails.append(primary);
        doc["emails"] = emails;
    }

    Json::Value groups(Json::arrayValue);
    for (const auto &g : user.groups)
    {
        Json::Value entry(Json::objectValue);
        entry["value"] = g.publicId;
        entry["display"] = g.displayName;
        entry["$ref"] = base + "/scim/v2/Groups/" + g.publicId;
        groups.append(entry);
    }
    doc["groups"] = groups;

    Json::Value meta(Json::objectValue);
    meta["resourceType"] = "User";
    if (!user.createdAt.empty())
    {
        meta["created"] = user.createdAt;
    }
    if (!user.updatedAt.empty())
    {
        meta["lastModified"] = user.updatedAt;
    }
    meta["location"] = base + "/scim/v2/Users/" + user.publicSub;
    doc["meta"] = meta;

    return doc;
}

Json::Value ScimSchema::serializeGroup(const ScimGroupRecord &group, const std::string &baseUrl)
{
    const std::string base = trimTrailingSlash(baseUrl);
    Json::Value doc(Json::objectValue);

    Json::Value schemas(Json::arrayValue);
    schemas.append(kScimSchemaGroup);
    doc["schemas"] = schemas;

    doc["id"] = group.publicId;
    if (!group.externalId.empty())
    {
        doc["externalId"] = group.externalId;
    }
    doc["displayName"] = group.displayName;

    Json::Value members(Json::arrayValue);
    for (const auto &m : group.members)
    {
        Json::Value entry(Json::objectValue);
        entry["value"] = m.userPublicSub;
        entry["display"] = m.displayName.empty() ? m.username : m.displayName;
        entry["$ref"] = base + "/scim/v2/Users/" + m.userPublicSub;
        members.append(entry);
    }
    doc["members"] = members;

    Json::Value meta(Json::objectValue);
    meta["resourceType"] = "Group";
    if (!group.createdAt.empty())
    {
        meta["created"] = group.createdAt;
    }
    if (!group.updatedAt.empty())
    {
        meta["lastModified"] = group.updatedAt;
    }
    meta["location"] = base + "/scim/v2/Groups/" + group.publicId;
    doc["meta"] = meta;

    return doc;
}

Json::Value ScimSchema::serializeListResponse(const std::vector<Json::Value> &resources,
                                              size_t totalResults,
                                              size_t startIndex)
{
    Json::Value doc(Json::objectValue);
    Json::Value schemas(Json::arrayValue);
    schemas.append(kScimSchemaListResponse);
    doc["schemas"] = schemas;
    doc["totalResults"] = static_cast<Json::UInt64>(totalResults);
    doc["itemsPerPage"] = static_cast<Json::UInt64>(resources.size());
    doc["startIndex"] = static_cast<Json::UInt64>(startIndex);

    Json::Value arr(Json::arrayValue);
    for (const auto &r : resources)
    {
        arr.append(r);
    }
    doc["Resources"] = arr;
    return doc;
}

Json::Value ScimSchema::serializeError(int httpStatus,
                                       const std::string &detail,
                                       const std::string &scimType)
{
    Json::Value doc(Json::objectValue);
    Json::Value schemas(Json::arrayValue);
    schemas.append(kScimSchemaError);
    doc["schemas"] = schemas;
    doc["status"] = std::to_string(httpStatus);
    if (!scimType.empty())
    {
        doc["scimType"] = scimType;
    }
    doc["detail"] = detail;
    return doc;
}

bool ScimSchema::parseUserPayload(const Json::Value &body,
                                  ScimParsedUserInput &out,
                                  std::string &errorOut)
{
    out = ScimParsedUserInput{};
    errorOut.clear();
    if (!body.isObject())
    {
        errorOut = "User payload must be a JSON object";
        return false;
    }

    if (!body.isMember("userName") || !body["userName"].isString() ||
        body["userName"].asString().empty())
    {
        errorOut = "SCIM User requires a non-empty 'userName'";
        return false;
    }
    out.username = body["userName"].asString();

    if (body.isMember("externalId") && !body["externalId"].isNull())
    {
        if (!body["externalId"].isString())
        {
            errorOut = "'externalId' must be a string";
            return false;
        }
        out.externalId = body["externalId"].asString();
    }

    if (body.isMember("displayName") && body["displayName"].isString())
    {
        out.displayName = body["displayName"].asString();
    }
    else if (body.isMember("name") && body["name"].isObject())
    {
        const auto &name = body["name"];
        if (name.isMember("formatted") && name["formatted"].isString())
        {
            out.displayName = name["formatted"].asString();
        }
        else
        {
            std::string given =
              (name.isMember("givenName") && name["givenName"].isString())
                ? name["givenName"].asString()
                : "";
            std::string family =
              (name.isMember("familyName") && name["familyName"].isString())
                ? name["familyName"].asString()
                : "";
            if (!given.empty() && !family.empty())
                out.displayName = given + " " + family;
            else if (!given.empty())
                out.displayName = given;
            else if (!family.empty())
                out.displayName = family;
        }
    }

    if (body.isMember("emails") && body["emails"].isArray())
    {
        for (const auto &entry : body["emails"])
        {
            if (entry.isObject() && entry.isMember("primary") && entry["primary"].isBool() &&
                entry["primary"].asBool() && entry.isMember("value") && entry["value"].isString())
            {
                out.email = toLowerAscii(entry["value"].asString());
                break;
            }
        }
        if (out.email.empty())
        {
            for (const auto &entry : body["emails"])
            {
                if (entry.isObject() && entry.isMember("value") && entry["value"].isString())
                {
                    out.email = toLowerAscii(entry["value"].asString());
                    break;
                }
            }
        }
    }

    // Fallback: many IdPs (Entra ID, Okta) use email address as userName.
    if (out.email.empty())
    {
        if (out.username.find('@') != std::string::npos)
        {
            out.email = toLowerAscii(out.username);
        }
        else
        {
            errorOut = "SCIM User requires an email in 'emails' or an email-formatted 'userName'";
            return false;
        }
    }

    if (body.isMember("active") && !body["active"].isNull())
    {
        if (!parseBoolLenient(body["active"], out.active))
        {
            errorOut = "'active' must be a boolean";
            return false;
        }
    }
    return true;
}

bool ScimSchema::parseGroupPayload(const Json::Value &body,
                                   ScimParsedGroupInput &out,
                                   std::string &errorOut)
{
    out = ScimParsedGroupInput{};
    errorOut.clear();
    if (!body.isObject())
    {
        errorOut = "Group payload must be a JSON object";
        return false;
    }
    if (!body.isMember("displayName") || !body["displayName"].isString() ||
        body["displayName"].asString().empty())
    {
        errorOut = "SCIM Group requires a non-empty 'displayName'";
        return false;
    }
    out.displayName = body["displayName"].asString();

    if (body.isMember("externalId") && !body["externalId"].isNull())
    {
        if (!body["externalId"].isString())
        {
            errorOut = "'externalId' must be a string";
            return false;
        }
        out.externalId = body["externalId"].asString();
    }

    if (body.isMember("members"))
    {
        out.hasMembersField = true;
        if (!body["members"].isArray())
        {
            errorOut = "'members' must be an array";
            return false;
        }
        for (const auto &entry : body["members"])
        {
            if (!entry.isObject() || !entry.isMember("value") || !entry["value"].isString() ||
                entry["value"].asString().empty())
            {
                errorOut = "Each member entry requires a non-empty string 'value'";
                return false;
            }
            out.memberPublicSubs.push_back(entry["value"].asString());
        }
    }
    return true;
}

}  // namespace fulla::identity
