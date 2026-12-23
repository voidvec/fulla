#include <atomic>
#include <fulla/storage/memory/MemoryDelegationPolicyRepository.h>
#include <fulla/storage/postgres/PostgresDelegationPolicyRepository.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include "ParSharedStores.h"
#include "ClientMetricExportConfig.h"
#include "RefreshBackendGuard.h"
#include <fulla/common/config/ConfigManager.h>
#include <fulla/drogon/filters/OAuth2AuthFilter.h>
#include <fulla/oauth2/jwk/JwkManager.h>
#include <fulla/drogon/adapters/DrogonLogger.h>
#include <fulla/drogon/adapters/StorageOrgConsentResolver.h>
#include <algorithm>
#include <fulla/drogon/adapters/CachedClaimMappingsProvider.h>
#include <fulla/drogon/adapters/StorageClaimMappingsProvider.h>
#include <fulla/drogon/adapters/StorageRoleProvider.h>
#include <fulla/drogon/adapters/StorageOrgContextResolver.h>
#include <fulla/drogon/adapters/OpenSslCryptoProvider.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/adapters/DrogonMetrics.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/observability/AuditLogger.h>
#include <fulla/drogon/adapters/VaultKvKeySource.h>
#include <fulla/oauth2/jwk/FileKeystoreRotationSource.h>
#include <fulla/oauth2/jwk/KeyRotationPolicy.h>
#include <fstream>
#include <fulla/drogon/adapters/StorageSubjectResolver.h>
#include <fulla/oauth2/protocol/AuthorizationService.h>
#include <fulla/storage/postgres/models/Oauth2Scopes.h>  // #43 §5.5: DB-driven admin-scope load
#include <fulla/storage/postgres/models/Oauth2Clients.h>  // #102: production client-secret scan
// Phase 4.6a: the god impls + bridges are gone; the plugin now constructs the
// per-backend RepositoryBundle and extracts its four oauth2 split-repository
// handles (Phase 1.5e: the bundle's 3 identity accessors are gone; identity
// repos are constructed separately from fulla::identity::* backing stores).
#include <fulla/storage/memory/MemoryRepositoryBundle.h>
#include <fulla/storage/postgres/PostgresRepositoryBundle.h>
#include <fulla/storage/redis/RedisRepositoryBundle.h>
#include <fulla/storage/redis/RedisCachedClientRepository.h>
#include <fulla/storage/redis/RedisCachedTokenRepository.h>
#include <fulla/storage/redis/DelayedDoubleDelete.h>
#include <fulla/oauth2/repository/IClientRepository.h>
#include <fulla/oauth2/repository/IGrantRepository.h>
#include <fulla/oauth2/repository/ITokenRepository.h>
#include <fulla/oauth2/repository/IConsentRepository.h>
#include <fulla/oauth2/pkce/Pkce.h>
// P0-1 (#255): the refresh-time legacy-subject normalizer chain resolves
// through the subject-mapping table and the users row (public_sub).
#include <fulla/storage/postgres/ClientOwnersRepository.h>
#include <fulla/storage/postgres/models/Users.h>
// fulla::identity::IdentityService (the thin forwarder over bundle repos) is still
// constructed here for the scopeRequiresAdminRole pure-function path.
#include <fulla/drogon/services/IdentityService.h>
// F-018: process-wide sliding-window rate limiter (token/introspect/revoke/
// device-polling). Header-only, framework-free; configured once at startup.
#include <fulla/common/utils/RateLimiter.h>
#include <drogon/drogon.h>

// Wave-2 P0: client-cache invalidation registry (src-internal; see header).
// Wave-2 P1: user profile/roles read cache + invalidation registry.
#include <fulla/drogon/utils/ClientCacheInvalidator.h>
#include "../UserReadCache.h"

using namespace drogon;

