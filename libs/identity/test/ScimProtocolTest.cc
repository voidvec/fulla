// SCIM protocol coverage: public contracts, without DB or framework dependencies.
#include <fulla/identity/ScimFilter.h>
#include <fulla/identity/ScimPatch.h>
#include <fulla/identity/ScimSchema.h>

#include <gtest/gtest.h>

#include <initializer_list>
#include <set>
#include <string>
#include <vector>

namespace
{
using namespace fulla::identity;

Json::Value userPayload()
{
    Json::Value body(Json::objectValue);
    body["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:User");
    body["userName"] = "alice@example.invalid";
    return body;
}

Json::Value groupPayload()
{
    Json::Value body(Json::objectValue);
    body["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:Group");
    body["displayName"] = "Operations";
    return body;
}

Json::Value members(std::initializer_list<const char *> ids)
{
    Json::Value result(Json::arrayValue);
    for (const char *id : ids)
    {
        Json::Value entry(Json::objectValue);
        entry["value"] = id;
        result.append(entry);
    }
    return result;
}

Json::Value patchBody(const Json::Value &operation)
{
    Json::Value body(Json::objectValue);
    body["schemas"].append("urn:ietf:params:scim:api:messages:2.0:PatchOp");
    body["Operations"] = Json::Value(Json::arrayValue);
    body["Operations"].append(operation);
    return body;
}
}  // namespace

TEST(ScimSchemaCoverageTest, MetadataIdentifiesResourcesAndAdvertisedCapabilities)
{
    const auto config = ScimSchema::buildServiceProviderConfig("https://issuer.example/");
    ASSERT_EQ(config["schemas"].size(), 1U);
    EXPECT_EQ(config["schemas"][0].asString(),
              "urn:ietf:params:scim:schemas:core:2.0:ServiceProviderConfig");
    EXPECT_TRUE(config["patch"]["supported"].asBool());
    EXPECT_TRUE(config["filter"]["supported"].asBool());
    EXPECT_EQ(config["filter"]["maxResults"].asInt(), 200);
    EXPECT_FALSE(config["bulk"]["supported"].asBool());
    EXPECT_FALSE(config["sort"]["supported"].asBool());
    EXPECT_EQ(config["meta"]["location"].asString(),
              "https://issuer.example/scim/v2/ServiceProviderConfig");
    ASSERT_EQ(config["authenticationSchemes"].size(), 1U);
    EXPECT_EQ(config["authenticationSchemes"][0]["type"].asString(), "oauthbearertoken");

    const auto types = ScimSchema::buildResourceTypes("https://issuer.example");
    EXPECT_EQ(types["totalResults"].asUInt64(), 2U);
    ASSERT_EQ(types["Resources"].size(), 2U);
    std::set<std::string> names;
    for (const auto &type : types["Resources"])
    {
        const auto name = type["id"].asString();
        names.insert(name);
        EXPECT_EQ(type["name"].asString(), name);
        EXPECT_EQ(type["endpoint"].asString(), name == "User" ? "/Users" : "/Groups");
        EXPECT_EQ(type["schema"].asString(), name == "User"
                    ? "urn:ietf:params:scim:schemas:core:2.0:User"
                    : "urn:ietf:params:scim:schemas:core:2.0:Group");
    }
    const std::set<std::string> expectedNames{"Group", "User"};
    EXPECT_EQ(names, expectedNames);

    const auto schemas = ScimSchema::buildSchemas();
    ASSERT_EQ(schemas["Resources"].size(), 2U);
    std::set<std::string> ids;
    for (const auto &schema : schemas["Resources"])
    {
        ids.insert(schema["id"].asString());
        EXPECT_TRUE(schema["attributes"].isArray());
        EXPECT_FALSE(schema["attributes"].empty());
    }
    const std::set<std::string> expectedIds{
      "urn:ietf:params:scim:schemas:core:2.0:User",
      "urn:ietf:params:scim:schemas:core:2.0:Group"};
    EXPECT_EQ(ids, expectedIds);
    // Deliberately do not pin the known-questionable per-attribute mutability metadata.
}

