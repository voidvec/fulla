#pragma once

// P2-6: RFC 7643 / RFC 7644 SCIM 2.0 JSON serialization and payload parsing.

#include <fulla/identity/IScimRepository.h>

#include <json/json.h>

#include <optional>
#include <string>
#include <vector>

namespace fulla::identity
{

inline constexpr char kScimSchemaUser[] = "urn:ietf:params:scim:schemas:core:2.0:User";
inline constexpr char kScimSchemaGroup[] = "urn:ietf:params:scim:schemas:core:2.0:Group";
inline constexpr char kScimSchemaListResponse[] =
  "urn:ietf:params:scim:api:messages:2.0:ListResponse";
inline constexpr char kScimSchemaPatchOp[] = "urn:ietf:params:scim:api:messages:2.0:PatchOp";
inline constexpr char kScimSchemaError[] = "urn:ietf:params:scim:api:messages:2.0:Error";
inline constexpr char kScimSchemaServiceProviderConfig[] =
  "urn:ietf:params:scim:schemas:core:2.0:ServiceProviderConfig";
inline constexpr char kScimSchemaResourceType[] =
  "urn:ietf:params:scim:schemas:core:2.0:ResourceType";
inline constexpr char kScimSchemaSchema[] = "urn:ietf:params:scim:schemas:core:2.0:Schema";

struct ScimParsedUserInput
{
    std::string username;
    std::string email;
    std::string displayName;
    std::string externalId;
    bool active = true;
};

struct ScimParsedGroupInput
{
    std::string displayName;
    std::string externalId;
    std::vector<std::string> memberPublicSubs;
    bool hasMembersField = false;
};

class ScimSchema
{
  public:
    static Json::Value buildServiceProviderConfig(const std::string &baseUrl);
    static Json::Value buildResourceTypes(const std::string &baseUrl);
    static Json::Value buildSchemas();

    static Json::Value serializeUser(const ScimUserRecord &user, const std::string &baseUrl);
    static Json::Value serializeGroup(const ScimGroupRecord &group, const std::string &baseUrl);

    static Json::Value serializeListResponse(const std::vector<Json::Value> &resources,
                                             size_t totalResults,
                                             size_t startIndex);

    static Json::Value serializeError(int httpStatus,
                                      const std::string &detail,
                                      const std::string &scimType = "");

    static bool parseUserPayload(const Json::Value &body,
                                 ScimParsedUserInput &out,
                                 std::string &errorOut);

    static bool parseGroupPayload(const Json::Value &body,
                                  ScimParsedGroupInput &out,
                                  std::string &errorOut);
};

}  // namespace fulla::identity