void OAuth2Plugin::initAndStart(const Json::Value &config)
{
    LOG_INFO << "OAuth2Plugin loading...";

    // #204: remember the declared clients for the startup seeder
    // (main.cc 5d -> bootstrap::ClientSeeder, postgres mode only).
    clientsSeedConfig_ = config.isMember("clients")
                           ? config["clients"]
                           : Json::Value(Json::objectValue);

    // M3 Task 20 continuation (fulla-sdk-refactor): the explicit
    // OAuth2StandardController::initApiDocs() call that used to live here
    // was removed to break a circular dependency -- OAuth2StandardController
    // now lives in libs/drogon, which itself links OAuth2Plugin (for the
    // not-yet-relocated fulla::common::error machinery; see
    // libs/drogon/CMakeLists.txt). OAuth2Plugin therefore cannot #include
    // anything from libs/drogon without creating a link cycle.
    // initApiDocs() is still called explicitly and unconditionally by every
    // production/test entry point before drogon::app().run() (see
    // apps/server/main.cc and tests/test_main.cc), and is
    // idempotent (call_once guarded), so doc registration is unaffected by
    // this removal -- it just no longer ALSO happens from inside the plugin.

    initStorage(config);

    // Load TTL Config
    if (config.isMember("tokens"))
    {
        auto tokens = config["tokens"];
        authCodeTtl_ = tokens.get("auth_code_ttl", 600).asInt64();
        accessTokenTtl_ = tokens.get("access_token_ttl", 3600).asInt64();
        refreshTokenTtl_ = tokens.get("refresh_token_ttl", 2592000).asInt64();
    }

    // Initialize JWK Manager for OIDC id_token signing.
    // Defect 1.5 fix (init-once-then-read-only + immutable publish): build a
    // mutable JwkManager locally, run init() exactly once HERE — during
    // initAndStart(), before the server accepts requests / posts tasks to the
    // event loop — then publish it as a std::shared_ptr<const JwkManager>. The
    // const pointer makes the key state immutable at the type level for every
    // downstream holder (jwkManager_, tokenService_, the JWKS controller), so
    // run-time reads (signJwt/getJwks) cannot race any write. The "init before
    // request acceptance" ordering provides the happens-before edge (see
    // JwkManager.h); no per-read lock is needed.
    // M2b Task 17 slice 10: JwkManager now requires an explicit ILogger to
    // produce any log output (it no longer has a hardcoded Drogon-backed
    // fallback, since it moved into the Domain layer). Pass a
    // DrogonLogger explicitly here to preserve the pre-move log behavior.
    static fulla::drogon::adapters::DrogonLogger jwkManagerLogger;
    auto jwkManager = std::make_shared<fulla::oauth2::JwkManager>(&jwkManagerLogger);
    const Json::Value oidcCfg =
      config.isMember("oidc") && config["oidc"].isObject() ? config["oidc"]
                                                           : Json::Value(Json::objectValue);
    const bool rotationEnabled =
      oidcCfg.isMember("key_rotation") && oidcCfg["key_rotation"].isObject() &&
      oidcCfg["key_rotation"].isMember("enabled") && oidcCfg["key_rotation"]["enabled"].isBool() &&
      oidcCfg["key_rotation"]["enabled"].asBool();

    if (rotationEnabled)
    {
        const auto &rotCfg = oidcCfg["key_rotation"];
        fulla::oauth2::KeyRotationCoordinatorConfig coordCfg;
        coordCfg.pollIntervalSeconds =
          rotCfg.isMember("poll_interval_seconds") && rotCfg["poll_interval_seconds"].isInt64()
            ? rotCfg["poll_interval_seconds"].asInt64()
            : fulla::oauth2::kDefaultRotationPollIntervalSeconds;
        coordCfg.maxStaleSeconds =
          rotCfg.isMember("max_stale_seconds") && rotCfg["max_stale_seconds"].isInt64()
            ? rotCfg["max_stale_seconds"].asInt64()
            : fulla::oauth2::kDefaultRotationMaxStaleSeconds;
        coordCfg.jwksCacheMaxAgeSeconds =
          rotCfg.isMember("jwks_cache_max_age_seconds") &&
              rotCfg["jwks_cache_max_age_seconds"].isInt64()
            ? rotCfg["jwks_cache_max_age_seconds"].asInt64()
            : fulla::oauth2::kDefaultJwksCacheMaxAgeRotationSeconds;
        jwksCacheMaxAgeSeconds_ = coordCfg.jwksCacheMaxAgeSeconds;

        const std::string sourceType =
          (rotCfg.isMember("source") && rotCfg["source"].isString()) ? rotCfg["source"].asString()
                                                                     : "file";
        std::shared_ptr<fulla::oauth2::IKeyRotationSource> rotSource;
        if (sourceType == "vault")
        {
            fulla::drogon::adapters::VaultKvKeySourceConfig vcfg;
            const auto &vjson = rotCfg.isMember("vault") && rotCfg["vault"].isObject()
                                  ? rotCfg["vault"]
                                  : Json::Value(Json::objectValue);
            vcfg.addr = vjson.get("addr", "").asString();
            if (const char *envAddr =
                  fulla::common::config::ConfigManager::getProcessEnv("FULLA_VAULT_ADDR");
                envAddr && *envAddr != '\0')
                vcfg.addr = envAddr;
            vcfg.approleMount = vjson.get("approle_mount", "approle").asString();
            vcfg.kvMount = vjson.get("kv_mount", "secret").asString();
            vcfg.secretPath = vjson.get("secret_path", "").asString();
            vcfg.vaultNamespace = vjson.get("namespace", "").asString();
            if (vjson.isMember("timeout_seconds") && vjson["timeout_seconds"].isInt64())
                vcfg.timeoutSeconds = static_cast<long>(vjson["timeout_seconds"].asInt64());
            if (vjson.isMember("verify_tls") && vjson["verify_tls"].isBool())
                vcfg.verifyTls = vjson["verify_tls"].asBool();
            if (vjson.isMember("allow_insecure_http") && vjson["allow_insecure_http"].isBool())
                vcfg.allowInsecureHttp = vjson["allow_insecure_http"].asBool();
            const char *fullaEnv = fulla::common::config::ConfigManager::getEnv("FULLA_ENV");
            const bool isProd = fullaEnv && std::string(fullaEnv) == "production";
            if (isProd && (!vcfg.verifyTls || vcfg.allowInsecureHttp))
            {
                LOG_FATAL << "OAuth2Plugin: Vault TLS downgrade (verify_tls=false or "
                             "allow_insecure_http=true) is forbidden in production";
                ::exit(1);
            }
            if (const char *envRole =
                  fulla::common::config::ConfigManager::getProcessEnv("FULLA_VAULT_ROLE_ID");
                envRole && *envRole != '\0')
                vcfg.roleId = envRole;
            if (const char *envSecret =
                  fulla::common::config::ConfigManager::getProcessEnv("FULLA_VAULT_SECRET_ID");
                envSecret && *envSecret != '\0')
            {
                vcfg.secretId = envSecret;
            }
            else if (const char *envSecretFile = fulla::common::config::ConfigManager::getProcessEnv(
                       "FULLA_VAULT_SECRET_ID_FILE"
                     );
                     envSecretFile && *envSecretFile != '\0')
            {
                std::ifstream sf(envSecretFile);
                if (sf.is_open())
                {
                    std::getline(sf, vcfg.secretId);
                    while (!vcfg.secretId.empty() &&
                           (vcfg.secretId.back() == '\r' || vcfg.secretId.back() == '\n'))
                        vcfg.secretId.pop_back();
                }
            }
            rotSource = std::make_shared<fulla::drogon::adapters::VaultKvKeySource>(std::move(vcfg));
        }
        else if (sourceType == "file")
        {
            const std::string dir = rotCfg.get(
              "keystore_dir", oidcCfg.get("signing_keystore_dir", "").asString()
            ).asString();
            rotSource = std::make_shared<fulla::oauth2::FileKeystoreRotationSource>(dir);
        }
        else
        {
            LOG_FATAL << "OAuth2Plugin: unsupported oidc.key_rotation.source='" << sourceType
                      << "' (must be 'file' or 'vault') -- refusing to start";
            ::exit(1);
        }

        keyRotationCoordinator_ = std::make_shared<fulla::oauth2::KeyRotationCoordinator>(
          jwkManager, std::move(rotSource), coordCfg, &jwkManagerLogger
        );
        const int64_t nowEpoch = std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::system_clock::now().time_since_epoch()
        )
                                   .count();
        if (!keyRotationCoordinator_->refreshOnce(nowEpoch))
        {
            LOG_FATAL << "OAuth2Plugin: initial automatic key rotation load failed (source="
                      << sourceType << ") -- refusing to start (fail-closed)";
            ::exit(1);
        }

        {
            std::lock_guard<std::mutex> lock(keyRotationStopMutex_);
            keyRotationStopRequested_ = false;
        }
        const int64_t pollSec = keyRotationCoordinator_->config().pollIntervalSeconds;
        keyRotationThread_ = std::thread([this, pollSec]() {
            while (true)
            {
                std::unique_lock<std::mutex> lock(keyRotationStopMutex_);
                if (keyRotationStopCv_.wait_for(
                      lock,
                      std::chrono::seconds(pollSec),
                      [this]() { return keyRotationStopRequested_; }
                    ))
                {
                    return;
                }
                lock.unlock();
                if (keyRotationCoordinator_)
                {
                    try
                    {
                        std::string prevKid;
                        std::vector<std::string> prevKids;
                        if (jwkManager_)
                        {
                            prevKid = jwkManager_->getKeyId();
                            auto jwks = jwkManager_->getJwks();
                            if (jwks.isMember("keys") && jwks["keys"].isArray())
                            {
                                for (const auto &k : jwks["keys"])
                                {
                                    if (k.isMember("kid") && k["kid"].isString())
                                        prevKids.push_back(k["kid"].asString());
                                }
                            }
                        }
                        const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                              std::chrono::system_clock::now().time_since_epoch()
                        )
                                              .count();
                        if (keyRotationCoordinator_->refreshOnce(now) && jwkManager_)
                        {
                            const std::string newKid = jwkManager_->getKeyId();
                            if (!newKid.empty() && newKid != prevKid)
                            {
                                fulla::common::observability::AuditEvent ev;
                                ev.actorType = "system";
                                ev.actorId = "key_rotation_coordinator";
                                ev.action = fulla::common::observability::audit_events::kJwkRotated;
                                ev.targetType = "jwk";
                                ev.targetId = newKid;
                                ev.outcome = "success";
                                ev.details["previous_kid"] = prevKid;
                                ev.details["active_kid"] = newKid;
                                fulla::drogon::observability::AuditLogger::log(ev);
                            }
                            std::vector<std::string> newKids;
                            auto jwks = jwkManager_->getJwks();
                            if (jwks.isMember("keys") && jwks["keys"].isArray())
                            {
                                for (const auto &k : jwks["keys"])
                                {
                                    if (k.isMember("kid") && k["kid"].isString())
                                        newKids.push_back(k["kid"].asString());
                                }
                            }
                            for (const auto &oldK : prevKids)
                            {
                                if (std::find(newKids.begin(), newKids.end(), oldK) == newKids.end())
                                {
                                    fulla::common::observability::AuditEvent ev;
                                    ev.actorType = "system";
                                    ev.actorId = "key_rotation_coordinator";
                                    ev.action =
                                      fulla::common::observability::audit_events::kJwkRevoked;
                                    ev.targetType = "jwk";
                                    ev.targetId = oldK;
                                    ev.outcome = "success";
                                    fulla::drogon::observability::AuditLogger::log(ev);
                                }
                            }
                        }
                    }
                    catch (const std::exception &e)
                    {
                        LOG_ERROR << "OAuth2Plugin: key rotation poll threw exception: " << e.what();
                    }
                    catch (...)
                    {
                        LOG_ERROR << "OAuth2Plugin: key rotation poll threw unknown exception";
                    }
                }
            }
        });
    }
    else
    {
        if (oidcCfg.isMember("jwks_cache_max_age_seconds") &&
            oidcCfg["jwks_cache_max_age_seconds"].isInt64() &&
            oidcCfg["jwks_cache_max_age_seconds"].asInt64() >= 0)
        {
            jwksCacheMaxAgeSeconds_ = oidcCfg["jwks_cache_max_age_seconds"].asInt64();
        }
        else
        {
            jwksCacheMaxAgeSeconds_ = fulla::oauth2::kDefaultJwksCacheMaxAgeStaticSeconds;
        }
        // #102: honor init() failure. A false return previously left the server
        // running with an UNINITIALIZED JwkManager (signJwt "" -> id_tokens
        // silently dropped, empty JWKS). Drogon plugin init has no failure
        // channel, so mirror main.cc's validate-failure handling and exit.
        const bool jwkOk = jwkManager->init(oidcCfg);
        if (!jwkOk)
        {
            LOG_FATAL << "OAuth2Plugin: JwkManager initialization failed (see the "
                         "JwkManager log above) -- refusing to start (#102)";
            ::exit(1);
        }
    }
    // Publish as shared_ptr<const JwkManager>: read-only from here on (mutations
    // only happen inside KeyRotationCoordinator via atomic snapshot swap).
    jwkManager_ = jwkManager;

    // M2b Task 17 slice 11: issuer is now a TokenService constructor
    // parameter (read once, here, at startup) rather than being read via
    // drogon::app().getCustomConfig() at id_token-issuance time -- same
    // config value, same default, just read at a different (equally
    // startup-time) point.
    std::string issuer = "http://localhost:5555";
    const auto &customConfig = drogon::app().getCustomConfig();
    if (customConfig.isMember("metadata") && customConfig["metadata"].isMember("issuer"))
    {
        issuer = customConfig["metadata"]["issuer"].asString();
    }
    // F-016: normalize a trailing slash once, at the single startup read, so
    // every consumer (token issuance, introspection backfill, discovery) sees
    // the same byte string and discovery endpoints never produce
    // "https://issuer//oauth2/...".
    while (issuer.size() > 1 && issuer.back() == '/')
        issuer.pop_back();
    issuer_ = issuer;
    // F-016: an http:// issuer is only sane for local development; anything
    // else means tokens/discovery will advertise a non-TLS issuer in a
    // deployment that is presumably reachable over the network.
    if (issuer.rfind("http://", 0) == 0 &&
        issuer.find("localhost") == std::string::npos &&
        issuer.find("127.0.0.1") == std::string::npos &&
        issuer.find("[::1]") == std::string::npos)
    {
        LOG_WARN << "OAuth2Plugin: metadata.issuer \"" << issuer
                 << "\" uses plain http on a non-loopback host; production "
                    "deployments MUST configure an https:// issuer";
    }

    // F-018: configure the process-wide failure rate limiter for the token
    // / introspect / revoke / device-code-polling endpoints. Reads
    // custom_config["auth"]["rate_limit"] once at startup; if absent the
    // built-in defaults stand (30 failures per (ip+client_id) per 60s). The
    // limiter is a function-local singleton, so this single configure() call
    // is seen by all four controllers that consult it.
    {
        fulla::common::utils::RateLimiterConfig rlCfg =
          fulla::common::utils::RateLimiterConfig::defaults();
        if (customConfig.isMember("auth") &&
            customConfig["auth"].isMember("rate_limit") &&
            customConfig["auth"]["rate_limit"].isObject())
        {
            const auto &rl = customConfig["auth"]["rate_limit"];
            if (rl.isMember("max_failures") && rl["max_failures"].isUInt())
                rlCfg.maxFailures =
                  static_cast<std::size_t>(rl["max_failures"].asUInt());
            if (rl.isMember("window_seconds") && rl["window_seconds"].isUInt())
                rlCfg.windowSeconds =
                  std::chrono::seconds(rl["window_seconds"].asUInt());
        }
        fulla::common::utils::RateLimiter::instance().configure(rlCfg);
        LOG_DEBUG << "OAuth2Plugin: rate limiter configured (max_failures="
                  << rlCfg.maxFailures
                  << ", window_seconds=" << rlCfg.windowSeconds.count() << ")";
    }

    // Initialize Services
    // M3 Task 24 slice 2 (fulla-sdk-refactor): tokenService_/
    // clientService_ are now the NEW Domain-layer classes
    // (fulla::oauth2::protocol::TokenService/ClientService, Task 17),
    // constructed against the split repository interfaces via
    // LegacyStorageRepositoryBridge (Task 24 slice 1) -- storage_ itself
    // is untouched (still the old oauth2::IOAuth2Storage concrete
    // classes), so this is purely a construction-site change, not a
    // storage migration. Every controller keeps calling
    // plugin->exchangeCodeForToken(...) etc unchanged (OAuth2Plugin was
    // already a clean forwarding facade); only the delegate methods'
    // bodies below (and this construction) know about the new types.
    // Phase 4.6a: clientRepo_/grantRepo_/tokenRepo_/consentRepo_/roleRepo_/
    // userRepo_/subjectMappingRepo_ are now populated by initStorage() directly
    // from the per-backend RepositoryBundle (no bridges, no storage_). The
    // services below consume these handles.
    auto cryptoProvider = std::make_shared<fulla::drogon::adapters::OpenSslCryptoProvider>();
    auto auditSink = std::make_shared<fulla::drogon::adapters::DrogonAuditSink>();
    // M8 Task 40 decision b: publish the Adapter-side observability ports as
    // plugin members so Drogon-layer controllers can emit audit/metrics via
    // fulla::common::ports::* (getAuditSink()/getMetrics()) instead of
    // AuditLogger/Metrics statics.
    auditSink_ = auditSink;
    // #42 Phase 1: metrics_ is now constructed in initStorage() (above) so the
    // Redis cache decorator can receive it at bundle-construction time. The
    // redundant construction that used to live here is removed; metrics_ is
    // already set by the time execution reaches this point.

    // Phase 4.5: roles resolve through StorageRoleProvider's subject-string
    // overload (supportsSubjectLookup()=true) -- byte-equivalent to the legacy
    // single-hop storage_->getUserRoles(subjectString), and retires the
    // LegacyRoleResolutionBridge's synthetic-id/pending-roles shim. The new
    // IRoleProvider port carries the string overload; oauth2::protocol::
    // TokenService prefers it, so no ISubjectResolver is needed (passed null).
    // Phase 4.6a: now backed by roleRepo_ (the identity split-repo), not storage_.
    // P1-8 (#285): the provider also carries the permission path -- the
    // shared RolePermissionResolver (Postgres-backed under DB storage; the
    // compile-time V043-mirror map under memory). Also exposed via
    // getRolePermissionResolver() for AuthorizationFilter's gate-③
    // permission rules.
    rolePermissionResolver_ =
      std::make_shared<fulla::drogon::authz::RolePermissionResolver>(storageType_ != "memory");
    roleProvider_ = std::make_shared<fulla::drogon::adapters::StorageRoleProvider>(
      roleRepo_, rolePermissionResolver_);

    // B10 / Task 45: wire the Domain-layer AuthorizationService (the protocol
    // engine) so /oauth2/authorize can call evaluateScopes() instead of the
    // controller's inline 3-tier chain. The engine needs an ISubjectResolver
    // (to turn "provider:localId" into internalUserId for the consent + role
    // tiers) -- StorageSubjectResolver backs it with subjectMappingRepo_, the
    // same repo IdentityService::getInternalUserId used in the old inline path.
    subjectResolver_ =
      std::make_shared<fulla::drogon::adapters::StorageSubjectResolver>(subjectMappingRepo_);
    // TSan 2026-11-09: the assignment itself is inside the adminScopesMu_
    // handshake — the admin-scope DbLoop callback (initStorage, issued at
    // :75) reads this member under the same lock, and any set it stashed
    // before the service existed is flushed here.
    {
        std::lock_guard<std::mutex> lock(adminScopesMu_);
        authorizationService_ = std::make_shared<fulla::oauth2::protocol::AuthorizationService>(
          clientRepo_, consentRepo_, subjectResolver_, roleProvider_
        );
        if (!pendingAdminScopes_.empty())
        {
            authorizationService_->setAdminScopes(pendingAdminScopes_);
            pendingAdminScopes_.clear();
        }
    }

    // Defect 1.3 fix: services now share ownership of storage_ (shared_ptr),
    // so the storage lifetime is guaranteed to cover every service instead of
    // relying on the implicit "storage_ outlives services" timing convention.
    // The new TokenService continues that guarantee transitively via the
    // repository bridges above, which each hold their own storage_ shared_ptr.
    tokenService_ = std::make_shared<fulla::oauth2::protocol::TokenService>(
      clientRepo_,
      grantRepo_,
      tokenRepo_,
      cryptoProvider,
      auditSink,
      nullptr,        // ISubjectResolver -- not needed; roleProvider_ resolves
                      // roles by subject string directly (phase 4.5).
      roleProvider_,  // IRoleProvider (subject-string path)
      authCodeTtl_,
      accessTokenTtl_,
      refreshTokenTtl_,
      issuer
    );
    tokenService_->setJwkManager(jwkManager_);
    // RFC 8707 (v1.8.0 R2): wire strict default (false) and optional operator
    // transition flags from custom_config.auth.
    {
        bool allowLegacyRebind = false;
        bool allowInsecureResourceUri = false;
        if (customConfig.isMember("auth"))
        {
            if (
              customConfig["auth"].isMember("allow_legacy_unbound_resource_rebind") &&
              customConfig["auth"]["allow_legacy_unbound_resource_rebind"].isBool()
            )
                allowLegacyRebind =
                  customConfig["auth"]["allow_legacy_unbound_resource_rebind"].asBool();
            if (
              customConfig["auth"].isMember("allow_insecure_resource_uri") &&
              customConfig["auth"]["allow_insecure_resource_uri"].isBool()
            )
                allowInsecureResourceUri =
                  customConfig["auth"]["allow_insecure_resource_uri"].asBool();
        }
        tokenService_->setAllowLegacyUnboundResourceRebind(allowLegacyRebind);
        tokenService_->setAllowInsecureResourceUri(allowInsecureResourceUri);
    }
    // N2 (P1) fix: wire shared persistent stores for PAR (V049 Postgres) and
    // private_key_jwt JTI replay protection (Redis SET NX EX preferred,
    // Postgres V051 fallback, memory only in storage_type=memory).
    {
        std::shared_ptr<fulla::oauth2::protocol::IParStore> parStore;
        std::shared_ptr<fulla::oauth2::protocol::IJtiReplayCache> jtiCache;

        ::drogon::orm::DbClientPtr sharedDb;
        if (storageType_ != "memory")
        {
            try
            {
                sharedDb = ::drogon::app().getDbClient();
            }
            catch (...)
            {
                sharedDb = nullptr;
            }
        }
        if (sharedDb)
        {
            parStore = std::make_shared<fulla::drogon::plugin_detail::PostgresParStore>(sharedDb);
        }

        const bool cacheEnabled =
          storageType_ != "memory" && config.isMember("cache") &&
          config["cache"].isMember("enabled") && config["cache"]["enabled"].asBool();
        if (cacheEnabled)
        {
            const std::string redisName =
              config["cache"].get("redis_client_name", "default").asString();
            try
            {
                auto redisClient = ::drogon::app().getRedisClient(redisName);
                if (redisClient)
                {
                    jtiCache =
                      std::make_shared<fulla::drogon::plugin_detail::RedisJtiReplayCache>(
                        redisClient);
                }
            }
            catch (const std::exception &e)
            {
                LOG_WARN << "OAuth2Plugin: Redis JTI replay cache unavailable (" << e.what()
                         << "); falling back to Postgres/memory";
            }
        }
        if (!jtiCache && sharedDb)
        {
            jtiCache =
              std::make_shared<fulla::drogon::plugin_detail::PostgresJtiReplayCache>(sharedDb);
        }

        clientAssertionVerifier_ =
          std::make_shared<fulla::oauth2::protocol::ClientAssertionVerifier>(std::move(jtiCache));
        parService_ = std::make_shared<fulla::oauth2::protocol::ParService>(
          cryptoProvider, std::move(parStore));
        {
            if (sharedDb)
            {
                auto pgDel =
                  std::make_shared<fulla::storage::postgres::PostgresDelegationPolicyRepository>();
                pgDel->initFromConfig(config);
                delegationPolicyRepo_ = std::move(pgDel);
            }
            else
            {
                delegationPolicyRepo_ =
                  std::make_shared<fulla::storage::memory::MemoryDelegationPolicyRepository>();
            }
            bool exchangeEnabled = false;
            int64_t exchangeMaxTtl = fulla::oauth2::protocol::kDefaultExchangeMaxTtlSeconds;
            bool emitActorClaim = true;
            bool allowInsecureForExchange = false;
            auto readExchangeCfg = [&](const Json::Value &obj) {
                if (!obj.isObject())
                    return;
                if (obj.isMember("enabled") && obj["enabled"].isBool())
                    exchangeEnabled = obj["enabled"].asBool();
                if (obj.isMember("max_ttl_seconds") && obj["max_ttl_seconds"].isInt64())
                {
                    const int64_t v = obj["max_ttl_seconds"].asInt64();
                    if (v > 0 && v <= fulla::oauth2::protocol::kMaxAllowedExchangeTtlSeconds)
                        exchangeMaxTtl = v;
                }
                if (obj.isMember("emit_actor_claim") && obj["emit_actor_claim"].isBool())
                    emitActorClaim = obj["emit_actor_claim"].asBool();
            };
            if (customConfig.isMember("oauth2") && customConfig["oauth2"].isMember("token_exchange"))
                readExchangeCfg(customConfig["oauth2"]["token_exchange"]);
            if (config.isMember("token_exchange"))
                readExchangeCfg(config["token_exchange"]);
            if (
              customConfig.isMember("auth") &&
              customConfig["auth"].isMember("allow_insecure_resource_uri") &&
              customConfig["auth"]["allow_insecure_resource_uri"].isBool()
            )
            {
                allowInsecureForExchange =
                  customConfig["auth"]["allow_insecure_resource_uri"].asBool();
            }
            tokenExchangeEnabled_ = exchangeEnabled;
            tokenExchangeService_ =
              std::make_shared<fulla::oauth2::protocol::TokenExchangeService>(
                tokenRepo_,
                delegationPolicyRepo_,
                cryptoProvider,
                auditSink,
                accessTokenTtl_,
                exchangeMaxTtl,
                issuer,
                allowInsecureForExchange,
                emitActorClaim
              );
        }
        {
            bool allowInsecureResourceUri = false;
            if (customConfig.isMember("auth") &&
                customConfig["auth"].isMember("allow_insecure_resource_uri"))
            {
                allowInsecureResourceUri =
                  customConfig["auth"]["allow_insecure_resource_uri"].asBool();
            }
            parService_->setAllowInsecureResourceUri(allowInsecureResourceUri);
        }
    }
    // v1.4.0 M1 (design §2.1 item 3; review 1.4): the org_ctx claim
    // resolver for id_tokens issued in org context (org name + CURRENT
    // roles via the shared ClientOwnersRepository; O7 real-time
    // membership semantics). Constructor-injected like StorageRoleProvider
    // (memory mode passes nullptr -> org_ctx is simply absent).
    {
        // Storage-type-guarded: memory-mode deployments must not reach
        // getDbClient() at all -- in Debug builds Drogon's DbClientManager
        // ASSERTS for an unknown client name (abort, not an exception; the
        // SdkSmoke example caught this on the coverage leg, whose memory
        // config carries "db_clients": []). nullptr resolver -> org_ctx is
        // simply absent.
        ::drogon::orm::DbClientPtr orgCtxDb;
        if (storageType_ != "memory")
        {
            try
            {
                orgCtxDb = ::drogon::app().getDbClient();
            }
            catch (...)
            {
                orgCtxDb = nullptr;
            }
        }
        tokenService_->setOrgContextResolver(
          std::make_shared<fulla::drogon::adapters::StorageOrgContextResolver>(orgCtxDb)
        );
    }
    // P1-3 (#280): claims-mapping publication. The claim_mappings table
    // and the user profile JSON are Postgres concerns regardless of the
    // oauth2 storage type (same single-Postgres-home rule as the M1
    // org-context resolver above); memory mode wires nothing and the
    // TokenService keeps the pre-P1-3 claim set byte-for-byte.
    if (storageType_ != "memory")
    {
        ::drogon::orm::DbClientPtr claimsDb;
        try
        {
            claimsDb = ::drogon::app().getDbClient();
        }
        catch (...)
        {
            claimsDb = nullptr;
        }
        if (claimsDb)
        {
            // P1-5 benchmark follow-up: wrap the storage provider in the
            // process-local cache — without it every userinfo/refresh/code
            // issuance re-queried claim_mappings (userinfo scenario -18%
            // QPS in the v1.6.0 five-scenario gate). Write paths call
            // refreshMappedClaimNames() which also invalidates this cache,
            // so CRUD stays immediately visible; TTL only bounds staleness
            // for out-of-process writes.
            claimMappingsCache_ =
              std::make_shared<fulla::drogon::adapters::CachedClaimMappingsProvider>(
                std::make_shared<fulla::drogon::adapters::StorageClaimMappingsProvider>(
                  claimsDb));
            claimMappingsProvider_ = claimMappingsCache_;
            tokenService_->setClaimMappingsProvider(claimMappingsProvider_);
            tokenService_->setUserProfileResolver(
              [claimsDb](const std::string &subject,
                         std::function<void(std::optional<std::string>)> &&cb) {
                  fulla::drogon::adapters::resolveUserProfileJson(
                    claimsDb, subject, std::move(cb));
              });
            refreshMappedClaimNames();
        }
    }
    // v1.4.0 M2 (design §2.2, R-M2-1): the org-consent half of the
    // authorize-time consent UNION. Same storage-type guard and the same
    // single Postgres home as the M1 org-context resolver above -- org
    // rows live in Postgres regardless of the oauth2 storage type, so a
    // redis deployment resolves the union through here too; memory mode
    // keeps the personal-consent-only decision (nullptr -> no org half).
    {
        ::drogon::orm::DbClientPtr orgConsentDb;
        if (storageType_ != "memory")
        {
            try
            {
                orgConsentDb = ::drogon::app().getDbClient();
            }
            catch (...)
            {
                orgConsentDb = nullptr;
            }
        }
        authorizationService_->setOrgConsentResolver(
          std::make_shared<fulla::drogon::adapters::StorageOrgConsentResolver>(orgConsentDb)
        );
    }
    // P0-1 (#255): normalize legacy numeric-subject refresh families to the
    // UUID public_sub once, at rotation (fail-closed on mapping miss —
    // TokenService rejects rather than guessing). Same storage-type guard
    // as the M1/M2 blocks above: memory mode leaves the normalizer unwired
    // (it holds no legacy families by construction).
    {
        ::drogon::orm::DbClientPtr normalizeDb;
        if (storageType_ != "memory")
        {
            try
            {
                normalizeDb = ::drogon::app().getDbClient();
            }
            catch (...)
            {
                normalizeDb = nullptr;
            }
        }
        if (normalizeDb)
        {
            tokenService_->setSubjectNormalizer(
              [normalizeDb](
                const std::string &subject,
                std::function<void(std::optional<std::string>)> &&cb
              ) {
                  auto cbShared = std::make_shared<
                    std::function<void(std::optional<std::string>)>>(std::move(cb));
                  try
                  {
                      auto repo = std::make_shared<
                        fulla::storage::postgres::ClientOwnersRepository>(normalizeDb);
                      repo->findUserIdBySubject(
                        subject,
                        [normalizeDb, cbShared](std::optional<int32_t> internalId) {
                            if (!internalId)
                            {
                                (*cbShared)(std::nullopt);
                                return;
                            }
                            try
                            {
                                ::drogon::orm::Mapper<drogon_model::fulla_db::Users>(normalizeDb)
                                  .findBy(
                                    ::drogon::orm::Criteria(
                                      drogon_model::fulla_db::Users::Cols::_id,
                                      ::drogon::orm::CompareOperator::EQ,
                                      *internalId
                                    ),
                                    [cbShared](
                                      const std::vector<drogon_model::fulla_db::Users> &users
                                    ) {
                                        const std::string sub =
                                          users.empty() ? "" : users[0].getValueOfPublicSub();
                                        (*cbShared)(
                                          sub.empty() ? std::nullopt
                                                      : std::optional<std::string>{sub}
                                        );
                                    },
                                    [cbShared](const ::drogon::orm::DrogonDbException &e) {
                                        LOG_WARN << "P0-1 subject normalization user lookup "
                                                    "failed: "
                                                 << e.base().what();
                                        (*cbShared)(std::nullopt);
                                    }
                                  );
                            }
                            catch (...)
                            {
                                (*cbShared)(std::nullopt);
                            }
                        });
                  }
                  catch (...)
                  {
                      (*cbShared)(std::nullopt);
                  }
              });
        }
    }
    clientService_ = std::make_shared<fulla::oauth2::protocol::ClientService>(clientRepo_);
    identityService_ = std::make_shared<fulla::identity::IdentityService>(
      fulla::identity::IdentityService::Repos{
        roleRepo_, userRepo_, subjectMappingRepo_, consentRepo_
      }
    );

    // Initialize Cleanup Service (Phase 4.2: now keyed on the NEW split repos,
    // not storage_. grantRepo is the local bridge over storage_; tokenRepo_ is
    // the member retained in 4.1.)
    // #83: postgres deployments also schedule ensure_audit_partitions() on the
    // same cycle (V025's partition horizon). The DbClient is resolved ONLY in
    // the postgres branch -- in memory mode there is no db_clients entry and
    // getDbClient() is a process-terminating assert, not a throw.
    if (storageType_ == "postgres")
    {
        try
        {
            cleanupService_ = std::make_shared<fulla::drogon::OAuth2CleanupService>(
              grantRepo_, tokenRepo_, drogon::app().getDbClient(), true
            );
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "OAuth2Plugin: audit partition maintenance disabled (DbClient "
                        "unavailable): "
                     << e.what();
        }
    }
    if (!cleanupService_)
        cleanupService_ =
          std::make_shared<fulla::drogon::OAuth2CleanupService>(grantRepo_, tokenRepo_);
    double cleanupInterval = config.get("cleanup_interval_seconds", 3600.0).asDouble();
    cleanupService_->start(cleanupInterval);

    // #102: in production, confidential clients with default/empty secrets
    // must fail startup. ConfigManager::validate covers CONFIG-declared
    // clients (memory-storage mode); with storage_type=postgres the registry
    // lives in the DB, so scan it here. The getDbClient() call is strictly
    // gated on storageType_ == "postgres" (in memory mode there is no db_clients
    // entry and the call is a process-terminating assert, not a throw). All
    // three failure paths are fail-closed: production must not boot past an
    // unauditable client registry.
    {
        // Read through ConfigManager so .env and the process environment are
        // decided the same way here as in JwkManager and the server assembly.
        const char *fullaEnv = fulla::common::config::ConfigManager::getEnv("FULLA_ENV");
        const bool isProduction = fullaEnv && std::string(fullaEnv) == "production";
        if (isProduction && storageType_ == "postgres")
        {
            try
            {
                auto db = drogon::app().getDbClient();
                drogon::orm::Mapper<drogon_model::fulla_db::Oauth2Clients> clientMapper(db);
                clientMapper.findAll(
                  [](const std::vector<drogon_model::fulla_db::Oauth2Clients> &rows) {
                      for (const auto &row : rows)
                      {
                          if (row.getValueOfClientType() == "PUBLIC")
                              continue;  // PKCE public clients do not authenticate with a secret
                          const std::string &secret = row.getValueOfClientSecret();
                          if (secret.empty() || secret == "123456" || secret == "password")
                          {
                              LOG_FATAL << "OAuth2Plugin: production startup refused: client '"
                                        << row.getValueOfClientId()
                                        << "' has an empty/default client_secret (#102). Set a "
                                           "strong secret before enabling FULLA_ENV=production.";
                              ::exit(1);
                          }
                      }
                  },
                  [](const drogon::orm::DrogonDbException &e) {
                      LOG_FATAL << "OAuth2Plugin: production client-secret scan failed: "
                                << e.base().what() << " (#102) -- refusing to start";
                      ::exit(1);
                  });
            }
            catch (const std::exception &e)
            {
                LOG_FATAL << "OAuth2Plugin: production client-secret scan could not run: "
                          << e.what() << " (#102) -- refusing to start";
                ::exit(1);
            }
        }
    }

    LOG_INFO << "OAuth2Plugin initialized with storage type: " << storageType_;
}