TEST(ScimSchemaCoverageTest, UserSerializationPreservesReferencesAndNeverExposesSecrets)
{
    ScimUserRecord user;
    user.publicSub = "user-1";
    user.username = "alice@example.invalid";
    user.email = "alice@example.invalid";
    user.displayName = "Alice";
    user.externalId = "external-1";
    user.active = false;
    user.passwordHash = "never-return-this-hash";
    user.salt = "never-return-this-salt";
    user.createdAt = "2026-12-01T00:00:00Z";
    user.updatedAt = "2026-12-02T00:00:00Z";
    user.groups.push_back({"group-1", "Operations"});
    const auto doc = ScimSchema::serializeUser(user, "https://issuer.example/");
    EXPECT_EQ(doc["schemas"][0].asString(), "urn:ietf:params:scim:schemas:core:2.0:User");
    EXPECT_EQ(doc["id"].asString(), "user-1");
    EXPECT_EQ(doc["externalId"].asString(), "external-1");
    EXPECT_EQ(doc["name"]["formatted"].asString(), "Alice");
    EXPECT_FALSE(doc["active"].asBool());
    ASSERT_EQ(doc["emails"].size(), 1U);
    EXPECT_TRUE(doc["emails"][0]["primary"].asBool());
    ASSERT_EQ(doc["groups"].size(), 1U);
    EXPECT_EQ(doc["groups"][0]["$ref"].asString(), "https://issuer.example/scim/v2/Groups/group-1");
    EXPECT_EQ(doc["meta"]["created"].asString(), "2026-12-01T00:00:00Z");
    EXPECT_EQ(doc["meta"]["lastModified"].asString(), "2026-12-02T00:00:00Z");
    EXPECT_EQ(doc["meta"]["location"].asString(), "https://issuer.example/scim/v2/Users/user-1");
    EXPECT_FALSE(doc.isMember("password"));
    EXPECT_FALSE(doc.isMember("passwordHash"));
    EXPECT_FALSE(doc.isMember("salt"));

    user.email.clear();
    user.displayName.clear();
    user.externalId.clear();
    user.createdAt.clear();
    user.updatedAt.clear();
    user.groups.clear();
    const auto minimal = ScimSchema::serializeUser(user, "https://issuer.example");
    EXPECT_FALSE(minimal.isMember("emails"));
    EXPECT_FALSE(minimal.isMember("name"));
    EXPECT_FALSE(minimal.isMember("externalId"));
    EXPECT_FALSE(minimal["meta"].isMember("created"));
    EXPECT_TRUE(minimal["groups"].isArray());
    EXPECT_TRUE(minimal["groups"].empty());
}

