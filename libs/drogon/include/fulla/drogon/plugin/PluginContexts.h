#pragma once

// AR-2a (v2.0.0 ADDITIVE): Focused domain context value structs extracted from
// OAuth2Plugin's 62-member service locator surface.
//
// Controllers and adapters progressively migrate from global
// `drogon::app().getPlugin<OAuth2Plugin>()->getXxx()` lookups to receiving
// one of these four narrow read-only contexts during bootstrap wiring
// (`wireControllerPluginDependencies()`). Existing `OAuth2Plugin::getXxx()`
// accessors remain untouched and non-deprecated until AR-2b finishes migrating
// all internal call sites (preserving -Werror and SDK backwards compatibility).

#include <cstdint>
#include <memory>
#include <string>

namespace fulla::common::ports
{
class IAuditSink;
class IClaimMappingsProvider;
class IMetrics;
class ISubjectResolver;
}  // namespace fulla::common::ports

namespace fulla::identity
{
class IdentityService;
class IRoleRepository;
class ISubjectMappingRepository;
class IUserRepository;
}  // namespace fulla::identity

namespace fulla::oauth2
{
class JwkManager;
class KeyRotationCoordinator;
namespace protocol
{
class AuthorizationService;
class ClientAssertionVerifier;
class ClientService;
class ParService;
class TokenExchangeService;
class TokenService;
}  // namespace protocol
namespace repository
{
class IClientRepository;
class IConsentRepository;
class IDelegationPolicyRepository;
class IGrantRepository;
class ITokenRepository;
}  // namespace repository
}  // namespace fulla::oauth2

namespace fulla::drogon::authz
{
class RolePermissionResolver;
}  // namespace fulla::drogon::authz

namespace fulla::drogon::plugin
{

/// Protocol-layer orchestration services, signing material, and TTL settings.
struct ProtocolContext
{
    std::shared_ptr<fulla::oauth2::protocol::TokenService> tokenService;
    std::shared_ptr<fulla::oauth2::protocol::AuthorizationService> authorizationService;
    std::shared_ptr<fulla::oauth2::protocol::ParService> parService;
    std::shared_ptr<fulla::oauth2::protocol::TokenExchangeService> tokenExchangeService;
    std::shared_ptr<fulla::oauth2::protocol::ClientAssertionVerifier> clientAssertionVerifier;
    std::shared_ptr<fulla::oauth2::repository::IDelegationPolicyRepository> delegationPolicyRepo;
    std::shared_ptr<const fulla::oauth2::JwkManager> jwkManager;
    std::shared_ptr<fulla::oauth2::KeyRotationCoordinator> keyRotationCoordinator;
    std::string issuer;
    long long authCodeTtl{600};
    long long accessTokenTtl{3600};
    long long refreshTokenTtl{3600 * 24 * 30};
    int64_t jwksCacheMaxAgeSeconds{3600};
    bool tokenExchangeEnabled{false};
};

/// Identity, client registry, RBAC permission, and claims-mapping dependencies.
struct IdentityContext
{
    std::shared_ptr<fulla::identity::IdentityService> identityService;
    std::shared_ptr<fulla::oauth2::protocol::ClientService> clientService;
    std::shared_ptr<fulla::drogon::authz::RolePermissionResolver> rolePermissionResolver;
    std::shared_ptr<fulla::common::ports::IClaimMappingsProvider> claimMappingsProvider;
    std::shared_ptr<fulla::common::ports::ISubjectResolver> subjectResolver;
};

/// Repository ports bundle backing protocol and identity operations.
struct StorageContext
{
    std::string storageType;
    std::shared_ptr<fulla::oauth2::repository::IClientRepository> clientRepo;
    std::shared_ptr<fulla::oauth2::repository::IGrantRepository> grantRepo;
    std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokenRepo;
    std::shared_ptr<fulla::oauth2::repository::IConsentRepository> consentRepo;
    std::shared_ptr<fulla::identity::IUserRepository> userRepo;
    std::shared_ptr<fulla::identity::IRoleRepository> roleRepo;
    std::shared_ptr<fulla::identity::ISubjectMappingRepository> subjectMappingRepo;
};

/// Audit sink and Prometheus metrics ports.
struct ObservabilityContext
{
    std::shared_ptr<fulla::common::ports::IAuditSink> auditSink;
    std::shared_ptr<fulla::common::ports::IMetrics> metrics;
};

}  // namespace fulla::drogon::plugin