void OAuth2Plugin::initStorage(const Json::Value &config)
{
    // Phase 1.5d (Task 39): storage_ (the god IOAuth2Storage) is gone. The
    // plugin constructs the per-backend RepositoryBundle (Memory/Postgres/
    // Redis) for the 4 oauth2 repos and extracts those handles into members;
    // the 3 identity repos are constructed SEPARATELY from the NEW
    // fulla::identity::* backing stores (PostgresIdentityRepository /
    // MemoryIdentityRepository), which multiply-inherit all 3 interfaces so a
    // single shared instance backs roleRepo_/userRepo_/subjectMappingRepo_.
    // The bundle's own 3 identity accessors are intentionally NOT called
    // here (they return the legacy oauth2::* types; 1.5e deletes them).
    storageType_ = config.get("storage_type", "memory").asString();

    // #42 Phase 1: construct the IMetrics port once here (not later in
    // initAndStart) so the Redis cache decorator below can receive it. The
    // assignment is idempotent — initAndStart no longer re-creates it.
    if (!metrics_)
        metrics_ = fulla::drogon::plugin::detail::createConfiguredMetrics(config);

    // Helper: assign the 4 oauth2 repos from a bundle + the 3 identity repos
    // from a single identity-repo shared_ptr.
    auto assignOAuth2 = [this](
                          std::shared_ptr<fulla::oauth2::repository::IClientRepository> c,
                          std::shared_ptr<fulla::oauth2::repository::IGrantRepository> g,
                          std::shared_ptr<fulla::oauth2::repository::ITokenRepository> t,
                          std::shared_ptr<fulla::oauth2::repository::IConsentRepository> cn
                        ) {
        clientRepo_ = std::move(c);
        grantRepo_ = std::move(g);
        tokenRepo_ = std::move(t);
        consentRepo_ = std::move(cn);
    };

    if (storageType_ == "postgres")
    {
        fulla::storage::postgres::PostgresRepositoryBundle bundle;
        bundle.initFromConfig(config["postgres"]);

        // #42 Phase 1: optionally wrap the client repository in the Redis L2
        // cache decorator (design postgres-redis-cache-design.md §5.1/§5.6).
        // Default OFF (cache.enabled defaults to false). When ON, fetch the
        // configured Redis client by name (S3: redis_client_name actually
        // drives getRedisClient, default "default") and construct the decorator
        // around the plain Postgres client impl. A null Redis client is legal:
        // the decorator soft-fails to Postgres (§5.5). Token/grant/consent
        // repos pass through unwrapped in Phase 1 (§5.2: token caching is
        // Phase 2; grant/consent are not cached).
        std::shared_ptr<fulla::oauth2::repository::IClientRepository> clientRepo =
          bundle.clientRepository();
        std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokenRepo =
          bundle.tokenRepository();
        bool cacheEnabled =
          config.isMember("cache") && config["cache"].isMember("enabled") &&
          config["cache"]["enabled"].asBool();
        if (cacheEnabled)
        {
            std::string redisName =
              config["cache"].get("redis_client_name", "default").asString();
            int clientTtl = 300;
            int accessTokenMaxTtl = 60;
            if (config["cache"].isMember("ttl_seconds"))
            {
                const auto &ttl = config["cache"]["ttl_seconds"];
                if (ttl.isMember("client") && ttl["client"].isInt())
                    clientTtl = ttl["client"].asInt();
                if (ttl.isMember("access_token_max") && ttl["access_token_max"].isInt())
                    accessTokenMaxTtl = ttl["access_token_max"].asInt();
            }
            // #79: delay before the invalidation hooks' second (race-closing)
            // DEL. Default kDefaultDoubleDeleteDelayMs; the helper clamps to
            // [50, 2000].
            int doubleDeleteDelayMs =
              config["cache"].get("invalidation_double_delete_delay_ms", 200).asInt();
            ::drogon::nosql::RedisClientPtr redisClient;
            try
            {
                redisClient = ::drogon::app().getRedisClient(redisName);
            }
            catch (const std::exception &e)
            {
                // Soft-fail: cache disabled at runtime, plain Postgres path used.
                // Not an error — a deployment may enable the config flag before
                // standing up the Redis instance; the decorator handles a null
                // client as a pure pass-through (§5.5).
                LOG_WARN << "OAuth2Plugin: cache.enabled=true but Redis client '"
                         << redisName << "' unavailable (" << e.what()
                         << "); cache decorator will pass through to Postgres";
            }
            // Wave-2 P1: user profile/roles read cache (S6 path). TTLs follow
            // the same cache.ttl_seconds block (user_profile / user_roles).
            int userProfileTtl = fulla::drogon::userreadcache::kDefaultProfileTtlSeconds;
            int userRolesTtl = fulla::drogon::userreadcache::kDefaultRolesTtlSeconds;
            if (config["cache"].isMember("ttl_seconds"))
            {
                const auto &ttlCfg = config["cache"]["ttl_seconds"];
                if (ttlCfg.isMember("user_profile") && ttlCfg["user_profile"].isInt())
                    userProfileTtl = ttlCfg["user_profile"].asInt();
                if (ttlCfg.isMember("user_roles") && ttlCfg["user_roles"].isInt())
                    userRolesTtl = ttlCfg["user_roles"].asInt();
            }
            fulla::drogon::UserReadCache::instance().configure(
              redisClient, userProfileTtl, userRolesTtl
            );
            if (redisClient)
            {
                ::fulla::drogon::UserCacheInvalidator::instance().registerHook(
                  [redisClient, metrics = metrics_, doubleDeleteDelayMs](const std::string &subject) {
                      // In-process memo first (synchronous), then the Redis
                      // DELs through the shared double-delete helper (#79
                      // race closure; #80 failure observability).
                      fulla::drogon::UserReadCache::instance().dropMemo(subject);
                      for (const char *kind : {"profile", "roles"})
                      {
                          std::string key =
                            std::string("fulla:cache:user:") + kind + ":" + subject;
                          fulla::storage::redis::invalidateWithDoubleDelete(
                            redisClient, key, metrics, "user", doubleDeleteDelayMs
                          );
                      }
                  }
                );
            }
            // Phase 1: client cache.
            clientRepo = std::make_shared<fulla::storage::redis::RedisCachedClientRepository>(
              bundle.clientRepository(), redisClient, metrics_, clientTtl
            );
            // Wave-2 P0: register the write-path invalidation hook so client
            // updates/deletes/scope changes revoke the cached row immediately
            // (validateClient now trusts the cached row's secret/scope data;
            // a lost DEL is bounded by the client TTL).
            if (redisClient)
            {
                ::fulla::drogon::ClientCacheInvalidator::instance().registerHook(
                  [redisClient, metrics = metrics_, doubleDeleteDelayMs](const std::string &clientId) {
                      // #79/#80: same shared double-delete helper as the user
                      // keys — immediate DEL (+retry, WARN/ERROR, counter) and
                      // the delayed race-closing second DEL.
                      fulla::storage::redis::invalidateWithDoubleDelete(
                        redisClient,
                        "fulla:cache:client:" + clientId,
                        metrics,
                        "client",
                        doubleDeleteDelayMs
                      );
                  }
                );
            }
            // Phase 2: token cache (getAccessToken + introspectToken + revoke
            // invalidation + negative cache). grant/consent stay unwrapped
            // (§5.2: not cached).
            // Note: the token decorator's revoke-path double-delete uses the
            // shared helper's default delay (its negative-marker ordering
            // already self-corrects racing refills on the next read; the
            // config knob below scopes to the client/user hook DELs only).
            tokenRepo = std::make_shared<fulla::storage::redis::RedisCachedTokenRepository>(
              bundle.tokenRepository(), redisClient, metrics_, accessTokenMaxTtl
            );
            LOG_INFO << "OAuth2Plugin: Redis cache ENABLED (client + token lookups)"
                     << " (redis_client_name='" << redisName << "', client_ttl=" << clientTtl
                     << "s, access_token_max_ttl=" << accessTokenMaxTtl << "s)";
        }

        assignOAuth2(
          clientRepo,
          bundle.grantRepository(),
          tokenRepo,
          bundle.consentRepository()
        );

        // Resolve the same DbClientPtr the bundle's PostgresRepositoryBase
        // uses (db_client_name from the postgres config block, default
        // "default"), then construct the NEW identity backing store. Mirrors
        // OAuth2Server/bootstrap/IdentityAssembly.cc's construction.
        std::string dbClientName = config["postgres"].get("db_client_name", "default").asString();
        auto dbClient = drogon::app().getDbClient(dbClientName);
        auto identityRepo =
          std::make_shared<fulla::storage::postgres::PostgresIdentityRepository>(dbClient);
        // One instance backs all 3 identity interfaces (multiple inheritance).
        roleRepo_ = identityRepo;
        userRepo_ = identityRepo;
        subjectMappingRepo_ = identityRepo;

        LOG_INFO << "Using PostgreSQL storage backend (RepositoryBundle)";

        // #43 §5.5: load the admin-scope set from oauth2_scopes.requires_admin_role
        // and inject it into AuthorizationService so Tier-2 is fully data-driven
        // (no hardcoded list). Async callback + Mapper + Criteria per
        // db-operations.md; on error the constructor's safe default remains.
        try
        {
            drogon::orm::Mapper<drogon_model::fulla_db::Oauth2Scopes> scopeMapper(dbClient);
            scopeMapper.findBy(
              drogon::orm::Criteria(
                drogon_model::fulla_db::Oauth2Scopes::Cols::_requires_admin_role,
                drogon::orm::CompareOperator::EQ,
                true
              ),
              // M6: [this] is safe -- OAuth2Plugin is a Drogon plugin
              // (process-level singleton, bare-pointer managed by Drogon,
              // lifetime spans the entire process run). Same pattern as
              // the other plugin callbacks in this file.
              //
              // TSan 2026-11-09: this query is issued from initStorage
              // (:75) but authorizationService_ is constructed ~150 lines
              // later in initAndStart — the DbLoop callback used to read
              // the member unsynchronized AND silently drop the loaded set
              // when it arrived first. The mutex-ordered handshake: stash
              // the set as pending if the service does not exist yet; the
              // constructor site flushes it under the same lock.
              [this](const std::vector<drogon_model::fulla_db::Oauth2Scopes> &rows) {
                  std::unordered_set<std::string> adminScopes;
                  adminScopes.reserve(rows.size());
                  for (const auto &row : rows)
                      adminScopes.insert(row.getValueOfName());
                  LOG_INFO << "Loaded " << adminScopes.size()
                           << " admin-scoped entries from DB (oauth2_scopes.requires_admin_role)";
                  // P1-8 chain②: the same set backs IdentityService's
                  // scopeRequiresAdminRole (was a hardcoded list).
                  fulla::identity::IdentityService::setAdminScopeClass(
                    std::unordered_set<std::string>(adminScopes));
                  std::lock_guard<std::mutex> lock(adminScopesMu_);
                  if (authorizationService_)
                      authorizationService_->setAdminScopes(adminScopes);
                  else
                      pendingAdminScopes_ = std::move(adminScopes);
              },
              [](const drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "OAuth2Plugin: failed to load admin scopes from DB ("
                            << "falling back to default set): " << e.base().what();
              }
            );
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "OAuth2Plugin: admin-scope Mapper construction failed: " << e.what();
        }
    }
    else if (storageType_ == "redis")
    {
        // PR #47 review (Owner #2): if cache.enabled=true but the storage
        // backend is not postgres, the cache decorator is never applied (it
        // only wraps the Postgres client repo). Warn so operators don't
        // silently get no caching.
        if (config.isMember("cache") && config["cache"].isMember("enabled") &&
            config["cache"]["enabled"].asBool())
        {
            LOG_WARN << "OAuth2Plugin: cache.enabled=true is ignored for "
                         "storage_type=\"redis\"; the cache layer is only "
                         "applied to the postgres backend";
        }
        // F-005: standalone Redis storage is DEPRECATED. Its refresh-token
        // persistence was always a no-op (rotation/reuse-cascade silently
        // non-functional); the supported production topology is postgres
        // storage + (future) redis cache layer. The mode still boots for
        // backward compatibility, but refresh_token grant is rejected
        // explicitly (see refreshAccessToken) instead of failing with a
        // misleading invalid_grant.
        LOG_ERROR << "OAuth2Plugin: storage_type=\"redis\" is DEPRECATED and "
                     "will be removed. Refresh-token rotation is NOT "
                     "functional in this mode (refresh_token grant is "
                     "rejected). Use storage_type=\"postgres\"; Redis will "
                     "return only as a cache layer in front of Postgres.";
        std::string clientName = config["redis"].get("client_name", "default").asString();
        fulla::storage::redis::RedisRepositoryBundle bundle(clientName);
        assignOAuth2(
          bundle.clientRepository(),
          bundle.grantRepository(),
          bundle.tokenRepository(),
          bundle.consentRepository()
        );

        // Phase 1.5c decision: there is NO new Redis identity impl (the
        // legacy Redis identity repos were always placeholders that returned
        // nullopt / {"user"}). Fall back to MemoryIdentityRepository so the
        // identity path stays functional without a real Redis user store.
        LOG_WARN << "OAuth2Plugin: redis storage_type has no dedicated "
                    "identity backend; using MemoryIdentityRepository as a "
                    "placeholder (role lookups default to {\"user\"}, no "
                    "real user store)";
        auto identityRepo =
          std::make_shared<fulla::storage::memory::MemoryIdentityRepository>();
        // Unconditional call (Phase 7 regression fix): the legacy path always
        // passed config["admin_users"] (null when absent), and
        // initAdminRoles' no-config branch injects the default
        // admin -> {admin, user} mapping. Gating on isMember() made that
        // branch unreachable and dropped the default admin roles.
        identityRepo->initAdminRoles(config["admin_users"]);
        roleRepo_ = identityRepo;
        userRepo_ = identityRepo;
        subjectMappingRepo_ = identityRepo;
    }
    else
    {
        // PR #47 review (Owner #2): same no-op warning as the redis branch.
        if (config.isMember("cache") && config["cache"].isMember("enabled") &&
            config["cache"]["enabled"].asBool())
        {
            LOG_WARN << "OAuth2Plugin: cache.enabled=true is ignored for "
                         "storage_type=\"memory\"; the cache layer is only "
                         "applied to the postgres backend";
        }
        fulla::storage::memory::MemoryRepositoryBundle bundle;
        if (config.isMember("clients"))
            bundle.initFromConfig(config["clients"]);
        assignOAuth2(
          bundle.clientRepository(),
          bundle.grantRepository(),
          bundle.tokenRepository(),
          bundle.consentRepository()
        );

        // Memory backend: NEW identity backing store, with the admin role map
        // populated from the same "admin_users" config block the legacy
        // MemoryRoleRepository::initFromConfig consumed.
        auto identityRepo =
          std::make_shared<fulla::storage::memory::MemoryIdentityRepository>();
        // Unconditional: see the redis-branch note above (missing key -> null
        // -> initAdminRoles injects the legacy default admin mapping).
        identityRepo->initAdminRoles(config["admin_users"]);
        roleRepo_ = identityRepo;
        userRepo_ = identityRepo;
        subjectMappingRepo_ = identityRepo;
    }
}