TEST(ScimSchemaCoverageTest, GroupListsAndErrorsRetainProtocolShape)
{
    ScimGroupRecord group;
    group.publicId = "group-1";
    group.displayName = "Operations";
    group.externalId = "external-group";
    group.createdAt = "2026-12-01T00:00:00Z";
    group.updatedAt = "2026-12-02T00:00:00Z";
    group.members = {{1, "user-1", "Alice", "alice"}, {2, "user-2", "", "bob"}};
    const auto doc = ScimSchema::serializeGroup(group, "https://issuer.example/");
    ASSERT_EQ(doc["members"].size(), 2U);
    EXPECT_EQ(doc["members"][0]["value"].asString(), "user-1");
    EXPECT_EQ(doc["members"][1]["display"].asString(), "bob");
    EXPECT_EQ(doc["members"][1]["$ref"].asString(), "https://issuer.example/scim/v2/Users/user-2");
    EXPECT_EQ(doc["meta"]["resourceType"].asString(), "Group");
    EXPECT_EQ(doc["meta"]["created"].asString(), "2026-12-01T00:00:00Z");
    EXPECT_EQ(doc["meta"]["lastModified"].asString(), "2026-12-02T00:00:00Z");
    const auto list = ScimSchema::serializeListResponse({doc}, 7, 3);
    EXPECT_EQ(list["schemas"][0].asString(), "urn:ietf:params:scim:api:messages:2.0:ListResponse");
    EXPECT_EQ(list["totalResults"].asUInt64(), 7U);
    EXPECT_EQ(list["startIndex"].asUInt64(), 3U);
    EXPECT_EQ(list["itemsPerPage"].asUInt64(), 1U);
    const auto empty = ScimSchema::serializeListResponse({}, 7, 8);
    EXPECT_TRUE(empty["Resources"].isArray());
    EXPECT_TRUE(empty["Resources"].empty());
    EXPECT_EQ(empty["totalResults"].asUInt64(), 7U);

    const auto error = ScimSchema::serializeError(400, "Malformed request", "invalidSyntax");
    EXPECT_EQ(error["schemas"][0].asString(), "urn:ietf:params:scim:api:messages:2.0:Error");
    EXPECT_EQ(error["status"].asString(), "400");
    EXPECT_EQ(error["scimType"].asString(), "invalidSyntax");
    EXPECT_EQ(error["detail"].asString(), "Malformed request");
    EXPECT_FALSE(ScimSchema::serializeError(404, "Missing").isMember("scimType"));
}

TEST(ScimSchemaCoverageTest, UserPayloadSelectsPrimaryEmailAndSupportedNameFallbacks)
{
    auto body = userPayload();
    body["name"]["formatted"] = "Formatted";
    body["externalId"] = "external";
    body["active"] = "False";
    body["emails"] = Json::Value(Json::arrayValue);
    Json::Value email(Json::objectValue);
    email["value"] = "secondary@example.invalid";
    body["emails"].append(email);
    email["value"] = "PRIMARY@EXAMPLE.INVALID";
    email["primary"] = true;
    body["emails"].append(email);
    ScimParsedUserInput out;
    std::string error;
    ASSERT_TRUE(ScimSchema::parseUserPayload(body, out, error));
    EXPECT_EQ(out.email, "primary@example.invalid");
    EXPECT_EQ(out.displayName, "Formatted");
    EXPECT_FALSE(out.active);
    EXPECT_EQ(out.externalId, "external");

    body.removeMember("emails");
    body["name"].removeMember("formatted");
    body["name"]["givenName"] = "Alice";
    body["name"]["familyName"] = "Example";
    ASSERT_TRUE(ScimSchema::parseUserPayload(body, out, error));
    EXPECT_EQ(out.displayName, "Alice Example");
    EXPECT_EQ(out.email, "alice@example.invalid");
    body["name"].removeMember("familyName");
    ASSERT_TRUE(ScimSchema::parseUserPayload(body, out, error));
    EXPECT_EQ(out.displayName, "Alice");
    body["name"].removeMember("givenName");
    body["name"]["familyName"] = "Example";
    ASSERT_TRUE(ScimSchema::parseUserPayload(body, out, error));
    EXPECT_EQ(out.displayName, "Example");
    body["emails"] = Json::Value(Json::arrayValue);
    email.removeMember("primary");
    email["value"] = "FIRST@EXAMPLE.INVALID";
    body["emails"].append(email);
    ASSERT_TRUE(ScimSchema::parseUserPayload(body, out, error));
    EXPECT_EQ(out.email, "first@example.invalid");
}