void OAuth2Plugin::shutdown()
{
    // Explicit destruction order (defect 1.3 fix): stop the cleanup timer
    // first so no new cleanup callback is dispatched, then release the service
    // objects, and finally drop the repository handles. Because the services
    // share ownership of the repos (shared_ptr), releasing them before resetting
    // the repo handles guarantees the underlying storage outlives every
    // service. Any in-flight async callback that captured a repo shared_ptr
    // keeps the relevant object alive until it completes, so the storage is
    // destroyed only after the last user is gone.
    //
    // Defect 1.8 (self-capture interaction): the split-repository classes
    // capture `auto self = shared_from_this();` in their async continuations, so
    // a reset() here may only drop OUR reference; if a Redis/DB callback is
    // still in flight, the last reference is held by that continuation and the
    // repo's destructor runs on the redis/DB client's loop thread once the
    // callback completes. The shared-ownership guarantee makes that deferred
    // destruction safe. We intentionally do not add extra synchronization here:
    // the strong `self` reference is the lifetime contract.
    {
        std::lock_guard<std::mutex> lock(keyRotationStopMutex_);
        keyRotationStopRequested_ = true;
    }
    keyRotationStopCv_.notify_all();
    if (keyRotationThread_.joinable())
        keyRotationThread_.join();
    keyRotationCoordinator_.reset();

    if (cleanupService_)
        cleanupService_->stop();

    ::fulla::drogon::ClientCacheInvalidator::instance().registerHook({});
    ::fulla::drogon::UserCacheInvalidator::instance().registerHook({});
    ::fulla::drogon::UserReadCache::instance().reset();

    cleanupService_.reset();
    {
        std::lock_guard<std::mutex> lock(adminScopesMu_);
        authorizationService_.reset();
        pendingAdminScopes_.clear();
    }
    tokenService_.reset();
    clientAssertionVerifier_.reset();
    parService_.reset();
    clientService_.reset();
    identityService_.reset();
    subjectResolver_.reset();
    roleProvider_.reset();
    rolePermissionResolver_.reset();
    claimMappingsCache_.reset();
    claimMappingsProvider_.reset();

    // Drop the repository handles (releases the bundle's underlying state once
    // the last in-flight callback completes).
    clientRepo_.reset();
    grantRepo_.reset();
    tokenRepo_.reset();
    consentRepo_.reset();
    roleRepo_.reset();
    userRepo_.reset();
    subjectMappingRepo_.reset();

    jwkManager_.reset();
    auditSink_.reset();
    metrics_.reset();
    if (ownerStatusMemo_)
    {
        std::lock_guard<std::mutex> lock(ownerStatusMemo_->ownerStatusMutex_);
        ownerStatusMemo_->ownerStatusCache_.clear();
    }
}