TEST(ScimSchemaCoverageTest, RejectsClearlyMalformedSupportedUserPayloads)
{
    std::vector<Json::Value> cases{Json::Value(), Json::Value(Json::arrayValue), Json::Value(7)};
    auto body = userPayload();
    body.removeMember("userName");
    cases.push_back(body);
    body = userPayload();
    body["userName"] = "";
    cases.push_back(body);
    body["userName"] = 7;
    cases.push_back(body);
    body = userPayload();
    body["externalId"] = 7;
    cases.push_back(body);
    for (const auto &value : std::vector<Json::Value>{Json::Value(7), Json::Value("maybe"),
                                                    Json::Value(Json::objectValue)})
    {
        body = userPayload();
        body["active"] = value;
        cases.push_back(body);
    }
    for (size_t i = 0; i < cases.size(); ++i)
    {
        SCOPED_TRACE(i);
        ScimParsedUserInput out;
        std::string error;
        EXPECT_FALSE(ScimSchema::parseUserPayload(cases[i], out, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ScimSchemaCoverageTest, GroupPayloadDistinguishesAbsentAndExplicitMembers)
{
    auto body = groupPayload();
    ScimParsedGroupInput out;
    std::string error;
    ASSERT_TRUE(ScimSchema::parseGroupPayload(body, out, error));
    EXPECT_FALSE(out.hasMembersField);
    body["externalId"] = "external";
    body["members"] = members({"user-1", "user-2"});
    ASSERT_TRUE(ScimSchema::parseGroupPayload(body, out, error));
    const std::vector<std::string> expected{"user-1", "user-2"};
    EXPECT_TRUE(out.hasMembersField);
    EXPECT_EQ(out.memberPublicSubs, expected);
    body["members"] = Json::Value(Json::arrayValue);
    body["externalId"] = Json::nullValue;
    ASSERT_TRUE(ScimSchema::parseGroupPayload(body, out, error));
    EXPECT_TRUE(out.hasMembersField);
    EXPECT_TRUE(out.memberPublicSubs.empty());
    EXPECT_TRUE(out.externalId.empty());
}

TEST(ScimSchemaCoverageTest, RejectsMalformedGroupPayloads)
{
    std::vector<Json::Value> cases{Json::Value(), Json::Value(Json::arrayValue)};
    auto body = groupPayload();
    body["displayName"] = "";
    cases.push_back(body);
    body["displayName"] = 7;
    cases.push_back(body);
    body = groupPayload();
    body["externalId"] = false;
    cases.push_back(body);
    body = groupPayload();
    body["members"] = "user-1";
    cases.push_back(body);
    for (const auto &entry : std::vector<Json::Value>{Json::Value(), Json::Value(7),
                                                     Json::Value(Json::objectValue)})
    {
        body = groupPayload();
        body["members"] = Json::Value(Json::arrayValue);
        body["members"].append(entry);
        cases.push_back(body);
    }
    body = groupPayload();
    body["members"] = members({""});
    cases.push_back(body);
    for (size_t i = 0; i < cases.size(); ++i)
    {
        SCOPED_TRACE(i);
        ScimParsedGroupInput out;
        std::string error;
        EXPECT_FALSE(ScimSchema::parseGroupPayload(cases[i], out, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ScimFilterCoverageTest, UserLogicChecksBothBranchesAndOrdinaryAttributes)
{
    ScimUserRecord alice;
    alice.publicSub = "user-1";
    alice.username = "alice@example.invalid";
    alice.displayName = "Alice Engineer";
    alice.email = "alice@example.invalid";
    alice.externalId = "external-1";
    alice.active = false;
    ScimUserRecord bob = alice;
    bob.username = "bob@example.invalid";
    bob.active = true;
    struct Case { const char *expression; bool alice; bool bob; };
    const std::vector<Case> cases{
      {"", true, true},
      {R"(userName eq "alice@example.invalid" or userName eq "bob@example.invalid" and active eq true)", true, true},
      {R"((userName eq "alice@example.invalid" or userName eq "bob@example.invalid") and active eq true)", false, true},
      {"not (active eq true)", true, false},
      {"active pr", true, true},
      {"active ne true", true, false},
      {R"(displayName co "Engineer")", true, true},
      {R"(userName sw "alice")", true, false},
      {R"(userName ew "@example.invalid")", true, true},
      {R"(userName ne "alice@example.invalid")", false, true},
      {R"(externalId pr and active eq false)", true, false},
      {R"(name.formatted eq "Alice Engineer")", true, true},
      {R"(emails.value eq "alice@example.invalid")", true, true},
      {R"(urn:ietf:params:scim:schemas:core:2.0:User:userName eq "alice@example.invalid")", true, false},
    };
    for (const auto &entry : cases)
    {
        SCOPED_TRACE(entry.expression);
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(ScimFilter::parse(entry.expression, filter, error));
        EXPECT_EQ(filter.matchesUser(alice), entry.alice);
        EXPECT_EQ(filter.matchesUser(bob), entry.bob);
    }
}

TEST(ScimFilterCoverageTest, GroupAttributesAndStringComparisonsAreActuallyEvaluated)
{
    ScimGroupRecord group;
    group.publicId = "group-1";
    group.displayName = "Operations";
    group.externalId = "ext-1";
    group.members = {{1, "user-1", "Alice", "alice"}, {2, "user-2", "", "bob"}};
    struct Case { const char *expression; bool match; };
    const std::vector<Case> cases{
      {"", true}, {R"(id eq "group-1")", true}, {R"(externalId eq "ext-1")", true},
      {R"(displayName eq "Operations")", true}, {R"(displayName ne "Other")", true},
      {R"(displayName co "era")", true}, {R"(displayName sw "Oper")", true},
      {R"(displayName ew "tions")", true}, {R"(displayName gt "A")", true},
      {R"(displayName ge "Operations")", true}, {R"(displayName lt "Z")", true},
      {R"(displayName le "Operations")", true}, {R"(members.value eq "user-2")", true},
      {R"(members.display eq "Alice")", true}, {R"(members.display eq "bob")", true},
      {R"(members pr)", true},
      {R"(meta pr)", true},
      {R"(schemas pr)", true},
      {R"(members.value eq "absent")", false},
      {R"(id eq "absent" or displayName eq "Operations")", true},
      {R"(not (displayName eq "Operations"))", false},
    };
    for (const auto &entry : cases)
    {
        SCOPED_TRACE(entry.expression);
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(ScimFilter::parse(entry.expression, filter, error));
        EXPECT_EQ(filter.matchesGroup(group), entry.match);
    }
    group.members.clear();
    group.externalId.clear();
    ScimFilter presence;
    std::string error;
    ASSERT_TRUE(ScimFilter::parse("members.value pr or externalId pr", presence, error));
    EXPECT_FALSE(presence.matchesGroup(group));
    ASSERT_TRUE(ScimFilter::parse("members pr", presence, error));
    EXPECT_FALSE(presence.matchesGroup(group));
}

TEST(ScimFilterCoverageTest, DecodesSupportedQuotedStringEscapes)
{
    ScimUserRecord user;
    user.displayName = "A\"B\\C\n\r\t/";
    ScimFilter filter;
    std::string error;
    const std::string expression = R"(displayName eq "A\"B\\C\n\r\t\/")";
    ASSERT_TRUE(ScimFilter::parse(expression, filter, error));
    EXPECT_TRUE(filter.matchesUser(user));
}

// #584: sub-attributes that the record can actually evaluate (meta.*,
// emails.type/primary, name presence, groups.$ref) now MATCH instead of
// silently returning empty. meta.location/groups.$ref need the baseUrl the
// caller serializes with.
TEST(ScimFilterCoverageTest, EvaluatesSubAttributesAgainstRecordAndBaseUrl)
{
    ScimUserRecord alice;
    alice.publicSub = "user-1";
    alice.username = "alice@example.invalid";
    alice.displayName = "Alice Engineer";
    alice.email = "alice@example.invalid";
    alice.createdAt = "2026-01-02T03:04:05Z";
    alice.updatedAt = "2026-02-03T04:05:06Z";
    alice.groups = {{"group-1", "Ops"}};
    const std::string base = "https://scim.example.invalid";

    struct Case
    {
        const char *expression;
        bool match;
    };
    const std::vector<Case> cases{
      {R"(meta.resourcetype eq "User")", true},
      {R"(meta.resourcetype eq "Group")", false},
      {R"(meta.created eq "2026-01-02T03:04:05Z")", true},
      {R"(meta.lastModified eq "2026-02-03T04:05:06Z")", true},
      {R"(meta.location co "/scim/v2/Users/user-1")", true},
      {R"(meta.location co "https://other.invalid")", false},
      // #584 review: a caller-supplied baseUrl with a trailing slash must
      // normalize the same way the serializer does, or location/$ref filters
      // would silently mismatch against "//scim/v2/...".
      {R"(meta.location co "https://scim.example.invalid//scim/v2/Users/user-1")", false},
      {R"(emails.type eq "work")", true},
      {R"(emails.type eq "home")", false},
      {R"(emails.primary eq true)", true},
      {R"(emails pr)", true},
      {R"(name pr)", true},
      {R"(name.formatted eq "Alice Engineer")", true},
      {R"(groups pr)", true},
      {R"(meta pr)", true},
      {R"(schemas pr)", true},
      {R"(schemas eq "urn:ietf:params:scim:schemas:core:2.0:User")", true},
      {R"(schemas eq "urn:ietf:params:scim:schemas:core:2.0:Group")", false},
      {R"(groups.$ref ew "/scim/v2/Groups/group-1")", true},
      // An email-less user has no emails block: type/primary are absent.
      {R"(emails.type pr)", true},
    };
    for (const auto &entry : cases)
    {
        SCOPED_TRACE(entry.expression);
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(ScimFilter::parse(entry.expression, filter, error));
        EXPECT_EQ(filter.matchesUser(alice, base), entry.match);
    }

    // The trailing-slash normalization mirrors the serializer: filtering
    // with base "https://host/" must match locations serialized from
    // "https://host" (and vice versa).
    {
        SCOPED_TRACE("trailing-slash base");
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(
          ScimFilter::parse(R"(meta.location co "https://scim.example.invalid/scim/v2")", filter, error)
        );
        EXPECT_TRUE(filter.matchesUser(alice, base + "/"));
    }

    // Absent attributes evaluate honestly: no email -> no type/primary,
    // no groups -> the root complex attribute is absent too, and an empty
    // record has no meta.location (location needs an id).
    alice.email.clear();
    alice.publicSub.clear();
    alice.groups.clear();
    const std::vector<Case> absentCases{
      {R"(emails.type pr)", false},
      {R"(emails.primary eq true)", false},
      {R"(meta.location pr)", false},
      {R"(groups pr)", false},
      {R"(meta pr)", false},
      {R"(schemas pr)", false},
      {R"(emails.value ne "x@y.invalid")", true},
    };
    for (const auto &entry : absentCases)
    {
        SCOPED_TRACE(entry.expression);
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(ScimFilter::parse(entry.expression, filter, error));
        EXPECT_EQ(filter.matchesUser(alice, base), entry.match);
    }
}

// #584 (RFC 7644 §3.4.2.2): an attribute path the server neither persists
// nor evaluates must answer 400 scimType: invalidPath instead of a silent
// empty match. name.givenName is NOT advertised by this server's User
// schema (only name.formatted) and is NOT persisted -- it is unknown, and
// so is every other path outside the supported set.
TEST(ScimFilterCoverageTest, UnknownAttributePathsAreFlaggedInvalidPath)
{
    struct Case
    {
        const char *expression;
        bool userValid;
        bool groupValid;
    };
    const std::vector<Case> cases{
      {R"(userName eq "x")", true, false},
      {R"(name.givenName eq "Given")", false, false},
      {R"(name.familyName pr)", false, false},
      {R"(meta.location co "/Users")", true, true},
      {R"(meta.version ne "1")", true, true},
      {R"(emails[type eq "work"].value eq "x@y.invalid")", true, false},
      {R"(members.$ref ew "/Users")", false, true},
      {R"(nickname eq "x")", false, false},
    };
    for (const auto &entry : cases)
    {
        SCOPED_TRACE(entry.expression);
        ScimFilter filter;
        std::string error;
        ASSERT_TRUE(ScimFilter::parse(entry.expression, filter, error));
        std::string userErr;
        std::string groupErr;
        EXPECT_EQ(filter.pathsValidForUser(userErr), entry.userValid) << userErr;
        EXPECT_EQ(filter.pathsValidForGroup(groupErr), entry.groupValid) << groupErr;
        if (!entry.userValid)
        {
            EXPECT_FALSE(userErr.empty());
        }
    }

    // The unknown path is NAMED in the error so the provisioning client can
    // correct its query.
    ScimFilter filter;
    std::string error;
    ASSERT_TRUE(ScimFilter::parse(R"(name.givenName eq "Given")", filter, error));
    std::string userErr;
    EXPECT_FALSE(filter.pathsValidForUser(userErr));
    EXPECT_NE(userErr.find("name.givenname"), std::string::npos) << userErr;
}

TEST(ScimFilterCoverageTest, RejectsMalformedSyntaxRatherThanMatchingAll)
{
    const std::vector<std::string> cases{
      "(", ")", "not", "active eq", "userName eq )", "active eq true extra",
      "emails]", "emails[type eq \"work\"", "userName eq \"unterminated",
      "userName eq \"end\\", "(active eq true", "active wat true"};
    for (const auto &expression : cases)
    {
        SCOPED_TRACE(expression);
        ScimFilter filter;
        std::string error;
        EXPECT_FALSE(ScimFilter::parse(expression, filter, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ScimPatchCoverageTest, ParsesCaseVariantsAndRejectsMalformedOperationShapes)
{
    Json::Value op(Json::objectValue);
    op["op"] = "Replace";
    op["path"] = "active";
    op["value"] = false;
    std::vector<ScimPatchOp> operations;
    std::string error;
    ASSERT_TRUE(ScimPatch::parseOperations(patchBody(op), operations, error));
    ASSERT_EQ(operations.size(), 1U);
    EXPECT_EQ(operations[0].op, "replace");
    EXPECT_EQ(operations[0].path, "active");

    std::vector<Json::Value> cases{Json::Value(), Json::Value(Json::arrayValue),
                                  Json::Value(Json::objectValue)};
    auto body = patchBody(op);
    body["Operations"] = Json::Value(Json::arrayValue);
    cases.push_back(body);
    for (const auto &bad : std::vector<Json::Value>{Json::Value(7), Json::Value(Json::objectValue)})
        cases.push_back(patchBody(bad));
    op["op"] = "increment";
    cases.push_back(patchBody(op));
    op["op"] = "replace";
    op["path"] = 7;
    cases.push_back(patchBody(op));
    op["path"] = "active";
    op.removeMember("value");
    cases.push_back(patchBody(op));
    op["op"] = "remove";
    op.removeMember("path");
    cases.push_back(patchBody(op));
    for (size_t i = 0; i < cases.size(); ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_FALSE(ScimPatch::parseOperations(cases[i], operations, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ScimPatchCoverageTest, UpdatesSupportedUserFieldsAndOptionalRemovals)
{
    ScimUserRecord user;
    user.username = "old@example.invalid";
    user.displayName = "Old";
    user.externalId = "external";
    std::string error;
    ASSERT_TRUE(ScimPatch::applyUserPatch(
      {{"replace", "urn:ietf:params:scim:schemas:core:2.0:User:userName", "new@example.invalid"}},
      user, error));
    EXPECT_EQ(user.username, "new@example.invalid");
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"replace", "name.formatted", "New"}}, user, error));
    EXPECT_EQ(user.displayName, "New");
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"remove", "externalId", Json::Value()}}, user, error));
    EXPECT_TRUE(user.externalId.empty());
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"remove", "displayName", Json::Value()}}, user, error));
    EXPECT_TRUE(user.displayName.empty());
    Json::Value fields(Json::objectValue);
    fields["active"] = false;
    fields["displayName"] = "Object Value";
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"replace", "", fields}}, user, error));
    EXPECT_FALSE(user.active);
    EXPECT_EQ(user.displayName, "Object Value");
    Json::Value name(Json::objectValue);
    name["formatted"] = "Formatted";
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"replace", "name", name}}, user, error));
    EXPECT_EQ(user.displayName, "Formatted");
    Json::Value email(Json::objectValue);
    email["value"] = "NEW@EXAMPLE.INVALID";
    ASSERT_TRUE(ScimPatch::applyUserPatch({{"replace", "emails", email}}, user, error));
    EXPECT_EQ(user.email, "new@example.invalid");
}