// ========== Delegate to Services ==========

void OAuth2Plugin::validateClient(
  const std::string &clientId,
  const std::string &clientSecret,
  std::function<void(bool)> &&callback
)
{
    clientService_->validateClient(clientId, clientSecret, std::move(callback));
}

void OAuth2Plugin::validateClientForAuthorize(
  const std::string &clientId,
  std::function<void(bool)> &&callback
)
{
    // #233: existence + governance only, never a secret check. The authorize
    // endpoint is a front-channel endpoint (RFC 6749 3.1) with no client
    // credentials to present; the previous empty-secret validateClient call
    // therefore rejected every CONFIDENTIAL client. getClient resolves
    // unknown, soft-deleted (V035) and suspended clients to nullopt, so a
    // non-nullopt row means the request proceeds to redirect_uri/PKCE/consent
    // validation. Token-endpoint client authentication is unaffected.
    if (!clientRepo_)
    {
        LOG_ERROR << "OAuth2Plugin::validateClientForAuthorize: client repository not available";
        callback(false);
        return;
    }
    clientRepo_->getClient(
      clientId,
      [callback = std::move(callback)](
        std::optional<fulla::oauth2::model::OAuth2Client> client) mutable {
          callback(client.has_value());
      }
    );
}

void OAuth2Plugin::validateRedirectUri(
  const std::string &clientId,
  const std::string &redirectUri,
  std::function<void(bool)> &&callback
)
{
    clientService_->validateRedirectUri(clientId, redirectUri, std::move(callback));
}

void OAuth2Plugin::validatePostLogoutRedirectUri(
  const std::string &clientId,
  const std::string &redirectUri,
  std::function<void(bool)> &&callback
)
{
    clientService_->validatePostLogoutRedirectUri(clientId, redirectUri, std::move(callback));
}

void OAuth2Plugin::checkCodeIssuanceGuards(
  const std::string &clientId,
  const std::string &redirectUri,
  const std::string &scope,
  CodeIssuanceGuardCallback &&callback
)
{
    // P0-4: single chokepoint for the three RFC 6749 hard requirements the
    // non-authorize issuance paths skipped: client existence (2.2),
    // registered-redirect_uri exact match (3.1.2.3) and scope containment in
    // the client's registered allowlist (3.3). An empty requested scope is
    // allowed (matching authorize's behavior — no scopes requested).
    if (clientId.empty() || redirectUri.empty())
    {
        callback({false,
                  "VALIDATION_MISSING_REQUIRED_FIELD",
                  "code issuance requires client_id and redirect_uri"});
        return;
    }
    if (!clientRepo_)
    {
        callback({false, "INTERNAL_ERROR", "client repository not available"});
        return;
    }
    clientRepo_->getClient(
      clientId,
      [clientId, redirectUri, scope, callback = std::move(callback)](
        std::optional<fulla::oauth2::model::OAuth2Client> clientOpt) mutable {
          if (!clientOpt)
          {
              callback({false,
                        "VALIDATION_INVALID_INPUT",
                        "unknown client_id '" + clientId + "'"});
              return;
          }
          fulla::oauth2::model::Client aggregate(std::move(*clientOpt));
          if (!aggregate.isRegisteredRedirectUri(redirectUri))
          {
              // Code-issuance paths have their own code --
              // 3013's message is end_session-specific (it talks about the
              // logout redirect) and misled login integrators.
              callback({false,
                        "VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED",
                        "redirect_uri is not registered for client '" + clientId + "'"});
              return;
          }
          if (!scope.empty() && !aggregate.allowsAllScopes(scope))
          {
              callback({false,
                        "VALIDATION_INVALID_INPUT",
                        "requested scope exceeds the scopes registered for client '" +
                          clientId + "'"});
              return;
          }
          callback({true, "", ""});
      }
    );
}

void OAuth2Plugin::generateAuthorizationCode(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId
)
{
    tokenService_->generateAuthorizationCode(
      clientId,
      subject,
      scope,
      redirectUri,
      codeChallenge,
      codeChallengeMethod,
      nonce,
      std::move(callback),
      authTime,
      amr,
      orgId
    );
}

void OAuth2Plugin::generateAuthorizationCodeWithResources(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId,
  const std::optional<std::vector<std::string>> &approvedResources
)
{
    tokenService_->generateAuthorizationCodeWithResources(
      clientId,
      subject,
      scope,
      redirectUri,
      codeChallenge,
      codeChallengeMethod,
      nonce,
      std::move(callback),
      authTime,
      amr,
      orgId,
      approvedResources
    );
}

void OAuth2Plugin::generateAuthorizationCodeWithPolicy(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId,
  const std::optional<std::vector<std::string>> &approvedResources,
  const std::optional<bool> &offlineGranted
)
{
    tokenService_->generateAuthorizationCodeWithPolicy(
      clientId,
      subject,
      scope,
      redirectUri,
      codeChallenge,
      codeChallengeMethod,
      nonce,
      std::move(callback),
      authTime,
      amr,
      orgId,
      approvedResources,
      offlineGranted
    );
}

void OAuth2Plugin::exchangeCodeForToken(
  const std::string &code,
  const std::string &clientId,
  const std::string &clientSecret,
  const std::string &redirectUri,
  const std::string &codeVerifier,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    tokenService_->exchangeCodeForToken(
      code, clientId, clientSecret, redirectUri, codeVerifier, std::move(callback), resource
    );
}

void OAuth2Plugin::exchangeCodeForAuthenticatedClient(
  const std::string &code,
  const std::string &clientId,
  const std::string &redirectUri,
  const std::string &codeVerifier,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    tokenService_->exchangeCodeForAuthenticatedClient(
      code, clientId, redirectUri, codeVerifier, std::move(callback), resource
    );
}

void OAuth2Plugin::refreshAccessToken(
  const std::string &refreshToken,
  const std::string &clientId,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    refreshAccessTokenWithScope(refreshToken, clientId, std::move(callback), resource, {});
}

void OAuth2Plugin::refreshAccessTokenWithScope(
  const std::string &refreshToken,
  const std::string &clientId,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource,
  const fulla::oauth2::protocol::RefreshScopeRequest &requestedScope
)
{
    // F-005: the deprecated standalone Redis backend has no refresh persistence.
    if (fulla::drogon::detail::rejectUnsupportedRefreshBackend(storageType_, callback))
        return;
    tokenService_->refreshAccessTokenWithScope(
      refreshToken, clientId, std::move(callback), resource, requestedScope
    );
}

void OAuth2Plugin::validateAccessToken(
  const std::string &token,
  std::function<void(std::shared_ptr<AccessToken>)> &&callback
)
{
    // M3 Task 24 slice 2: new TokenService returns
    // shared_ptr<fulla::oauth2::model::OAuth2AccessToken>; convert to
    // the old oauth2::OAuth2AccessToken (== AccessToken alias) at this
    // boundary so every controller call site (which expects the OLD type)
    // is unaffected.
    tokenService_->validateAccessToken(
      token,
      [callback =
         std::move(callback)](std::shared_ptr<fulla::oauth2::model::OAuth2AccessToken> t) {
          if (!t)
          {
              callback(nullptr);
              return;
          }
          callback(std::make_shared<AccessToken>(*t));
      }
    );
}

void OAuth2Plugin::getUserRoles(
  const std::string &userId,
  std::function<void(std::vector<std::string>)> &&callback
)
{
    // Wave-2 P1: Redis cache-aside (soft-fails to the uncached path when the
    // cache is disabled/unavailable). Consumers: userinfo claims, the admin
    // AuthorizationFilter RBAC gate, and the issuance chain's scope checks.
    auto &cache = fulla::drogon::UserReadCache::instance();
    if (cache.enabled())
    {
        cache.getRoles(
          userId,
          std::move(callback),
          [this](const std::string &uid, fulla::drogon::UserReadCache::RolesCallback cb) {
              identityService_->getUserRoles(uid, std::move(cb));
          }
        );
        return;
    }
    identityService_->getUserRoles(userId, std::move(callback));
}