TEST(ScimPatchCoverageTest, RejectsInvalidRequiredUserFields)
{
    const std::vector<ScimPatchOp> cases{
      {"replace", "", 7}, {"replace", "active", "perhaps"},
      {"remove", "userName", Json::Value()}, {"replace", "userName", ""},
      {"replace", "userName", 7}, {"replace", "externalId", 7},
      {"replace", "displayName", 7}, {"replace", "name", 7},
      {"replace", "emails", Json::Value(Json::objectValue)}};
    for (const auto &operation : cases)
    {
        SCOPED_TRACE(operation.path);
        ScimUserRecord user;
        user.username = "alice@example.invalid";
        std::string error;
        EXPECT_FALSE(ScimPatch::applyUserPatch({operation}, user, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(ScimPatchCoverageTest, GroupPlansKeepSingleOperationMemberIntent)
{
    ScimGroupPatchPlan plan;
    std::string error;
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan({{"replace", "members", members({"user-1"})}}, plan, error));
    EXPECT_TRUE(plan.replaceMembers);
    const std::vector<std::string> one{"user-1"};
    EXPECT_EQ(plan.replacedMemberSubs, one);
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan({{"add", "members", members({"user-1"})}}, plan, error));
    EXPECT_FALSE(plan.replaceMembers);
    EXPECT_EQ(plan.addMemberSubs, one);
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan({{"remove", "members", Json::Value()}}, plan, error));
    EXPECT_TRUE(plan.replaceMembers);
    EXPECT_TRUE(plan.replacedMemberSubs.empty());
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan(
      {{"remove", "members[value eq \"user-1\"]", Json::Value()}}, plan, error));
    EXPECT_EQ(plan.removeMemberSubs, one);
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan({{"remove", "externalId", Json::Value()}}, plan, error));
    EXPECT_TRUE(plan.clearExternalId);
    EXPECT_FALSE(plan.externalId.has_value());
    Json::Value fields(Json::objectValue);
    fields["displayName"] = "Renamed";
    fields["externalId"] = "ext";
    fields["members"] = members({"user-1"});
    ASSERT_TRUE(ScimPatch::buildGroupPatchPlan({{"replace", "", fields}}, plan, error));
    ASSERT_TRUE(plan.displayName.has_value());
    EXPECT_EQ(*plan.displayName, "Renamed");
    ASSERT_TRUE(plan.externalId.has_value());
    EXPECT_EQ(*plan.externalId, "ext");
    EXPECT_EQ(plan.replacedMemberSubs, one);
}

TEST(ScimPatchCoverageTest, RejectsMalformedSingleGroupOperations)
{
    const std::vector<ScimPatchOp> cases{
      {"replace", "", 7}, {"remove", "displayName", Json::Value()},
      {"replace", "displayName", ""}, {"replace", "externalId", 7},
      {"replace", "members", 7}, {"add", "members", Json::Value(Json::objectValue)},
      {"remove", "members", 7},
      {"add", "members[value eq \"user-1\"]", members({"user-1"})},
      {"remove", "members[value eq ]", Json::Value()}};
    for (const auto &operation : cases)
    {
        SCOPED_TRACE(operation.path);
        ScimGroupPatchPlan plan;
        std::string error;
        EXPECT_FALSE(ScimPatch::buildGroupPatchPlan({operation}, plan, error));
        EXPECT_FALSE(error.empty());
    }
}