void OAuth2Plugin::getInternalUserId(
  const std::string &subject,
  std::function<void(std::optional<int32_t>)> &&callback
)
{
    // P0-1 (#255): dual-key resolution. The mapping table's local rows are
    // keyed by the NUMERIC internal id (V027 backfill / #143), while every
    // issuance path now hands the UUID public_sub as the subject. A mapping
    // miss therefore falls through to users.public_sub — the same dual-key
    // contract ClientOwnersRepository::findUserIdBySubject already applies
    // for userinfo — instead of failing the caller with 500. The
    // deleted_at IS NULL predicate preserves the mapping path's liveness
    // check (#54) on the fallback leg too.
    auto sharedCb =
      std::make_shared<std::function<void(std::optional<int32_t>)>>(std::move(callback));
    // Memory-mode guard (the M1 Debug-assert pitfall): the mapping repo
    // resolves from memory, and the DB fallback below must never reach
    // getDbClient() in memory deployments (Debug builds ABORT there, not
    // throw). A memory-mode mapping miss resolves to nullopt directly.
    const bool memoryMode = (storageType_ == "memory");
    identityService_->getInternalUserId(
      subject,
      [subject, sharedCb, memoryMode](std::optional<int32_t> viaMapping) mutable {
          if (viaMapping)
          {
              (*sharedCb)(viaMapping);
              return;
          }
          if (memoryMode)
          {
              (*sharedCb)(std::nullopt);
              return;
          }
          ::drogon::orm::DbClientPtr db;
          try
          {
              db = ::drogon::app().getDbClient();
          }
          catch (...)
          {
              db = nullptr;
          }
          if (!db)
          {
              (*sharedCb)(std::nullopt);
              return;
          }
          try
          {
              ::drogon::orm::Mapper<drogon_model::fulla_db::Users>(db)
                .findBy(
                  ::drogon::orm::Criteria(
                    drogon_model::fulla_db::Users::Cols::_public_sub,
                    ::drogon::orm::CompareOperator::EQ,
                    subject
                  ) &&
                    ::drogon::orm::Criteria(
                      drogon_model::fulla_db::Users::Cols::_deleted_at,
                      ::drogon::orm::CompareOperator::IsNull
                    ),
                  [sharedCb](const std::vector<drogon_model::fulla_db::Users> &users) {
                      (*sharedCb)(
                        users.empty() ? std::nullopt
                                      : std::optional<int32_t>{users[0].getValueOfId()}
                      );
                  },
                  [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                      LOG_WARN << "P0-1 dual-key subject fallback failed: " << e.base().what();
                      (*sharedCb)(std::nullopt);
                  }
                );
          }
          catch (...)
          {
              (*sharedCb)(std::nullopt);
          }
      }
    );
}

void OAuth2Plugin::hasUserConsent(
  int32_t internalUserId,
  const std::string &clientId,
  const std::string &scope,
  std::function<void(bool)> &&callback
)
{
    identityService_->hasUserConsent(internalUserId, clientId, scope, std::move(callback));
}

void OAuth2Plugin::saveUserConsent(
  int32_t internalUserId,
  const std::string &clientId,
  const std::string &scope,
  std::function<void(bool)> &&callback
)
{
    identityService_->saveUserConsent(internalUserId, clientId, scope, std::move(callback));
}

void OAuth2Plugin::validateClientScopes(
  const std::string &clientId,
  const std::vector<std::string> &requestedScopes,
  std::function<void(bool, std::string)> &&callback
)
{
    clientService_->validateClientScopes(clientId, requestedScopes, std::move(callback));
}

void OAuth2Plugin::validateUserRolesForScopes(
  const std::string &userId,
  const std::vector<std::string> &scopes,
  std::function<void(bool, std::string)> &&callback
)
{
    identityService_->validateUserRolesForScopes(userId, scopes, std::move(callback));
}

void OAuth2Plugin::introspectToken(
  const std::string &token,
  std::function<void(std::optional<fulla::oauth2::model::TokenIntrospection>)> &&callback
)
{
    // A3: pass the NEW fulla::oauth2::model::TokenIntrospection straight
    // through (no legacy-DTO conversion -- IOAuth2Storage.h is being deleted).
    tokenService_->introspectToken(token, std::move(callback));
}

void OAuth2Plugin::incrementIntrospectCount(
  const std::string &token,
  std::function<void()> &&callback
)
{
    // Phase 4.1: route through the NEW ITokenRepository (today the bridge over
    // storage_; later the direct split-repo) instead of storage_ directly --
    // removes the last direct god-facade call inside the plugin besides the
    // legacy service constructors.
    if (tokenRepo_)
        tokenRepo_->incrementIntrospectCount(token, std::move(callback));
}

void OAuth2Plugin::getClient(
  const std::string &clientId,
  fulla::oauth2::repository::IClientRepository::ClientCallback &&callback
)
{
    // Phase 4.3: forward through the NEW IClientRepository so controllers no
    // longer reach into storage_ via getStorage().
    if (clientRepo_)
        clientRepo_->getClient(clientId, std::move(callback));
}

void OAuth2Plugin::saveAccessToken(
  const fulla::oauth2::model::OAuth2AccessToken &token,
  std::function<void()> &&callback
)
{
    if (tokenRepo_)
        tokenRepo_->saveAccessToken(token, std::move(callback));
}

void OAuth2Plugin::saveAccessTokenChecked(
  const fulla::oauth2::model::OAuth2AccessToken &token,
  std::function<void(bool ok)> &&callback
)
{
    if (tokenRepo_)
    {
        tokenRepo_->saveAccessTokenChecked(token, std::move(callback));
        return;
    }
    LOG_ERROR << "saveAccessTokenChecked: no token repository configured";
    if (callback)
        callback(false);
}

void OAuth2Plugin::saveTokenPair(
  const fulla::oauth2::model::OAuth2AccessToken &accessToken,
  const fulla::oauth2::model::OAuth2RefreshToken &refreshToken,
  std::function<void(bool ok)> &&callback
)
{
    if (tokenRepo_)
    {
        tokenRepo_->saveTokenPair(accessToken, refreshToken, std::move(callback));
        return;
    }
    // No token repository configured: report failure instead of dropping
    // the callback (dropping it leaves the HTTP request hanging until
    // client timeout).
    LOG_ERROR << "saveTokenPair: no token repository configured";
    if (callback)
        callback(false);
}

std::vector<std::string> OAuth2Plugin::getMappedClaimNamesSnapshot() const
{
    std::lock_guard<std::mutex> lock(mappedClaimNamesMutex_);
    return mappedClaimNames_;
}

void OAuth2Plugin::refreshMappedClaimNames()
{
    // P1-3 (#280): cache refresh for claims_supported. Fire-and-forget;
    // failures keep the previous set (discovery then under-reports,
    // which is the honest direction for a cache).
    //
    // P1-5 benchmark follow-up: the write paths call this after every
    // claim-mapping CRUD, so it is also the invalidation point for the
    // process-local entries cache — invalidate FIRST, otherwise the
    // lookup below just re-reads the stale slot.
    if (claimMappingsCache_)
        claimMappingsCache_->invalidate();
    if (!claimMappingsProvider_)
        return;
    claimMappingsProvider_->getEnabledMappings(
      [this](std::vector<fulla::common::ports::ClaimMappingEntry> mappings) {
          std::vector<std::string> names;
          names.reserve(mappings.size());
          for (const auto &m : mappings)
              names.push_back(m.claimName);
          std::sort(names.begin(), names.end());
          names.erase(std::unique(names.begin(), names.end()), names.end());
          std::lock_guard<std::mutex> lock(mappedClaimNamesMutex_);
          mappedClaimNames_ = std::move(names);
      });
}

void OAuth2Plugin::lookupOwnerStatus(
  const std::string &clientId,
  std::function<void(std::optional<std::string>)> &&cb
)
{
    lookupOwnerStatusChecked(
      clientId,
      [cb = std::move(cb)](fulla::drogon::OwnerStatusResult result) { cb(std::move(result.value)); }
    );
}

void OAuth2Plugin::lookupOwnerStatusChecked(
  const std::string &clientId,
  std::function<void(fulla::drogon::OwnerStatusResult)> &&cb
)
{
    using fulla::drogon::OwnerStatusCode;
    using fulla::drogon::OwnerStatusResult;
    const auto memo = ownerStatusMemo_;
    const auto started = std::chrono::steady_clock::now();
    auto classify = &OwnerStatusResult::fromStatus;
    std::optional<std::optional<std::string>> hit;
    {
        std::lock_guard<std::mutex> lock(memo->ownerStatusMutex_);
        auto it = memo->ownerStatusCache_.find(clientId);
        if (it != memo->ownerStatusCache_.end() && started < it->second.second)
            hit = it->second.first;
    }
    if (hit)
    {
        cb(classify(std::move(*hit)));
        return;
    }
    auto callback = std::make_shared<std::function<void(OwnerStatusResult)>>(std::move(cb));
    auto gate = std::make_shared<std::mutex>();
    auto done = std::make_shared<bool>(false);
    auto timer = std::make_shared<std::atomic<::trantor::TimerId>>(0);
    auto *loop = ::drogon::app().getLoop();
    const auto deadline = started + std::chrono::seconds(5);
    const auto cacheUntil = started + std::chrono::seconds(60);
    auto complete =
      [memo, callback, gate, done, timer, loop, deadline, cacheUntil, clientId, metrics = metrics_](
        OwnerStatusResult result, bool cacheable
      ) {
          std::function<void(OwnerStatusResult)> deliver;
          {
              std::lock_guard<std::mutex> lock(*gate);
              if (*done)
                  return;
              if (std::chrono::steady_clock::now() >= deadline)
              {
                  result = {};
                  cacheable = false;
              }
              *done = true;
              if (cacheable && std::chrono::steady_clock::now() < cacheUntil)
              {
                  try
                  {
                      constexpr size_t kMaxOwnerStatusCacheEntries = 4096;
                      std::lock_guard<std::mutex> cacheLock(memo->ownerStatusMutex_);
                      if (memo->ownerStatusCache_.size() >= kMaxOwnerStatusCacheEntries &&
                          memo->ownerStatusCache_.find(clientId) == memo->ownerStatusCache_.end())
                      {
                          const auto now = std::chrono::steady_clock::now();
                          for (auto it = memo->ownerStatusCache_.begin();
                               it != memo->ownerStatusCache_.end();)
                          {
                              if (now >= it->second.second)
                                  it = memo->ownerStatusCache_.erase(it);
                              else
                                  ++it;
                          }
                          if (memo->ownerStatusCache_.size() >= kMaxOwnerStatusCacheEntries)
                              memo->ownerStatusCache_.clear();
                      }
                      memo->ownerStatusCache_[clientId] = {result.value, cacheUntil};
                  }
                  catch (const std::exception &)
                  {
                      result = {};
                  }
                  catch (...)
                  {
                      result = {};
                  }
              }
              deliver = std::move(*callback);
          }
          const auto id = timer->exchange(0);
          if (id)
              loop->invalidateTimer(id);
          if (result.code == OwnerStatusCode::Unavailable)
          {
              LOG_WARN << "Client owner status lookup unavailable";
              if (metrics)
                  metrics->incrementCounter(
                    "fulla_cache_total", {{"repo", "owner_status"}, {"outcome", "error"}}
                  );
          }
          if (deliver)
              deliver(std::move(result));
      };
    if (storageType_ != "postgres")
    {
        // No owner registry exists in the memory/redis modes -- a structural
        // fact known at startup, not a failed lookup. Classify as Unmanaged
        // (same as memory mode, permits introspection) so a mode without a
        // registry never reports valid tokens inactive (RFC 7662 would state
        // a falsehood). Unavailable stays reserved for postgres registry
        // query failures -- and for an empty storage type, which is not a
        // real mode but an uninitialized plugin: deny rather than guess.
        complete(storageType_.empty() ? OwnerStatusResult{}
                                      : OwnerStatusResult::fromStatus(std::nullopt),
                 false);
        return;
    }
    timer->store(loop->runAfter(5.0, [complete]() { complete({}, false); }));
    try
    {
        auto db = ::drogon::app().getDbClient();
        if (!db)
        {
            complete({}, false);
            return;
        }
        ::fulla::storage::postgres::ClientOwnersRepository ownersRepo(db);
        ownersRepo.findOwnerRow(
          clientId, [classify, complete](const ::fulla::storage::postgres::OwnerRowLookup &lookup) {
              using ::fulla::storage::postgres::LookupStatus;
              if (lookup.status == LookupStatus::Error)
              {
                  complete({}, false);
                  return;
              }
              if (lookup.status == LookupStatus::NoRow)
                  complete(classify(std::nullopt), true);
              else
                  complete(classify(lookup.row.getValueOfStatus()), true);
          }
        );
    }
    catch (const std::exception &)
    {
        complete({}, false);
    }
    catch (...)
    {
        complete({}, false);
    }
}

void OAuth2Plugin::invalidateOwnerStatusCache()
{
    const auto memo = ownerStatusMemo_;
    std::lock_guard<std::mutex> lock(memo->ownerStatusMutex_);
    memo->ownerStatusCache_.clear();
}

void OAuth2Plugin::resolveUserProfileForClaims(
  const std::string &subject,
  std::function<void(std::optional<std::string>)> &&cb
)
{
    // P1-3 (#280): userinfo's mapped-claims hop. Memory mode / pre-init
    // resolves nothing (absence, the org_ctx failure model).
    if (storageType_ == "memory" || !claimMappingsProvider_)
    {
        cb(std::nullopt);
        return;
    }
    ::drogon::orm::DbClientPtr db;
    try
    {
        db = ::drogon::app().getDbClient();
    }
    catch (...)
    {
    }
    if (!db)
    {
        cb(std::nullopt);
        return;
    }
    fulla::drogon::adapters::resolveUserProfileJson(db, subject, std::move(cb));
}

void OAuth2Plugin::getUserInfo(
  const std::string &userId,
  std::function<void(std::optional<Json::Value>)> &&callback
)
{
    // Phase 1.5d (Task 39): routed through userRepo_ (the NEW
    // fulla::identity::IUserRepository). That interface has no
    // getUserInfo(string) overload -- it exposes findById(int32) /
    // findByPublicSub(string) returning UserData. Replicate the legacy
    // dispatch (numeric -> findById(stoi); otherwise -> findByPublicSub) and
    // rebuild the legacy JSON shape ({id, username, email}) the caller
    // (TokenEndpointController's userinfo endpoint) consumes byte-for-byte.
    //
    // Wave-2 P1: the dispatch above is the UNCACHED fetch; when the user
    // read cache is active the profile JSON is served from Redis instead
    // (see UserReadCache.h for the semantics).
    auto fetch = [this](const std::string &uid,
                        fulla::drogon::UserReadCache::ProfileCallback cb) {
        if (!userRepo_)
        {
            cb(std::nullopt);
            return;
        }

        // Numeric userId -> internal int32 id; otherwise treat as public_sub.
        bool isNumeric = false;
        int32_t numericId = 0;
        try
        {
            size_t pos = 0;
            int parsed = std::stoi(uid, &pos);
            isNumeric = (pos == uid.length());
            if (isNumeric)
                numericId = parsed;
        }
        catch (...)
        {
            isNumeric = false;
        }

        auto buildJson = [cb = std::move(cb)](std::optional<fulla::identity::UserData> data) mutable {
          if (!data)
          {
              cb(std::nullopt);
              return;
          }
          Json::Value userInfo;
          userInfo["id"] = data->id;
          userInfo["username"] = data->username;
          userInfo["email"] = data->email;
          // F-024 (OIDC Core §5.1): expose email_verified so RPs can tell
          // verified from unverified email addresses. UserData carries this
          // from the users row (Task 39 widened the identity repository).
          userInfo["email_verified"] = data->emailVerified;
          // V033 profile minimal set: only emit when set (consumers keying on
          // presence, not emptiness — consistent with the username handling
          // in TokenEndpointController's userinfo claims builder).
          if (!data->displayName.empty())
              userInfo["display_name"] = data->displayName;
          if (!data->avatarUrl.empty())
              userInfo["picture"] = data->avatarUrl;
          cb(userInfo);
        };

        if (isNumeric)
            userRepo_->findById(numericId, std::move(buildJson));
        else
            userRepo_->findByPublicSub(uid, std::move(buildJson));
    };

    auto &cache = fulla::drogon::UserReadCache::instance();
    if (cache.enabled())
    {
        cache.getProfile(userId, std::move(callback), std::move(fetch));
        return;
    }
    fetch(userId, std::move(callback));
}

void OAuth2Plugin::revokeAccessToken(
  const std::string &token,
  const std::string &revokedBy,
  std::function<void()> &&callback
)
{
    tokenService_->revokeAccessToken(token, revokedBy, std::move(callback));
}

void OAuth2Plugin::revokeRefreshToken(
  const std::string &token,
  std::function<void()> &&callback
)
{
    // C3 (RFC 7009 §2.1): the revocation endpoint must revoke ANY token type.
    // Route through TokenService (not tokenRepo_ directly) so the raw token is
    // hashed before the repository lookup — tokens are stored hashed, so a
    // direct tokenRepo_ call with the raw value is a silent no-op (the bug
    // this re-fix: the original C3 impl forwarded unhashed and the refresh
    // token stayed usable). Mirrors how revokeAccessToken goes through
    // TokenService::revokeAccessToken for the same hash step.
    tokenService_->revokeRefreshToken(token, std::move(callback));
}

bool OAuth2Plugin::validatePkceCodeVerifier(
  const std::string &codeVerifier,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod
)
{
    // A1: relocated off the legacy oauth2::TokenService static. Pure RFC 7636
    // §4.6 verification: plain = direct compare, S256 = base64url(SHA256).
    std::string method = codeChallengeMethod.empty() ? "plain" : codeChallengeMethod;
    if (method == "plain")
    {
        return codeVerifier == codeChallenge;
    }
    if (method == "S256")
    {
        return generateSha256Hash(codeVerifier) == codeChallenge;
    }
    return false;
}

std::string OAuth2Plugin::generateSha256Hash(const std::string &input)
{
    // A1: relocated off the legacy oauth2::TokenService static. Delegates to
    // the byte-identical, RFC 7636 Appendix-B-tested algorithm in the
    // fulla::oauth2::pkce Domain package.
    static fulla::drogon::adapters::OpenSslCryptoProvider cryptoProvider;
    return fulla::oauth2::pkce::computeCodeChallenge(input, "S256", cryptoProvider);
}

std::string OAuth2Plugin::signIdToken(
  const std::string &subject,
  const std::string &clientId,
  int64_t authTime,
  const std::string &amr
) const
{
    // F-025 (OIDC Core §12): refresh_token and device_code grants issue
    // tokens outside TokenService, so they cannot reuse its inline id_token
    // signing. This helper centralizes the claim set + signing so both
    // paths (and any future one) build identical id_tokens. Returns "" when
    // the JwkManager is not initialized, which callers map to "omit
    // id_token" (matching the authorization_code path in
    // TokenService::exchangeCodeForToken).
    if (!jwkManager_ || !jwkManager_->isInitialized())
        return "";

    auto now = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch()
    )
                 .count();
    Json::Value claims;
    claims["iss"] = issuer_;
    claims["sub"] = subject;
    claims["aud"] = clientId;
    claims["iat"] = static_cast<Json::Int64>(now);
    // OIDC Core §2: id_token exp follows the access-token TTL (the longest
    // the access token remains usable, so the id_token stays valid for the
    // same window).
    claims["exp"] = static_cast<Json::Int64>(now + accessTokenTtl_);
    // F-022: carry auth_time/amr when available (refresh tokens issued from
    // an MFA-elevated login keep acr=2). On refresh/device these are often
    // absent (the refresh DTO does not persist them), in which case they are
    // omitted -- acceptable per OIDC §12 (auth_time is only required when
    // the original auth request had max_age).
    if (authTime > 0)
        claims["auth_time"] = static_cast<Json::Int64>(authTime);
    if (!amr.empty())
    {
        Json::Value amrArray(Json::arrayValue);
        size_t s = 0;
        while (s < amr.size())
        {
            size_t e = amr.find(' ', s);
            if (e == std::string::npos)
                e = amr.size();
            if (e > s)
                amrArray.append(amr.substr(s, e - s));
            s = e + 1;
        }
        if (!amrArray.empty())
        {
            claims["amr"] = amrArray;
            bool mfa = false;
            for (const auto &v : amrArray)
            {
                if (v.asString() == "mfa")
                {
                    mfa = true;
                    break;
                }
            }
            // R-1 (OIDC Core §2): acr is a STRING claim (discovery advertises
            // "1"/"2"); emit as string, not integer.
            claims["acr"] = mfa ? "2" : "1";
        }
    }
    return jwkManager_->signJwt(claims);
}

bool OAuth2Plugin::scopeRequiresAdminRole(const std::string &scope)
{
    // P1-8: unchanged delegate shape; IdentityService's implementation now
    // consults the DB-loaded admin-class set (same data AuthorizationService
    // consumes) instead of a file-local hardcoded list.
    return fulla::identity::IdentityService({}).scopeRequiresAdminRole(scope);
}

void OAuth2Plugin::ensureSubjectMapping(
  const std::string &subject,
  const std::string &username,
  int32_t internalUserId,
  std::function<void()> &&callback
)
{
    identityService_->ensureSubjectMapping(subject, username, internalUserId, std::move(callback));
}

void OAuth2Plugin::handleFirstTimeLogin(
  const std::string &subject,
  const std::string &provider,
  std::function<void(int32_t)> &&callback
)
{
    identityService_->handleFirstTimeLogin(subject, provider, std::move(callback));
}
