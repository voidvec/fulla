# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).
For the versioning policy (when to cut, what to bump, why), see
[Versioning & Release](docs/contribute/versioning-and-release.md).
Changelog entries are written in English (see CONTRIBUTING).

## [Unreleased]

## [2.0.0] - 2027-01-02

### ⚠️ Breaking (toolchain — MAJOR)

- **Minimum C++ standard raised unconditionally from C++17 to C++20 (`CR-2.2`, `ADR-0017`, #611)**: updated root `CMakeLists.txt`, `examples/full-stack-host`, all CMake presets, CI workflows (`-cpp20-` cache keys), and local `tools/conan/drogon` recipe (`check_min_cppstd(self, 20)`) to C++20; removed the obsolete C++20 `std::codecvt_utf8_utf16` redefinition branch from `cmake/orm_compat.h`; added `tools/conan/check_cppstd_abi.py` to prevent stale `cppstd=17` framework packages in the resolved Conan graph. C++17 downstreams can remain on the `release/1.10` (`v1.10.x`) maintenance branch during its 3-month critical security backport window.
- **Go SDK module path updated to `/v2` (#629)**: per Go Modules semantic import versioning for `clients/go/v2.0.0`, `clients/go/go.mod` now declares `module github.com/voidvec/fulla/clients/go/v2`. Update Go imports from `github.com/voidvec/fulla/clients/go/...` to `github.com/voidvec/fulla/clients/go/v2/...`.

### Added

- **Framework-neutral C++20 coroutine `Task<T>` and `#2640` verification (`CR-2.1`, `CR-2.5`, #611)**: added `libs/common/include/fulla/common/coro/Task.h` (zero Drogon dependency, lazy, symmetric transfer, `Task<T&>` forbidden) with 10,000-iteration stack-depth tests, bidirectional `drogon::Task` interop tests, `when_all` fast-error/slow-success lifetime tests, and compile-time + runtime verification of upstream `#2640` (`CallbackAwaiter::await_resume()` by value).
- **Runtime coroutine migration switch & unified `dispatchCoro` trampoline (`CR-2.3`, #611)**: added `custom_config.coroutines.migrated_routes_enabled` (`FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=1|0`) anchored across all 5 shipped configs, `CoroSwitch`, and `dispatchCoro` (member-function pointer only, by-value path parameter copying, `OnceResponse`, unified exception handling).
- **ADR-0017, transition-flag release policy, and coroutine static guards (`CR-2.4`, #611)**: added bilingual `ADR-0017` (superseding `ADR-0012`, amending `ADR-0006`), added the Transition Flag lifecycle clause to bilingual `versioning-and-release.md`, added `arch-guard` rules `R6`/`R7`, and added `tools/coro-guard/coro_guard.py` wired into CI `static-checks`.
- **Read-only domain contexts on `OAuth2Plugin` (`AR-2a`, #611)**: added `libs/drogon/include/fulla/drogon/plugin/PluginContexts.h` (`ProtocolContext`, `IdentityContext`, `StorageContext`, `ObservabilityContext`) and ADDITIVE accessors on `OAuth2Plugin` without breaking or deprecating existing `getXxx()` methods yet.
- **Stage 3 Phase A/B coroutine bridge, dual-mode CI, and pool-pressure verification (`CR-3.1`, `CR-3.2`, `CR-3.3`, `CR-3.5`, `FT-4.1`, #591, #595)**: added `AwaitCb.h` lock-free 3-state callback-to-coroutine bridge with timeout cancellation, migrated Pilot 0 (`GitHubController::login`) and Pilot 1 (`PasswordResetController`), added `CoroDualMode` CTest & `coro-guard` C3 twin check, recorded `FT-4.1` NO-GO ruling (`is_fast: false` retained), and added `CoroPoolPressureTest` / `CoroPoolLivePostgresTest` (`CoroPhaseB`).
- **Stage 3 W1 dual-mode coroutine migrations (#599, #601)**: migrated `GoogleController`, `WeChatController`, `AuthorizeContextController`, and `UpstreamLoginController` behind `CoroSwitch` with frozen callback twins and dual-mode test coverage.
- **H-5 coroutine runtime observability & multi-replica rollback foundation (#600)**: added per-request `async.mode` (`coro`/`callback`) tagging in JSON access logs and OTLP spans, always-on `fulla_coro_migrated_routes_enabled` Prometheus gauge, auto-generated startup inventory summary, and bilingual multi-replica rollback runbooks (`observability.md`).
- **LTS / `release/*` CI coverage & monotonic `:latest` release guard (#628)**: added `tools/release/release_channel.py`, rolling `<MAJOR>.<MINOR>` Docker tags, monotonic `:latest` / GitHub `Latest` / npm `latest` protection, `release/*` CI triggers with DB-migration guard, and updated bilingual `versioning-and-release.md` with the `release/1.10` 3-month C++17 maintenance window and future `v2.x` LTS policy.

### Changed

- **Framework-level HTTP error responses (`D9`)**: retained Drogon's default 400/404/405/413 responses (guarded by the contract suite introduced in `v1.10.0`) with zero breaking HTTP envelope changes in `v2.0.0`.
- **Social login cleanup (`D10`, #591)**: removed the unreachable raw `HttpClient` fallback path in `GitHubController` and ratcheted `arch-guard` `R4b`/`R4c` baselines down.

## [1.10.1] - 2026-12-30

### Added

- **Read-only Admin Console Demo Mode & Live Demo entry points (#613)**: added an interactive read-only Admin Console demo (`?demo=1`) backed by an in-memory Axios mock adapter (`frontends/admin/src/demo/demoMode.ts`) with full page coverage and CSV/JSONL audit log export; added Live Demo CTAs to the `fulla.dev` homepage/navbar and `README.md`, and embedded a 60-second HD product walkthrough video (`website/static/media/fulla-demo.mp4`).

### Documentation

- **Internal documentation & Transition Flags policy**: retired `docs-local` into tracked `docs/internal/` (excluded from the public site), documented the Transition Flags policy, and documented Drogon patch `0008` in `tools/conan/drogon/README.md`.

## [1.10.0] - 2026-12-29

### ⚠️ Breaking (security hardening)

- **Stricter OAuth2 / OIDC / SCIM / Admin / MFA / WebAuthn protocol compliance** (#575, #576, #577, #584, #586, #587):
  - `PUT /api/admin/users/{id}/roles` now rejects unknown or non-string role names with `400 VALIDATION_INVALID_INPUT` without writing partial changes (previously silently stripped roles).
  - Creating a `PUBLIC` OAuth2 client no longer mints or echoes a throwaway `client_secret`, and rejects secret-bearing `token_endpoint_auth_method` values with `400`.
  - SCIM 2.0 filters referencing unadvertised/unknown attribute paths (e.g. `name.givenName`) now answer `400 scimType: invalidPath` per RFC 7644 §3.4.2.2 instead of an empty list.
  - WebAuthn begin endpoints (`/api/me/webauthn/register/begin`, `/oauth2/webauthn/authenticate/begin`) now fail closed with `400 WEBAUTHN_NOT_CONFIGURED` when `webauthn.rp_id` or `webauthn.rp_origins` is unconfigured.
  - TOTP setup verification rejects replayed/older time steps (RFC 6238 §5.2), and login MFA verification invalidates the pending binding after 5 failed attempts within 15 minutes (RFC 6238 §5.1.4).

### Added

- **Email template overrides can be reverted (#578)**: new `DELETE /api/admin/email-templates/{key}/{locale}` removes an override row so the BUILT-IN default template applies again (rendering already falls back when no row exists — previously an override could never be undone through any API or the admin UI, and DB surgery was the only revert). Unknown override answers 404 `EMAIL_TEMPLATE_NOT_FOUND`; invalid key/locale answers 400. The delete is audited as `email_template_deleted`, synced to OpenAPI + the Python/Go/TypeScript SDKs, and the admin SPA's Email Templates page gained a confirm-guarded "Revert to default" action.
- **Machine-readable coroutine migration inventory (`DR-0.3`)**: added `tools/migration-inventory/coroutine-migration-inventory.json` (80 multi-step async orchestration units across W1–W4 indexed against 970 `DROGON_TEST` cases, selecting `PasswordResetService.cc` as Pilot 1) and `tools/migration-inventory/validate_inventory.py`.
- **Architecture guard ratchets (`AR-1`)**: added `R4b` (`libs/drogon/src` `Mapper<T>` cap = 203), `R4c` (upper-layer `execSqlAsync` caps = 36 / 12), `R8` (prohibit new HTTP-coupled `*Service.h` pseudo-services with 15 frozen legacy exemptions), and `--selftest` to `tools/arch-guard/arch_guard.py`.
- **Framework-level HTTP error & framing contract tests (`DR-1.4`)**: added `tests/integration/error/FrameworkErrorContractTest.cc` guarding string-only controller path parameters, Stage-1 default 404/405 responses (D9a), and Drogon 1.9.14 ambiguous `Content-Length` + `Transfer-Encoding` 400 rejection (`#2550`), and documented `getExceptionHandler()` vs `getCustomErrorHandler()` separation in `ExceptionHandlerSetup.cc`.

### Changed

- **Drogon upgraded from v1.9.13 to v1.9.14 with curated upstream security & coroutine backports (`DR-1.1`, `H-2`)**: introduced local Conan recipe `tools/conan/drogon/` (`drogon/1.9.14@fulla/patched`, `brotli/1.1.1`) applying `#2640` (`CallbackAwaiter` by-value return), `#2630` (CVE-2023-26137/26138), `#2645` (CRLF serialization hardening), `#2646` (strict decimal `Content-Length`), `#2665` (RFC 9112 HTTP framing hardening backport), `#2634` (spdlog build), Windows static `_drogon_ctl` `rpcrt4` linkage, `SessionManager::changeSessionId` shutdown null guard, and `TransactionImpl::execNewTask` keep-alive guard during `PgConnection` prepared-statement `DEALLOCATE` eviction; propagated `conan export tools/conan/drogon` and pinned `conan==2.22.1` across all CI workflows, Dockerfile, and local build scripts.
- **Regenerated all 37 ORM models with `drogon_ctl` 1.9.14 (`DR-1.2`)**: added `stm.tm_isdst = -1;` before `strptime` (DST fix `#2536`) and replaced deprecated `std::wstring_convert` with `drogon::utils::utf8Length`, with zero `api-diff` breakage.
- **Adopted Drogon 1.9.14 resilience & client APIs (`DR-1.5`)**: set `db_clients[0].reconnect_interval = 2.0` in `config.prod.json`, replaced `-1.0` DB timeouts with finite bounds (`30.0s` default/dev, `60.0s` bench/prod), guarded `IdentityAssembly` DB lookup with `app().hasDbClient()`, and consolidated `DrogonOAuthHttpClient` default headers via `HttpClient::addHeader()`.
- **Audited 1.9.13 workarounds and synced version anchors (`DR-1.3`, `DR-1.6`, `DR-1.8`)**: updated `#382` / `#300` / metric-format workaround annotations to `Drogon <= 1.9.14`, updated live `1.9.13` references to `1.9.14`, and decoupled debug Docker image tags (`fulla-backend-debug:dev`) from Drogon version numbers.

### Fixed

- **CORS, security headers, and observability now apply to `HttpFilter` rejections (`401`/`403`/`429`) and routine auth logging cleaned up (#607)**: switched `CorsSetup`, `SecurityHeaders`, and `ObservabilitySetup` from `registerPostHandlingAdvice` to `registerPreSendingAdvice`, downgraded routine `AUTHENTICATION`/`AUTHORIZATION` 4xx logs to `WARN`, added missing static auth route segments to `TraceContext.h`, and fixed startup Redis log when `redis_clients` is empty.
- **Guarded against null Redis/DB client pointers in Release builds (#605)**: added null checks in `HealthController::healthReady` and `OAuth2CleanupService::runCleanup` to prevent `SIGSEGV` when Redis is unconfigured in `-DNDEBUG` deployments.
- **Fixed periodic cleanup SQL bugs (#597, #598)**: added migration `V057__fix_archive_expired_tokens_columns.sql` matching the real 16-column `oauth2_access_tokens` schema, reordered `PostgresTokenRepository::purgeExpired()` to archive before deleting, and fixed `organization_invitations`/`registration_invitations` purge SQL (`accepted_at IS NULL`, `to_timestamp($1::bigint)`).
- **Cross-origin Admin & User SPA API configuration (#603)**: wired `VITE_API_BASE_URL` and `withCredentials: true` / `credentials: 'include'` across Axios and logout/revoke `fetch()` calls in both frontends.
- **SCIM 2.0 sub-attribute filters now evaluate instead of silently matching empty (#584)**: filter expressions on complex sub-attributes (`meta.location`, `meta.created`, `meta.lastModified`, `meta.resourceType`, `emails.type`, `emails.primary`, `name` presence, `groups.$ref`, `members.$ref`) evaluate against the same record/base-URL pair the serializer uses, and an attribute path the server neither persists nor advertises (e.g. `name.givenName` — the User schema advertises `name.formatted` only) answers `400 scimType: invalidPath` per RFC 7644 §3.4.2.2 instead of a silent empty ListResponse that made provisioning clients create duplicates. Covered by filter unit tests (descent truth table + invalidPath validation naming the unknown path) and SCIM HTTP coverage tests.
- **PUBLIC OAuth2 clients no longer receive a throwaway client_secret (#577)**: creating a PUBLIC client mints nothing — no secret generated, stored, or echoed (previously every PUBLIC client got a credential with NO lifecycle: never sent on the wire, never rotatable through any API, echoed once), and a PUBLIC create with a secret-bearing `token_endpoint_auth_method` answers 400 (the same contract DCR's `registerClient` already enforced; `updateClient` cannot change `client_type`, so creation was the only vector). CONFIDENTIAL creation is unchanged. Covered by admin HTTP integration tests.
- **Webhook SSRF guard: the fake-IP DNS range is now documented with a diagnosis path (#579)**: the blocked-range list in the webhooks doc includes `198.18.0.0/15` and explains the Clash/Surge/sing-box fake-IP failure mode — a fulla host behind a fake-IP proxy resolves EVERY receiver hostname into that range and rejects all deliveries with `blocked target URL: private or reserved target address`; the doc now gives the resolve-and-check diagnosis and the proxy-exclusion remedies (and why `allow_private_targets: true` is the wrong fix). No code change — the guard is correct as-is; this is the diagnosability the audit called out.
- **Admin API no longer returns 500 on malformed admin request bodies** (#571, #572, #573): `PUT /api/admin/roles/{id}/permissions` crashed with an unhandled jsoncpp exception on a non-object body and failed with a database error (`IN ()` SQL) on an empty permissions array — an empty array now clears the role's permissions, and a non-object body is a 400; `POST /api/admin/clients` and `PUT /api/admin/clients/{id}` rejected a wrong-typed field (e.g. `redirect_uris` as an array) with an unhandled conversion exception — they now answer 400 naming the field. Covered by admin HTTP integration tests.
- **Code-flow `id_token` now carries the REQUIRED `at_hash` claim (#575)**: OIDC Core 1.0 §3.1.3.6 conformance — `at_hash` is the base64url of the left-most half of SHA-256 over the exact access token in the same response (signing is RS256-only per RFC 9700). Refresh-issued and device-flow ID tokens are unchanged (no `at_hash` requirement there). Covered by token-service unit tests asserting the claim against the response's access token.
- **`PUT /api/admin/users/{id}/roles` no longer silently ignores unknown role names (#576)**: one unknown (or non-string) entry fails the whole replace with `400 VALIDATION_INVALID_INPUT` naming the first unknown role and nothing is written (no partial grants) — previously a typo'd request answered 200 while stripping the user's roles. Mirrors the permissions-replace contract. Covered by an admin HTTP integration test (rejection + read-back proving the seeded assignment survives).
- **WebAuthn begin endpoints fail closed while the RP is unconfigured (#586)**: `POST /api/me/webauthn/register/begin` and `POST /oauth2/webauthn/authenticate/begin` answer `400 WEBAUTHN_NOT_CONFIGURED` (new catalog code 3030) while `webauthn.rp_id` or `webauthn.rp_origins` is missing or empty, instead of serving creation/request options with an empty `rp.id` that can only fail in the browser. Configured deployments are unaffected. Covered by a unit truth-table for the config predicate and the existing WebAuthn HTTP tests now pinning the served `rp.id`/`rpId` against the configured domain.
- **TOTP hardening on the setup-verify and login-verify surfaces (#587)**: `POST /api/me/mfa/verify` rejects a replayed or older time step per RFC 6238 §5.2 MUST (previously a replayed setup code silently re-enabled MFA and rotated the user's live backup codes; the check and the step record are one atomic critical section), and `POST /oauth2/mfa/verify` enforces a per-`mfa_token` wrong-code cap — after 5 failed code verifications within 15 minutes the pending MFA binding is invalidated and further attempts for that token answer the generic invalid-session 401 until the window rolls off (RFC 6238 §5.1.4). A fresh login re-establishes the binding but does NOT reset the attempt counter — the mfa_token is the user's stable public subject, so a password holder cannot keep guessing one code per re-login; a successful verification or waiting restores access. The existing (client_ip, mfa_token) failure limiter stays as the cross-replica defense. Covered by MfaService unit tests (replay rejected, backup codes not rotated, next step accepted, concurrent same-code double-verify rejected) and an HTTP integration test (cap hit, binding cleared, post-cap attempts still refused).

## [1.9.0] - 2026-12-23

### ⚠️ Breaking (deployment / operational)

- **The last pre-rename Docker names are gone from the compose files**: the gateway container `oauth2-nginx` is `fulla-nginx`, the network key `oauth2-net` is `fulla-net` (development and production files), the development volumes `oauth2-plugin_*_prod` are `fulla_{postgres,redis,prometheus}_dev`, and the debug build-cache key is `fulla-build-cache`. **Upgrade note — this one needs a maintenance window, there is no rolling variant.** Running any command of the new compose file against the still-running old stack (the usual `migrate`-first sequence included) re-creates `fulla-postgres` on the new network first and cuts the old backend off from its database — while its `/health` endpoint keeps answering healthy, because the probe does not touch the database. Stop the old stack first (`down` with the old compose file, without `-v` — the data volumes are untouched), then start data services, run `migrate`, and `up -d` with the new file; remove the leftover `<project>_oauth2-net` network by hand (`docker network rm`). Certificate-renewal hooks and other scripts that address `oauth2-nginx` by name must switch to `fulla-nginx` (`docker exec fulla-nginx nginx -s reload`). The development volume rename mounts empty volumes rather than migrating data: the schema and the config-seeded clients come back on their own, but the seeded `admin/admin` account does not (apply `apps/server/seed/dev_admin_user.sql` or read the random bootstrap password from the log); to keep dev data, rename the old volumes before the first start (`docker volume rename oauth2-plugin_postgres_prod fulla_postgres_dev`, likewise for Redis and Prometheus). `scripts/cleanup-docker.sh` removes the current and all pre-rename volume names.
- **Standalone `storage_type: "redis"` is rejected in HA mode (`FULLA_HA_MODE=true`) and malformed compliance encryption/blind-index keys fail closed at startup**: `ConfigManager::validate()` now requires `storage_type: "postgres"` under `ha.enabled = true`, and refuses startup whenever `FULLA_DATA_ENCRYPTION_KEYS`, `FULLA_DATA_ENCRYPTION_ACTIVE_KID`, or `FULLA_EMAIL_BLIND_INDEX_KEY` is non-empty yet malformed (instead of silently falling back to plaintext MFA secrets or disabled blind indexing).

### Deprecated

- **Helm values keys `backend.vueRedirectUri` and `secrets.vueClientSecret` are deprecated** in favour of `backend.portalRedirectUri` and `secrets.portalClientSecret`. The old spellings keep working and are used whenever the canonical key is empty. The chart now emits the canonical `FULLA_PORTAL_*` environment names instead of the deprecated `FULLA_VUE_*` aliases; a Secret behind `secrets.existingSecret` that still carries the alias names keeps working, because the server accepts both spellings. `deploy/env/server.env.example`, the development compose file and the docs use the canonical names as well.

### Added

- **Open-platform scope discovery (`#540`)**: added `GET /api/me/applications/scopes` (synced to OpenAPI and Python/Go/TypeScript SDKs) and portal scope-discovery checkboxes in the user SPA.
- **Admin audit log filters and paginated client listing (`#541`)**: added `target_type`, `target_id`, and `org_id` filters/fields to Admin audit logs, paginated `GET /api/admin/clients` (`page`/`per_page`/`total`), and wired pagination controls in the Admin Applications page.
- **High-privilege consent warning (`#542`)**: exposed `requires_admin_role` in consent context responses and hardened the user consent UI for privileged scopes.
- **Repeatable 9-dimension pre-release audit SOP**: added `.claude/commands/release-audit.md`, `.claude/skills/release-audit/SKILL.md`, and `tools/release-audit/run_audit_checks.py` for standardized pre-release audits.
- **Admin & User SPA management UI for P2/P3 APIs (`#563`)**: added lazy-loaded Admin pages for Registration Invitations (`/invitations`), Audit Webhooks (`/webhooks`), and RFC 8693 Delegation Policies (`/delegation-policies`), added bulk CSV User Import, Resource-Scope Matrix, `allowed_resources`/`offline_access_policy`/`private_key_jwt`/`token-exchange` client settings, audit log `target_type`/`target_id`/`org_id` filters and JSONL export, and User SPA custom-attributes editor + GDPR Art. 20 personal data download.
- **Audit completeness, signed checkpoints & JSONL export (`#562`)**: added 14 missing audit event constants (94 total) wired across Webhooks, Upstream OIDC Providers, MFA disable, User Role Assignment, Session Revocation, PAR, and JWK hot rotation; added `?format=jsonl` audit-chain export, periodic RS256 checkpoint signing to `audit_chain_checkpoints`, and stream rotation on transient DB insert failure.
- **`POST /oauth2/userinfo` & upstream OIDC security (`#561`)**: registered `POST /oauth2/userinfo` (OIDC Core §5.3.1, form body only, rejecting URL query `access_token` per RFC 6750 §2.3), added `nonce` + PKCE S256 + `id_token` JWKS/claim verification and real `email_verified` propagation to generic OIDC-in federation, and added HA Redis TOTP step-claim replay protection.
- **Migration `V056__audit_chain_index_and_data_hygiene.sql` (`#560`)**: repaired `oauth2_access_tokens_archive` / `archive_expired_tokens()`, added composite audit-chain and FK/partial indexes, idempotent CHECK constraints, and Chinese descriptions for SCIM scopes.

### Changed

- **Display defaults carry the product name**: the sender display name defaults to `Fulla` instead of `OAuth2 Platform` (`FULLA_SMTP_FROM_NAME` in both compose files, `deploy/env/server.env.example`, Helm `backend.smtp.fromName`); the WebAuthn relying-party name defaults to `Fulla` instead of `OAuth2 Server` in the four non-production configs and in the controller fallback (`config.prod.json` and the compose default already said `Fulla`); the server-rendered login page is titled `Sign In - Fulla`. Deployments that never set `FULLA_SMTP_FROM_NAME` send mail under the new name after the upgrade.
- **Production metrics export mode defaults to `"bounded"` (`#562`)**: `apps/server/config/config.prod.json` now sets `OAuth2Plugin.config.metrics.client_counter_export = "bounded"` to prevent unbounded `client_id` Prometheus cardinality in production.

### Fixed

- **Security: parameterized Redis client lookup commands and enforced `client_type` on standalone Redis backend**: replaced raw command string concatenation in `RedisCachedClientRepository::getClient` and `RedisClientRepository` with parameterized `execCommandAsync` placeholders (`"GET %s"`, `"HGETALL %s"`, `"HGET %s client_type"`, `"HMGET %s secret salt client_type"`), preventing format-string UB / argument injection from untrusted `client_id` values; `RedisClientRepository::validateClient` now rejects empty secrets for `CONFIDENTIAL` (and untyped) clients.
- **Security: hardened upstream OIDC outbound HTTP transport**: replaced unguarded Drogon `HttpClient` calls in `IdentityAssembly` with the shared libcurl worker transport enforcing URL validation, 10s timeouts, no redirects, a 2 MiB response body cap, and strict HTTPS + public IP pinning (`CURLOPT_RESOLVE`) in production.
- **Security & compliance hardening**: populated `users.email_blind_index` on bootstrap admin and social/GitHub auto-provisioning paths, cleared `email_blind_index` on self-service account deletion, and prevented raw TOTP verification against `enc:v1:` ciphertext in the fallback `MfaController` branch.
- **Audit hash-chain cross-language verification consistency**: enabled `emitUTF8 = true` in `AuditLogger` and truncated persisted audit timestamps to whole seconds (matching `verify-audit-chain.py` timestamp normalization), ensuring non-ASCII `details` and PostgreSQL exports verify deterministically.
- **Observability & concurrency fixes**: fixed `ObservabilitySetup` JSON application logging to preserve real trantor log levels instead of hardcoding `INFO`, expanded `StructuredLogger` redaction patterns (`password:`, `mfa_secret=`, `code_verifier=`, `subject_token=`, `actor_token=`, `authorization:`, `cookie:`, `jsessionid=`), fixed the `OAuth2Plugin::mappedClaimNames_` cross-thread data race, bounded `OAuth2Plugin::ownerStatusCache_` (4096 entries with expired-entry sweep), guarded `CachedClaimMappingsProvider` async callbacks against destruction races, fixed `storage-memory` lock-order-inversion under TSan (`#558`), and guarded `RequestId` attribute caching against concurrent `resolve()` races.
- **OAuth2 & open-platform reliability fixes**: cascaded client token cleanup on client delete and seeded DCR scopes (`#327`), isolated `/oauth2/introspect` inactive probes and exempted device-flow polling from failure rate limiting (`#539`), and preserved `onErr` callback via `shared_ptr` in open-platform async lookups.
- **Compose and Helm now pass all documented backend variables (`#492`, `#537`, `#557`)**: wired the v1.8.0 compliance variables (`FULLA_DATA_ENCRYPTION_KEYS`, `FULLA_DATA_ENCRYPTION_ACTIVE_KID`, `FULLA_EMAIL_BLIND_INDEX_KEY`, `FULLA_AUDIT_CHAIN_STREAM_ID`), inline signing key, login/consent URLs, external provider tiers, and the remaining 30 backend variables across `docker-compose.prod.yml`, `docker-compose.ha.yml`, `deploy/env/docker.env.example`, and the Helm chart, guarded by `tools/deploy/check_env_wiring.py` in CI.
- **Production Compose healthchecks, rollback guide, and cleanup script**: switched `docker-compose.prod.yml` backend healthcheck to `/health/ready`, added a Redis healthcheck, synced `deploy/docker/.dockerignore` with root `.dockerignore`, fixed `scripts/cleanup-docker.sh` to resolve repo paths independent of CWD, and documented Docker Compose rollback procedures in `docs/operate/deployment.md`.
- **The compose production quick start works as documented** (`docs/operate/deployment.md`, README): the previous steps started the stack without ever running the `migrate` service, against a stack whose env template keeps `FULLA_AUTO_MIGRATE=false`; the sample used the deprecated `FULLA_VUE_*` names and gave the Google callback as `/callback` instead of `/callback/google`. The guide now goes keys → environment → pull → data services + `migrate` → `up` → verification → real certificate through one shell function, and documents the compliance keys: how to generate them, why `FULLA_DATA_ENCRYPTION_ACTIVE_KID` has to be set explicitly (empty means the first entry of the ring), and what does and does not change once they are on.
- **Helm refuses malformed compliance keys when the chart is rendered.** A `secrets.dataEncryptionKeys` entry that is not `<kid>:<64 hex characters>`, a `secrets.emailBlindIndexKey` that is not 64 hex characters, or a `backend.dataEncryptionActiveKid` that names no entry of the ring now fails `helm template` / `helm install` with a message naming the value. In the same pass the migration hook Job's Secret (`<release>-migrate-secrets`, which stays in the cluster until the next install or upgrade) shrank to the database, Redis and portal credentials: it no longer duplicates the social, SMTP, bootstrap-admin and compliance keys.
- **Docs, SDK quickstart, and CI fixes**: fixed the Windows/Docker Desktop guide seed path (`#544`), fixed `clients/ts/README.md` quickstart `completeAuthorizationFlow` signature and link, aligned README commercial licensing wording with SCIM 2.0 open-source decision D1, hardened PostgreSQL/Redis readiness waits in `interop.yml` `multi-replica-e2e`, synced v1.8/v1.9 bilingual documentation (`configuration-guide`, `observability`, `oidc-guide`, `api-reference`, `security-architecture`, `README`, sidebar), and updated Python/Go SDK README operation counts (`#562`).
- **Security defense-in-depth hardening (`#561`)**: enforced RSA >= 2048-bit, JWK `alg`/`key_ops`, and RFC 7515 `crit` rejection in `ClientAssertionVerifier`; switched PAR redirect error to RFC 9126 `invalid_request` and wired failure rate limiting + Hodor `sub_limits` on `/oauth2/par` and `/api/password-reset/request`; added local `RateLimiter` degradation and rate-limited warnings to `RedisFailureRateLimiter`; added production delivery-time SSRF protection to `DrogonOAuthHttpClient`; fixed `rate_limit_trust_forwarded_for` lookup in `TokenEndpointController` and `MfaController`; made `TokenAudienceCheck` fail-closed on malformed non-URI audiences; checked `RAND_bytes` return value in `PasswordHasher`; and cleansed partial decoded keys on `AesGcmDataEncryptor::fromHexKeys` failure.
- **Data lifecycle & storage parity (`#560`)**: added batched expiration sweeps for all 7 expiring tables in `OAuth2CleanupService` (removing per-request JTI table deletes), propagated bulk access-token revocations into Redis negative cache across SCIM/admin/self-service/password-reset/session flows, added `deleted_at IS NULL` filters across reset/verification/MFA/auth/dashboard queries, aligned `MemoryGrantRepository` auth-code expiry and `RedisTokenRepository` family revocation / `tokenType` parity, fixed `RedisConsentRepository` 64-bit `SETEX` format specifiers, and added `backup-manifest.json` integrity checksum to `scripts/ops/backup-postgres.sh`.
- **Performance & engineering hygiene (`#564`)**: replaced global `RequestId` mutex with a 64-stripe mutex table, made `ObservabilitySetup` hot-path tracer lookup lock-free via `std::atomic`, eliminated 29 `getCustomConfig()` deep copies across controllers/services, fixed `HealthController` Redis readiness timer race, added `apps/server/src` to coverage tracking, pinned CI Actions/Python tools, removed obsolete `tools/check-include-mirror.sh`, updated `check-orm-exempt` paths, and tightened `docker-compose` / Helm schema hygiene.

## [1.8.0] - 2026-12-19

The P3 protocol completeness & production depth release — delivers the entire
Stage P3 roadmap: RFC 8707 end-to-end resource binding (`R2`), OIDC Core 1.0
§11 `offline_access` issuance policy (`R3`), RFC 8693 OAuth 2.0 Token Exchange
with single-hop `act` delegation claims (`P3-4`), multi-replica HA fail-closed
guards / Helm HPA+PDB / backup & restore drills (`P3-5`), automatic JWK hot
rotation with HashiCorp Vault AppRole KV v2 key source (`P3-6`), bounded latency
histograms + OTLP/HTTP async tracer + sanitized structured JSON logging (`P3-7`),
and the compliance baseline (`P3-8`: GDPR Art. 20 self-service data export,
AES-256-GCM MFA secret encryption, HMAC-SHA256 email blind index, and
tamper-evident per-stream audit hash chains with an offline verifier). Four
additive migrations (`V052`–`V055`). The thin client SDKs (`clients/python`,
`clients/go`, `clients/ts`) and `examples/nextjs-demo` are now MIT-licensed.
The pre-release five-scenario ABBA benchmark gate against v1.7.1 caught and
fixed two hot-path regressions (unconditional `ObservabilitySetup` mutex/CSPRNG
overhead when tracing/JSON logging are off, and `Json::Value` deep copies of
`getCustomConfig()`), restoring all five scenarios to full parity (S1 peak
104.0%, S2 peak 96.3% / c=256 145.6%, S3 peak 99.1%, S5 peak 130.6%, S6 peak
96.1%).

### ⚠️ Breaking (security hardening)

- **RFC 8707 audience verification is now enforced by default (`oauth2.enforce_audience = true`)**:
  `OAuth2AuthFilter` and `AuthorizationFilter` fail closed when a bearer token's
  `aud` claim is bound to an external resource indicator URI that does not match
  this resource server (`oauth2.resource_indicator`) or the authorization server
  issuer. Multi-RS deployments must register `allowed_resources` on clients and
  set `oauth2.resource_indicator` on each resource server (or explicitly set
  `oauth2.enforce_audience: false` during migration).
- **Multi-replica HA fail-closed startup guards (`ha.enabled = true`)**:
  enabling `ha.enabled` now rejects `storage.type = memory`, requires Redis for
  sessions/shared state/refresh tokens, and rejects missing or default
  production credentials at startup instead of silently falling back to
  single-node in-process state.
- **Fresh-login consent re-prompt for third-party clients**: every
  re-authentication of a third-party relying party now re-shows the
  authorization (consent) screen, Google-style, instead of silently issuing a
  code from remembered consent. First-party clients (`fulla-portal`,
  `fulla-admin-console`, plus `oauth2.first_party_client_ids` and
  `admin_console.client_ids`) keep direct issuance. The `json=true` login API is
  unchanged for programmatic consumers.

### Added

- **RFC 8707 end-to-end resource binding (`P3-1 R2`)**:
  - Migration `V052__rfc8707_resource_binding.sql` adds `allowed_resources` to
    `oauth2_clients` and persists approved target resource lists across
    `oauth2_authorization_codes`, `oauth2_refresh_tokens`, and
    `oauth2_device_codes`, with cache schema v2/v3 roll-forward across
    Postgres, Memory, and Redis storage layers.
  - Wired RFC 8707 `resource` validation and three-state binding through PAR,
    `/oauth2/authorize`, login, MFA, consent, device authorization, and
    `/oauth2/token` (including refresh rotation and `client_credentials`), plus
    Admin/DCR `allowed_resources` management, OpenAPI/SDK sync, and dual-RS
    cross-audience E2E tests.
- **OIDC Core 1.0 §11 `offline_access` issuance policy (`P3-1 R3`)**:
  - Migration `V053__client_offline_access_policy.sql` adds
    `offline_access_policy` (`legacy` | `strict`) to `oauth2_clients`.
  - In `strict` mode, `refresh_token` is issued only when `offline_access` is
    explicitly requested, consented (and bound to the server-side consent
    challenge), and `refresh_token` is in `allowed_grant_types`; device-code
    flows without persisted user consent omit `refresh_token`, and
    `saveAccessTokenChecked` keeps access-token persistence fail-visible.
- **RFC 8693 OAuth 2.0 Token Exchange (`P3-4 D1+D2`)**:
  - Migration `V054__token_exchange_delegation.sql` adds
    `oauth2_delegation_policies` and `actor_claim` / `exchanged_from_token_hash`
    columns on `oauth2_access_tokens`.
  - Implemented `urn:ietf:params:oauth:grant-type:token-exchange` on
    `/oauth2/token` with explicit per-client grant opt-in, delegation policy
    evaluation, single-hop `act` claim emission (introspection + Redis L2
    pass-through), Admin CRUD endpoints (`/api/admin/delegation-policies`),
    OpenAPI/SDK sync, and AI Wave 3 delegation E2E tests.
- **Refresh access-token scope narrowing**: `POST /oauth2/token` with
  `grant_type=refresh_token` now supports requesting a narrower `scope` subset
  for the newly issued access token while preserving the refresh token's
  original granted scope.
- **Multi-replica HA hardening, Helm HPA/PDB, and backup/restore drills (`P3-5`)**:
  - Added startup HA fail-closed configuration guards, Helm HPA/PDB templates,
    JSON schema validation for `values.yaml`, a multi-replica
    `deploy/docker/docker-compose.ha.yml` topology, and PostgreSQL backup/restore
    scripts + runbooks (`docs/operate/ha-backup-restore.md` and zh-CN mirror).
- **Automatic JWK hot rotation & HashiCorp Vault KV v2 key source (`P3-6`)**:
  - Added policy-driven JWK hot rotation (`KeyRotationPolicy`,
    `FileKeystoreRotationSource`, `VaultKvKeySource` with AppRole auth and
    production TLS guards), immediate emergency revocation, and RFC 9110
    `ETag` / `Cache-Control` support on `/.well-known/jwks.json`.
- **Observability stack (`P3-7 O1–O3`)**:
  - Added bounded cumulative controller latency histograms (`O1`) with explicit
    legacy/bounded client counter export modes and 9-CTest isolation suite.
  - Added shared `RequestContext`, W3C `traceparent` propagation, async
    OTLP/HTTP span exporter (`OtlpHttpTracer`), sanitized structured JSON
    logging (`StructuredLogger`), and a Grafana dashboard template.
- **Compliance baseline (`P3-8 C1–C3` + `V055`)**:
  - Added `GET /api/me/export` GDPR Art. 20 self-service data export with
    per-user rate limiting, indexed audit queries, and fail-closed session
    store handling.
  - Migration `V055__compliance_encryption_audit_chain.sql` widens
    `users.mfa_secret` to `TEXT`, adds `users.email_blind_index`, adds
    `audit_logs.chain_*` hash-chain columns, and creates
    `audit_chain_checkpoints`.
  - Wired `AesGcmDataEncryptor` (AES-256-GCM envelope encryption with mandatory
    AAD and multi-key decryption ring) into `PostgresMfaRepository`,
    HMAC-SHA256 email blind indexing across all user write/update paths and
    `PostgresIdentityRepository::findByEmail`, per-stream SHA-256 audit hash
    chaining in `AuditLogger`, and the offline verifier
    `scripts/ops/verify-audit-chain.py` with RS256 checkpoint verification.
- **CLA check on pull requests** (`.github/workflows/cla.yml`): a bot comments on pull requests listing the commit authors who have not signed the [CLA](CLA.md); a contributor signs by replying with one sentence, and signatures are recorded on the `cla-signatures` branch. Each GitHub account signs once per CLA version (see [CONTRIBUTING.md](CONTRIBUTING.md#contributor-license-agreement)).
- **CLA signature backup tool** (`scripts/cla/export-signatures.sh`): exports the signature record from the `cla-signatures` branch into a dated local backup — raw `cla.json`, a readable index, a snapshot of the CLA text, and forward-only restore instructions (the branch is append-only). Run it before repository transfers or migrations, or on a schedule of your choosing.
- **Third-party notices** ([THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)): records that the repository tree is entirely first-party (AGPL-3.0; the thin client SDKs and the Next.js demo MIT), audits the near-miss directories, and points artifact-level attribution at the dependency manifests and the per-image SPDX SBOMs attached to each GitHub Release.
- **SPDX license header design** ([ADR-0015](docs/adr/ADR-0015-spdx-license-headers.md)): proposed per-file `SPDX-License-Identifier` scheme for first-party sources — identifier value (with the or-later vs only decision left to the maintainer), coverage matrix, generated-tree exemptions (ORM models, SDK clients), CI check design and staged rollout. Bulk application is future work; no source file changes in this release.

### Changed

- **Thin client SDKs and the Next.js demo are now MIT-licensed**: `clients/python`, `clients/go` and `clients/ts` (the `fulla-oauth2` packages) and `examples/nextjs-demo` are MIT from this release on, so a closed-source application can use the client SDKs without a commercial license. The server, the libraries and the embeddable C++ SDK remain AGPL-3.0. The Python package metadata now says MIT, matching the LICENSE file it has always shipped; the TypeScript package and its LICENSE switch to MIT; the Go module and the demo get LICENSE files. A new [LICENSING.md](LICENSING.md) maps each part of the repository to its license; the decision is recorded in [ADR-0016](docs/adr/ADR-0016-thin-client-sdk-licensing.md) and the exception list of ADR-0015 follows it.
- **Published Python releases 1.0.1 to 1.7.1 are provided under MIT**: those twelve releases declare `AGPL-3.0-only` in their metadata while the license file inside each package is the MIT text; the metadata was wrong. Release 1.0.0 declared MIT throughout. The npm package's 1.6.0 was published under AGPL-3.0-only throughout and keeps that license, and the earlier Go tags carry no license file; MIT applies to npm and Go from the next release.
- **Funding manifest** (`funding.json`): a [Funding Manifest](https://fundingjson.org) at the repository root that lists the project's licenses and the individual donation channel (Ko-fi). It carries no service terms.
- **Release notes credit contributors**: each GitHub Release now ends with a "Contributors" section listing the commit and pull request authors of that release, except the repository owner and bot accounts. The list comes from a second git-cliff run with its own config ([`.github/cliff-contributors.toml`](.github/cliff-contributors.toml)); `cliff.toml` and the local `CHANGELOG.md` workflow are unchanged. The step is allowed to fail, so a GitHub API problem cannot block a release.
- **Releases link to an Announcements discussion**: after a release is published, the release workflow links it to a discussion in the Announcements category (allowed to fail). The `github-release` job now declares only the permissions it uses (`contents: write`, `discussions: write`) instead of inheriting the image-push and signing permissions of the workflow.
- **Community policy in the contribution docs**: [SUPPORT.md](SUPPORT.md) now says Fulla is maintained by a solo maintainer (there is still no SLA); [CONTRIBUTING.md](CONTRIBUTING.md) gains an "Other ways to contribute" section, an "AI-assisted contributions" policy (issue reports, comments and PR descriptions must be in the contributor's own words, and only changes the author understands and can explain are accepted), and a note that nobody needs permission to work on an open issue; the pull request template gets a matching checklist line; the README gains a Support section.
- **Commercial inquiries go through email**: the [commercial licensing page](https://fulla.dev/commercial) no longer offers an "open an issue" route for commercial inquiries. The maintainer's email is the primary contact, so inquiries stay private. The `commercial` label is kept for the maintainer's own triage.
- **Theme toggle on the login screens**: the user portal's auth layout (login/register/callback — every page outside the app shell) and the admin console's login page now carry a dark/light toggle next to the locale switcher; both previously had no way to switch theme before signing in.
- **Contributor License Agreement finalized (v1.0)**: [CLA.md](CLA.md) supersedes the v0.1 framework draft. The patent grant now covers recipients of the commercial distribution as well as AGPL recipients; contributors confirm their submissions are original (or licensed so the project can be dual-licensed) and disclose third-party code; organizations sign the Entity CLA in the same document (§10); revocation names the release test and when it takes effect; signing no longer depends on a specific tool. Copyright ownership of existing code is unchanged.

### Fixed

- **Pre-release hot-path lock and config-copy regressions**: added lock-free atomic fast paths in `ObservabilitySetup` when OTLP tracing and JSON logging are disabled (avoiding per-request global mutexes and `OpenSslUuidGenerator` DRBG contention) and replaced by-value `drogon::app().getCustomConfig()` copies with `const auto &` in `TokenAudienceCheck`, `TokenEndpointController`, and `DiscoveryController`.
- **SCIM reverse-proxy routing (#465)**: routed `/scim/*` to the backend across the gateway, SPA Nginx images, and Helm ingress.
- **Conan `util-linux-libuuid/2.39.2` mirror 404**: bumped recipe revision in `conan.lock` to the `cdn.kernel.org` revision so Linux coverage/sanitizer/interop builds resolve cleanly.
- **Production stdout logging stall after SMTP sends (#391)**:
  - Configure `stdout` line buffering (`_IOLBF`) and unbuffered `stderr` at `fulla-server` startup on POSIX so `INFO`/`WARN` log lines flush immediately when `stdout` is piped (Docker `json-file` / systemd) instead of sitting in glibc's 4 KiB full buffer until an `ERROR` triggers `fflush`.
  - Initialize libcurl and the global email service on the main thread before `drogon::app().run()` spawns worker threads (the SMTP and webhook paths would otherwise call the non-thread-safe `curl_global_init()` lazily from a worker thread), set `CURLOPT_NOSIGNAL=1` alongside libcurl SMTP timeouts, and install a discard `CURLOPT_WRITEFUNCTION` so libcurl never falls back to writing to `stdout`.

## [1.7.0] - 2026-12-04

The P2 enterprise federation & eventing release — all six P2 roadmap packages
delivered (OIDC-in upstream federation, audit event webhooks, session
governance & Redis session store, in-memory state elimination for non-sticky
multi-replica deployments, identity ops batch, and open-source SCIM 2.0 server),
plus early delivery of P3-1 RFC 8707 resource indicators, P3-2 RFC 9126 PAR,
and P3-3 RFC 7523 `private_key_jwt`, alongside browser-bound social login
hardening and frontend gap remediation (phase 1+2). The pre-release
five-scenario benchmark gate ran back-to-back against v1.6.0, caught and
fixed a main-event-loop timer contention regression in `RedisCachedTokenRepository`
(restoring S6 userinfo to 93.5% and S3 warm-cache introspect to 145.6%;
S1/S2/S5 at 97.1%/112.7%/108.5%). Seven additive migrations (`V045`–`V051`).

### ⚠️ Breaking (security hardening)

- Renamed the `custom_config.auth.require_pkce_for_public` key to
  `auth.require_pkce` so the name matches the behavior: when enabled (the
  default), PKCE is required for **all** authorization_code clients, not only
  PUBLIC ones — it never distinguished client_type. The old key is no longer
  read (hard cut, same policy as the v1.6.0 `allow_pkce_plain` removal);
  deployments that set `require_pkce_for_public` explicitly must rename the
  key or it silently falls back to the secure default `true`. The rejection
  error_description changed from "PKCE (code_challenge) is required for
  public clients" to "PKCE (code_challenge) is required".

- Bind GitHub/Google/WeChat login to one-time, browser-bound Redis state before
  upstream exchange or account writes. Discovery retains an empty deprecated
  `authorize_url`; use the new provider authorize POST (204 cookie initialization,
  then 200 transaction) and submit JSON/form code + state with Origin and cookies.
  Query credentials and unsolicited/replayed callbacks are rejected. Deploy the
  backend and user SPA together; restart in-flight flows and regenerate SDK callers.
  Failures must disable social providers or roll forward, never restore stateless
  login. See [migration and deployment details](docs/domains/social-login.md).

- Custom C++ `ITokenRepository` implementations must implement the new `inspectRefreshToken`, `rotateRefreshToken` and `revokeTokenFamilyChecked` ports before upgrading refresh consumers. Old implementations remain source-compatible but refresh fails closed with `server_error`; the old optional CAS result is not a reliable storage-error/replay discriminator. See [Refresh Tokens and Revocation Boundaries](docs/domains/token-refresh-and-revocation.md). Publish this migration notice with the next MINOR security-hardening release.

- Code-issuance redirect-URI rejections have their own error code. `POST /oauth2/login`, `POST /oauth2/consent` (approve and deny) and `GET /oauth2/consent/context` now answer an unregistered `redirect_uri` with `VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED` (numeric code 3027, HTTP 400) instead of `VALIDATION_REDIRECT_URI_NOT_REGISTERED` (3013). 3013 is again end-session-only: its client-safe message ("logout redirect URI is not registered") misled integrators who saw it on a failed login (found in the WeKnora RP integration). Callers that match 3013 on the code-issuance paths must switch to the new code; `end_session` behavior is unchanged. The SDK clients, the error-code catalog tables, both frontend message mirrors and the OpenAPI descriptions are updated.

- **Go SDK (`clients/go`)**: adding the four optional query parameters (`page`, `per_page`, `client_id`, `user_id`) to `GET /api/admin/tokens` in `apps/server/openapi.yaml` changes the generated Go client signatures — `Client.GetApiAdminTokens`, `ClientWithResponses.GetApiAdminTokensWithResponse`, and `NewGetApiAdminTokensRequest` (plus the `ClientInterface` and `ClientWithResponsesInterface` interfaces) now accept `params *GetApiAdminTokensParams` (pass `nil` to preserve the previous unfiltered default). Regenerate callers and pass `nil` or a `&GetApiAdminTokensParams{...}` struct when upgrading.

### Security

- Resolved P0/P1 findings from the 2026-12-03 code risk review, including
  migration `V051__client_assertion_jtis.sql` for persistent `private_key_jwt`
  JTI replay tracking across instances.

- Sanitize bundled Nginx callback access/error logs and prevent caching/referrer
  leakage of social authorization responses. External ingress/APM needs equivalent
  redaction. OAuth HTTP adapter failures also omit URLs and exception text that
  could contain upstream credentials. No database migration or release/tag is included.

### Added

- **Generic OIDC-in upstream federation (`P2-1`)**:
  - Migration `V045__upstream_providers.sql` adds the `upstream_providers` registry (`provider_key`, `type`, `issuer_url`, `client_id`, `client_secret`, `scopes`, `claims_mapping`, `enabled`) and migrates the legacy GitHub, Google, and WeChat social providers onto the same registry (config entries act as first-boot seeds only; credentials and enabled state can be rotated without restarting while preserving existing callback URLs).
  - Added `OidcUpstreamAuthService` (OIDC discovery caching, authorization URL generation, code exchange, claims mapping, reusing `AccountLinkFlow` and `oauth2_subject_mappings`), admin CRUD endpoints (`/api/admin/upstream-providers[/{providerKey}]`), public `/api/auth/providers` and `/api/auth/oidc/{provider}/login`, an admin console management view, and a live Keycloak 26 upstream E2E job (`tests/e2e/upstream-oidc/`).

- **Session governance & externalized Redis session store (`P2-3`)**:
  - Introduced the `ISessionStore` domain port with an in-memory default implementation and a Redis-backed implementation for multi-instance deployments, plus Redis refresh-token persistence.
  - Added user self-service session governance endpoints (`GET /api/me/sessions`, `DELETE /api/me/sessions/{sessionId}`, `DELETE /api/me/sessions` for revoke-all) and an Active Sessions panel on the user portal security page.

- **In-memory state elimination & multi-replica readiness (`P2-4`)**:
  - Externalized login/MFA rate limiting, WebAuthn challenges, consent challenges, and session state bridging to shared Redis ports behind opt-in configuration, verified by a non-sticky two-replica E2E smoke test behind round-robin nginx.
  - Hardened MFA TOTP replay tracking (scoped to active secret) and rate limiting, SSRF egress validation, outbound HTTP timeouts, and password-reset session revocation.

- **SCIM 2.0 Server (`P2-6`, open-source AGPL-3.0 core)**:
  - Migration `V050__scim_provisioning.sql` adds `users.scim_external_id`, `scim_groups`, `scim_group_members`, and admin-gated `scim:read` / `scim:write` OAuth2 scopes and RBAC permissions.
  - Implemented RFC 7643/7644 discovery (`/scim/v2/ServiceProviderConfig`, `/ResourceTypes`, `/Schemas`) and Bearer-protected `/scim/v2/Users` and `/scim/v2/Groups` CRUD, RFC 7644 filtering with bounded recursion depth, Entra ID / Okta-compatible `PATCH` operations, and token revocation on user deprovisioning/deletion. Includes `tests/e2e/scim-provisioning/run-scim-drill.ps1`, bilingual docs ([SCIM 2.0](docs/domains/scim.md)), and updated commercial licensing copy (decision D1).

- **RFC 8707 Resource Indicators (`P3-1`, early delivery)**:
  - Added optional `resource` parameter support across token grants (`authorization_code`, `client_credentials`, `refresh_token`, `device_code`) to bind issued access-token audience (`aud`) and rebind on refresh. Malformed indicators are rejected with the new `invalid_target` (400) OAuth2 protocol error (synced across ErrorCatalog, OpenAPI, frontends, and all three SDKs).

- **RFC 9126 Pushed Authorization Requests (PAR), RFC 7523 `private_key_jwt`, and OAuth 2.0 interop extensions (`P3-2` / `P3-3`, early delivery)**:
  - Migration `V049__par_and_private_key_jwt.sql` adds PAR request storage and client JWKS / `private_key_jwt` metadata. Implemented `POST /oauth2/par` with `request_uri` support on `/oauth2/authorize`, and `private_key_jwt` (`client_assertion` / `client_assertion_type`) client authentication on `/oauth2/token` using `JwkManager`.
  - Added RFC 9207 `iss` authorization response parameter and RFC 6750 form-encoded bearer token support.

- **Organization consent-request e-mail notifications (`P2-5a`)**:
  - Filing a consent request now notifies the organization's other owner/admin members, and an approve/reject decision notifies the requester. Notifications are fire-and-forget side effects that start after the HTTP response: a failed or refused delivery never changes the filing or the decision. Every dispatch writes one `org_consent_request_notification_sent` or `org_consent_request_notification_failed` audit event; both names join the closed audit-event set and are therefore selectable by webhook filters.
  - Migration `V047__email_templates_org_consent_request.sql` seeds the `org_consent_request_filed` and `org_consent_request_decided` templates (`en`, `zh-CN`) in `email_templates`. They are editable through the admin e-mail-template API, carry no organization branding and no link (roadmap decision D8), and fall back to compile-time built-ins in memory mode or when the database is unavailable.
  - Mail-relay bounds: one filing reaches at most 20 managers, and one requester triggers at most five "filed" notifications per organization per hour (later filings are still queued in the portal). Delivery requires SMTP; without it the Console e-mail service logs the message. See [Multi-Tenancy](docs/domains/multi-tenancy.md).

- **Admin CSV user bulk import (`P2-5b`)**:
  - New admin endpoint `POST /api/admin/users/import` (requires `users:write`, admin-gated like the rest of `/api/admin/users`). The body carries an RFC 4180 CSV document (header row; `username` required, `email` / `password` / `must_change_password` / `roles` optional), an import `mode` (`partial`, the default, or `strict`), `default_roles` (default `[user]`) and `email_verified` (default `false`). Caps: 2 MiB and 2000 data rows per request; over-cap or malformed documents answer 400 without writing anything. Parsing and row validation live in the framework-free Domain layer (`fulla::identity::user_import`).
  - The 200 response is a per-row report (`created` / `skipped` / `failed` with the line number, an Error_Catalog code and a reason that never carries a password). `skipped` = the username or address already exists, so re-running the same file never duplicates anybody. Rows without a password get a generated temporary password (reported once, `temp_password`) and are flagged `must_change_password`. In `strict` mode any skipped or failed row refuses the whole document before any write, and the writes run in one transaction. Password hashing (PBKDF2, 310k iterations) runs on worker threads off the IO loop; a 1000-row import takes about 4.5 s wall.
  - Audit: one `user_create` event per created user plus one `user_import_completed` summary (mode and counts only, never an address). OpenAPI, the generated Python/Go/TypeScript SDKs, `docs/api/openapi.json` and the endpoint-script suites are updated; `scripts/backend/test-admin-user-import-drill.py` performs the 1000-user import drill (timing, idempotent re-run, in-file duplicate refusal, audit summary).

- **System-level invite-only registration (`P2-5c`)**:
  - Optional sign-up gate, OFF by default: `custom_config.registration.invite_only: true` flips `/api/register` behind admin-issued invitation codes; the key absent keeps every existing deployment on open registration. Public `GET /api/register/info` (`{invite_only: bool}`) drives the portal form, which shows the invite-code field only in gated mode.
  - Migration `V048__registration_invitations.sql` adds the invitation store (unique `code_hash` = SHA-256 of the raw code, optional bound address, `max_uses` / `used_count`, expiry, revocation). The raw code exists only in the admin create response (delivered out-of-band); a database dump cannot be redeemed. Admin console: `POST` / `GET` / `DELETE /api/admin/registration-invitations` (`users:write` / `admin`; list caps at 200, never carries the code).
  - Redemption is ATOMIC: a conditional `UPDATE ... RETURNING` re-checks expiry, revocation, remaining uses and the bound address under the row lock, so N concurrent registrations for one single-use code create exactly one account (verified by a 6-racer integration test). A failed registration returns its use. Refusals collapse into two codes — `VALIDATION_INVITE_CODE_REQUIRED` / `VALIDATION_INVITE_CODE_INVALID` — never revealing which check failed (anti-enumeration). Audit: `registration_invitation_created` / `_used` / `_revoked`; the raw code never appears in logs, the audit trail, or the list. See [Configuration Guide](docs/operate/configuration-guide.md).

- **Webhook subscriptions and async audit event delivery (`P2-2b`)**:
  - Migration `V046__webhook_subscriptions.sql` adds `webhook_subscriptions` (HTTPS-only `endpoint_url`, server-generated `whsec_` HMAC-SHA256 secret, closed-set `audit_events::kAllEvents` filter with `[]` meaning all events, and `enabled` flag), `webhook_deliveries` (`pending`/`delivering`/`delivered`/`dead` states, backoff retry schedule `1m`/`5m`/`30m`, dead after 3 retries, cascading on subscription deletion), and dedicated `webhooks:read` / `webhooks:write` RBAC scopes & permissions (`impliedBy: admin`).
  - Admin endpoints (`/api/admin/webhooks`, `/api/admin/webhooks/{webhookId}`, `/api/admin/webhooks/{webhookId}/rotate-secret`) return plaintext secrets once at creation/rotation, preserve omitted fields on `PUT`, distinguish DB failures (`500`) from empty/not-found results, and block loopback/private/link-local targets unless `custom_config.webhooks.allow_private_targets` is explicitly `true` (re-validated against DNS on delivery).
  - Outbound webhook deliveries sign `"<timestamp>.<body>"` with `X-Fulla-Timestamp` and `X-Fulla-Signature: sha256=<hex>` alongside `X-Fulla-Event` and `X-Fulla-Delivery`. Terminal `delivered`/`dead` rows are pruned after `custom_config.webhooks.delivery_retention_days` (default `30` days). See [Webhooks Guide](docs/domains/webhooks.md).

- **User portal and admin console frontend gap remediation (phase 1+2)**:
  - **User portal (`frontends/user`)**: added passkey (WebAuthn) sign-in on `/login` and per-credential passkey deletion on `/security`; added application editing (`PATCH /api/me/applications/{clientId}`), initial org ownership selection, and ownership transfer (`personal <-> org`, identifying the original creator when returning an org app to personal); added pending organization invitations listing and revocation; added an unverified-email verification resend panel on `/login`; and added self-service withdrawal of pending organization consent requests.
  - **Admin console (`frontends/admin`)**: added delegated permission probing and sidebar/action convergence (including users write-button gating); added role-catalog-driven user management and a first-sign-in forced password change option on user creation; added full audit-log export and paginated/filtered `GET /api/admin/tokens` support (`page`, `per_page`, `client_id`, `user_id`) across OpenAPI and generated Python/Go/TypeScript SDKs.

- Add a native-Linux capacity evidence harness with isolated OAuth sessions, full
  failure/tail retention, strict pilot resource gates, production-limited soak and
  owned fault controls. Formal results require passing protocol smoke, pilot and
  resource gates; no new capacity claim is made. Interrupt cleanup reaps owned
  workers before lease release; setup recovers acknowledged or unacknowledged
  application transfers, and faults retain each instance's exit evidence.
  Budget/export gates verify gzip contents, sealed hashes, sample/statistic counts
  and per-row provenance, rejecting missing, corrupt or reused measurements.

- **Admin console: audit-log CSV export and the claim-mappings editor** (audit wave B,
  closing the frontend legs of two v1.6.0 endpoints): the Audit Logs page gains a
  time-windowed Export CSV action (empty from/to defaults to the last 24h; the
  `AUDIT_EXPORT_WINDOW_REQUIRED` / `AUDIT_EXPORT_TOO_LARGE` catalog messages surface
  through the blob-decoding error path); a new Claim Mappings page drives the
  `/api/admin/claim-mappings` CRUD end to end (create/edit modals with scope-name
  datalist and the source whitelist hint, row-level enable toggle issuing the
  documented full-replace PUT, confirm-guarded delete) — the UI follow-up declared
  in #293. The release process docs now carry the explicit pre-release three-part
  gate (five-scenario benchmark ≥ 90% in-tree, curated CHANGELOG, six-point version
  sync — versioning-and-release.md §11.0 EN + zh, release-engineering checklist,
  PR template section), so the v1.5.0-style silent skip cannot recur.

- **`json=true` on `POST /oauth2/consent`** (the opt-in `/oauth2/login` already had): the endpoint returns the redirect target in a `{"code", "location"}` (approval) or `{"error", "location"}` (denial) JSON body with HTTP 200 instead of a 302, and the PKCE guard rejections of both endpoints return `{"error", "error_description", "location"}` the same way. The bundled consent page uses it to navigate the top-level window itself; `form-action` restricts form submissions, not a script-initiated navigation. The default 302 contract is unchanged for other callers.

- `PUT /api/admin/clients/{clientId}` accepts `token_endpoint_auth_method` (`none`, `client_secret_basic`, `client_secret_post`), and the admin console's application detail page exposes it as a select. The value must agree with the client type (PUBLIC: `none`; CONFIDENTIAL: basic or post) and takes effect at the token, introspect and revoke endpoints immediately. The field was create-only before, so a CONFIDENTIAL client stored as `client_secret_basic` could not be switched to `client_secret_post` without a direct database edit.

- The startup client seeder and the in-memory client repository honor `token_endpoint_auth_method` in `plugins[name=OAuth2Plugin].config.clients` entries, with the same value domain and type rule. An explicit combination that contradicts the client type fails that client's seed with an ERROR log line instead of silently writing `client_secret_basic`. Existing rows are still never overwritten by the seeder.

- `FULLA_OAUTH2_LOGIN_URL` and `FULLA_OAUTH2_CONSENT_URL` override `custom_config.oauth2.login_url` / `consent_url`, the authorize endpoint's login and consent redirect targets. Every shipped config now carries both keys as empty strings so that the overrides land (an override never creates a key); empty means "not set", in which case the unchanged backend-relative defaults (`/login`, `/consent`) apply.

- `FULLA_BACKEND_UPSTREAM` sets the backend address that the frontend and admin console images proxy `/api`, `/oauth2`, `/.well-known` and `/health` to (default `http://fulla-backend:5555`, the compose service name). Their nginx server blocks are now templates (`frontends/user/nginx.conf.template`, `frontends/admin/nginx.conf.template`) rendered by the nginx image entrypoint at container start, so a deployment can relocate the backend without rebuilding the images; only `FULLA_*` variables are substituted. With the default the rendered configuration is identical to the previous one. The compose gateway's `deploy/nginx/nginx.conf` is unchanged — it is bind-mounted, so its upstreams are edited in that file.

- New relying-party guide, [docs/guides/rp-integration.md](docs/guides/rp-integration.md): deployment prerequisites, client registration, the `json=true` consent contract, the legacy direct-`/oauth2/login` semantics (a code is minted without a consent check) and a troubleshooting table.

- The frontends' `normalizeError` passes the Error Envelope's `error.details` through as an optional `details` field, and distinguishes a frontend-side exception thrown before any request was sent (reserved code `__client__`) from a real network failure (`__network__`).


### Changed

- `app.session_timeout` must now be positive when `app.enable_session` is true; configuration validation rejects `0` at startup with an explicit error. Drogon 1.9.13 never registers its event-loop-quit guard for a zero-timeout session `CacheMap`, so static teardown could call `invalidateTimer()` on an already-destroyed `trantor::EventLoop` (undefined behavior — ASan aborts on shutdown), and such sessions never expired. `config.dev.json` now uses `3600` like every other shipped configuration (#382).

- Centralize all 61 existing audit action values without changing stored events; keep JSON field names independent of the event registry. A new static-check guard (`tools/arch-guard/audit_event_guard.py`, with selftest) fails CI when a declared constant is missing from `kAllEvents` or an audit emitter passes an action string literal.

- Share private HTTP response and metrics presentation for authorization-code and
  refresh-token results, preserving existing JSON, status codes, headers and
  grant-specific metrics. Authentication, token rotation and storage flows are unchanged.

- Extract password-login session subject and authentication-state writes into private helpers, preserving overwrite order, the authentication timestamp read, stale-marker cleanup and session-ID rotation. Add real-session and HTTP relogin regression coverage without changing login policy or public APIs.

- Share private success-payload construction for client-credentials and device
  grants, preserving scope presence, refresh-token fields and signed 64-bit
  lifetimes. Device signing, persistence and HTTP/metrics handling remain in place.

- The development compose file (`deploy/docker/docker-compose.yml`) points the backend's authorize login and consent redirect targets at the SPA. That stack has no shared gateway — the backend on 5555 and the SPA on 8080 are different origins — so the backend-relative defaults could not reach the SPA's `/login` and `/consent`; a first-time authorization ended on the backend's own login page and then on a 404. The defaults themselves are unchanged: behind the production stack's gateway or a Helm ingress they already reach the SPA. See [Configuration Guide §4c](docs/operate/configuration-guide.md).

- `FULLA_ENV` is read through one accessor everywhere (`.env` file first, then the process environment). `JwkManager` and `OAuth2Plugin` used to read it raw from the process environment while `ConfigManager` and the server assembly already honored `.env`. A deployment that set `FULLA_ENV=production` only in `.env` now gets the strict behavior it asked for — the ephemeral signing key is refused and the client registry is scanned — where two of the four readers used to treat it as non-production. Conversely, a `.env` that says `development` while the process environment says `production` now relaxes those two checks, to match the other two readers. Any disagreement between the two sources is reported at startup; keep `FULLA_ENV` in one place.

### Fixed

- Keys that are read from the process environment only (`FULLA_SIGNING_KEY`, `FULLA_JWT_KEY_PATH`, `FULLA_AUTO_MIGRATE`, `FULLA_BOOTSTRAP_ADMIN_PASSWORD`, `FULLA_BOOTSTRAP_ADMIN_EMAIL`, the `FULLA_SMTP_*` family, `DETAILED_VALIDATION_ERRORS`) are reported at startup when they are set in a `.env` file. The file is parsed into memory and never exported, so such a value was ignored without a trace — `FULLA_AUTO_MIGRATE` in `.env`, for example, left migrations disabled with no indication why. The reads are unchanged and still ignore `.env`; the production signing-key error now says that those two variables must be real environment variables. Every production read goes through `ConfigManager::getProcessEnv()` / `getEnv()`, and the architecture guard rejects a direct `getenv()` call (rule R5).

- An environment override whose key the loaded config file does not carry is reported at startup (`[ConfigManager] WARNING: <VAR> is set but the config has no '<path>' key; the override was not applied`). It was a silent no-op before. `FULLA_ISSUER` is the common case: `config.prod.json` carries `custom_config.metadata.issuer` and the development `config.json` does not, so the variable only takes effect with a config that has the key. No override behavior changed; only the report is new.

- **A later login from a relying party landed on the portal's home page instead of calling the RP back** (second WeKnora report). Once the IdP's SSO session had ended, or when the RP sent `prompt=login` or a short `max_age`, `/oauth2/authorize` sent the user to `/login` with the authorize request on the query. The portal's guest guard, seeing a still-valid refresh token, treated that user as signed in, bounced them to the dashboard and dropped the authorize parameters. The guard now renders the login page whenever the URL carries an authorize request; the page says why a signed-in user is asked to sign in again and resumes the authorize request after the sign-in. The guard and the login page share one module for the "is this an authorize request" decision. The backend is unchanged: the SSO session and the API tokens stay separate lifetimes, and a token refresh still does not extend the SSO session ([Session Management](docs/domains/session-management.md)).

- **The consent page stayed on "Authorizing…" on a relying party's first authorization** (WeKnora integration): the page submitted the decision with a native form POST and let the browser follow the backend's 302 to the RP callback. Chromium enforces CSP `form-action` on the redirect that follows a form submission (contrary to the CSP spec, w3c/webappsec-csp#8), so a same-origin POST under `form-action 'self'` was blocked as soon as the 302 left the origin. The page now submits with `json=true` and navigates itself from the returned `location`, refusing any non-http(s) target. No CSP directive was relaxed.

- **Login failed with "Network connection failed" on plain-HTTP LAN deployments** (non-secure browser contexts): `crypto.subtle` and `crypto.randomUUID` are undefined there, so PKCE setup threw before the login request was even sent, and the error adapter reported every response-less error as a network failure. The user portal and the admin console fall back to a pure-JS SHA-256 for the S256 challenge (the method is never downgraded to `plain`) and build the `state` UUID from `crypto.getRandomValues`.

- The hourly cleanup cycle threw `std::bad_function_call`: it called `maintainAuditPartitions()` without a completion callback, and the implementation invoked the empty `std::function` unconditionally (observed once per hour in the WeKnora deployment logs).

- The pre-paint theme and `<html lang>` script of both frontends (an inline `<script>` in `index.html`) was blocked by the nginx CSP `script-src 'self'` and never ran. It moved to an external `/boot.js`.

- The registration page states the username rule (1–100 characters: letters, digits, underscore) and validates it before submitting; in production mode the server answers a violation only with the generic 3001 message.

- The user portal's login banner shows the concrete `redirect_uri` the SPA sent when the server rejects it as unregistered.

- Roll back a scope replacement on caught preparation or submission failures so a failed request cannot commit its preceding DELETE. Scope-order regressions now require successful fixture setup and valid readback.

- `PUT /api/admin/clients/{clientId}/scopes` now responds only after the scope-replace transaction commits (#360, found in the PR #348 deep review). Previously the 200 went out when the last INSERT completed — before the destructor-time COMMIT — so a caller that immediately issued a grant or a scopes GET could observe the old scope set, and a `validateClient` cache miss in that window could refill the cache with the stale set for a full TTL. Both success branches (empty and non-empty scope sets) now respond from the transaction commit callback, after the cache invalidation; a failed COMMIT returns `DB_QUERY_ERROR`, and statement failures keep their existing single error response. Response body shape is unchanged.

- Keep the reserved `fulla_cache_total` family from being registered or modified through the Gauge API when its collector is missing or misconfigured. Unit tests now prove the rejection in the missing, counter, and gauge states, and a running-adapter fixture covers bounded cache routing and generic metric export.

- Export the bounded `fulla_cache_total{repo,outcome}` counter through the existing Prometheus exporter via a dedicated whitelist path, independently of INFO logging and without double-counting against the generic IMetrics counter/gauge export (#343). The four official configurations register the counter; custom configurations must register the same collector explicitly. Missing exporters remain optional; non-whitelisted label values and invalid increments never create series.

- Persist and read back access-token `issued_at`/`not_before` consistently in PostgreSQL. Zero-valued inputs use one captured application second instead of rounded database defaults, preventing newly issued tokens from being temporarily inactive. Memory, Redis and PostgreSQL access-token introspection reject future `not_before` values (#342).

- Honor WebAuthn-disabled builds throughout Conan, crypto/test compilation and build/install SDK exports: libcbor is no longer required when the feature is OFF. Validate all supported social/WebAuthn combinations, preserve full-feature route baselines, and check trimmed routes and real external SDK consumers.
  The runtime probe uses the test target's explicit configuration and migration resources on all generators, isolates its listener environment, and SDK consumers reset the libcbor discovery cache when toggling the feature back ON.
  Social-disabled test collection also excludes the upstream-provider HTTP fixture, whose helpers require the social services.

- Advisory-lock transactions now guard every asynchronous continuation: a synchronous throw from `withAdvisoryXactLock`'s statement chain or a caller's continuation no longer escapes into the Drogon event loop (the SIGABRT class the Mapper-construction rule guards against), and lock-acquisition failures roll the transaction back instead of leaving it to the destructor-time COMMIT. The consent-specific `withConsentTransaction` became a thin adapter over the shared helper (#323 unification). The interactive `/oauth2/consent` submit joined the once-sink ten-second HTTP completion deadline: it queues behind the organization-consent advisory lock for org-bound approvals, and a wedged transaction now yields a retryable error instead of an indefinitely hanging browser. `makeOnceResponse` moved from the server assembly to the public `fulla/drogon/http/OnceResponse.h` header (additive API baseline).

- Align API documentation with the existing dynamic-registration admin/403 gate, stored introspection organization context and client-management tags. Clarify refresh failure and cache convergence boundaries, in-process Memory atomic operations, hashed invitation storage and PBKDF2 development recovery; remove shell-expanded password-reset SQL examples. No authorization or token-lifetime behavior changes are introduced.

- Organization consent-request approval now atomically commits every scope, the request decision and pending siblings; rejection rechecks and confirms the same transaction boundary. Current manager membership is revalidated under locks, and pair revocation serializes with approval so it cannot miss a newly inserted scope. Reapproval preserves the existing no-expansion/self-heal policy. Approving a request whose client has been soft-deleted now returns the same 404 as a missing/foreign request id (previously it returned 200 and wrote grants for the deleted client); rejection and withdrawal of such a request keep working. Consent-request withdrawal and pair revocation joined the ten-second once-sink HTTP completion deadline (they queue behind approval transactions on the request row / pair advisory lock). Application listing synchronizes its parallel owner queries and shares a single completion sink; these control-plane endpoints fail once at a ten-second HTTP deadline without claiming that an unconfirmed database commit rolled back. See [consent decision recovery](docs/domains/multi-tenancy.md#31-consent-decisions-retries-and-recovery).

- **Admin-scope DB load could be silently dropped during plugin startup, gating on the hardcoded fallback set**: `OAuth2Plugin::initAndStart` issues the admin-scope query via `initStorage` at the top of startup but constructs `authorizationService_` ~150 lines later — the DbLoop callback reading the member was a data race, and its null-guard **silently discarded the DB-loaded `requires_admin_role` set whenever the callback won the race**, leaving the authorization gates on the hardcoded default set (wrong semantics for any deployment with non-default admin-scope rows). Found by tsan-nightly's first genuine run (2026-11-09); fixed with a mutex-ordered handshake (`pendingAdminScopes_` stash, flushed at the construction site under the same lock).

- **Coverage CI never ran the 512 non-monolithic tests**: the "everything else" ctest filter `-R "^(?!.*OAuth2Tests).*$"` used a negative lookahead ctest's regex engine cannot compile — it matched zero tests, printed "No tests were found!!!" and still exited 0. Every Contract repository test was silently skipped on all coverage runs, and the nightly gate read the missing library-layer data as regressions. Fixed with the POSIX-safe `ctest -E '^OAuth2Tests$'`; the full 598-test suite now runs and the ratchet passes against the 2026-09-05 baseline unchanged.
- Refresh rotation now validates client binding before consumption and atomically commits old-RT consumption with the new AT/RT pair in Memory/Postgres. Family revocation shares the rotation lock and confirms its transaction, so concurrent reuse cannot leave a later valid pair. Expired refresh metadata is retained only while needed to revoke an associated active access token. Storage errors do not masquerade as replay; failed or unconfirmed persistence never returns tokens.
- Token cache records preserve organization binding, reject legacy payloads that omitted it, and use absolute refill deadlines with an atomic revocation check. Cache reads complete once within a five-second local deadline even when Redis queues a command without callbacks. PostgreSQL token security reads use the master; misses/failures can increase primary read traffic. Introspection owner lookups distinguish confirmed absence from failure, never cache errors and return only `active:false` when unavailable. Existing user/client/role policy boundaries are documented separately from token revocation.

- **Race in the consent fan-out could produce wrong authorization decisions under load**: `AuthorizationService::evaluateScopes` fanned one DB lookup out per requested scope, and the per-scope finishers ran unsynchronized on whatever IO thread their DbClient callback landed on — with multiple IO threads the shared consent map and the outstanding-scope counter were mutated concurrently. Observed as an ASan heap-buffer-overflow inside the `unordered_map` buckets plus a torn counter that fired the completion callback early (incomplete consent summary → authorize bounced back to the consent screen) or never (request hung). Latent since the v1.5.0-M2 organization-consent union fan-out; first caught by the ASan CI leg on 2026-11-07. The finishers are now serialized by a per-request mutex; the summary evaluation and completion callback fire exactly once, outside the lock.

- **`PUT /api/admin/roles/{roleId}/permissions` answered 500 for unknown permission names** (the documented contract, openapi: "Invalid body or unknown permission names" → 400, and the P1-8 design, "unknown names fail the whole replace"): the fail-the-whole-replace branch routed through the shared transaction-error path, which classifies every failure as `DB_QUERY_ERROR` (500). A user-input validation miss is now `VALIDATION_INVALID_INPUT` (400); genuine DB/rollback failures keep the 500 classification. Found by the new admin endpoint-script case (unknown-name full-replace), audit wave A 2026-11.

- Endpoint-script and test-tier debt from the 2026-11 P0/P1 retro audit: both endpoint script suites (`test-admin-endpoints`/`test-oauth2-endpoints`, sh + ps1) gain coverage for every endpoint added in v1.5.0/v1.6.0 (audit CSV export, claim-mappings, custom attributes, role permissions, email templates, org lifecycle + tombstone, authorize-context, WebAuthn credential delete, end_session dedicated post-logout list) — closing the roadmap §7-3 DoD gap; the MFA backup-code login fall-through gains an HTTP-level end-to-end regression net (one-shot CAS, both hash-case forms, `mfa_backup_code_used` audit row, re-bind flag); the testing guide documents the four-driver RP interop gate (EN + zh mirror).

## [1.6.0] - 2026-10-30

The P1 platform release: eight packages from the 2026-10 improvement
roadmap — email templates, audit export, branding, org management
completion, RBAC permission enforcement (ADR-0014), claims mapping,
the TypeScript SDK + Next.js demo (with a browser-mode interop driver
that caught a login-CSP bug breaking every browser RP login), and
RFC 7591 registration surfaced end to end. The pre-release
five-scenario benchmark gate ran same-machine against v1.5.0, found two
hot-path regressions and fixed them in-release (userinfo/introspect at
97-112% of v1.5.0). Five migrations (V040–V044, additive).

### ⚠️ Breaking

- **userinfo: the legacy `username` key is removed.** userinfo still emits
  the standard `preferred_username` claim; the non-standard `username`
  dual-emission (kept for one release as pre-announced in 1.5.0) is gone.
  Relying parties reading `username` from userinfo must switch to
  `preferred_username`.
- **`auth.allow_pkce_plain` is removed** (the one-release transition hatch
  introduced in v1.5.0 for `code_challenge_method=plain`): the authorize
  endpoint now rejects plain PKCE unconditionally — the config key no
  longer exists, and a leftover entry in a shipped config is inert.
  Deployments whose PUBLIC clients still rely on plain PKCE must migrate
  to S256 (RFC 7636); the rejection error says exactly that.

### Fixed

- **Two per-request DB round trips on hot paths found by the v1.6.0
  five-scenario gate** (each cost its scenario 17-18% QPS vs v1.5.0, both
  found and fixed in the same benchmark campaign):
  - userinfo/issuance re-queried `claim_mappings` on EVERY call
    (StorageClaimMappingsProvider had no cache) — now wrapped in a
    process-local cache (CachedClaimMappingsProvider), invalidated from
    every claim-mapping write path (the same hook that refreshes
    discovery's claims_supported), TTL only bounding cross-process drift;
  - introspection's P1-4 org-overlay queried `oauth2_client_owners` on
    every call — now a 3s→60s TTL plugin cache (fast path: lock+lookup,
    no allocation), invalidated precisely from the two owner-row write
    paths (open-platform suspend/resume; org soft-delete cascade, after
    commit). OrgLifecycle/ClaimsMapping semantics verified unchanged
    (delete→introspect-inactive and CRUD→immediate-publication e2e both
    green).

- **Browser RP logins were silently broken by the login page's CSP**
  (`form-action 'self'`): modern Chrome/Edge enforce `form-action` across the
  redirect that follows a form POST, so the 302 to the relying party's
  redirect_uri after a successful login was cancelled (`ERR_ABORTED`) for
  every browser-based RP. Found by the new nextjs-demo browser e2e — the
  json-mode interop drivers structurally cannot see it. The login page now
  carries an OAuth-broker profile,
  `form-action 'self' https: http://localhost:* http://127.0.0.1:*` (any
  https redirect target; loopback origins for dev RPs; plain-http
  exfiltration stays blocked), locked by
  `Integration_Bootstrap_SecurityHeaders_LoginPageIsOauthBroker`.

### Added

- **Client/organization branding across the authorization screens**
  (P1-1, #279): applications and orgs get brand fields — `logo_uri` on
  clients and applications (V041, https-only with the loopback exemption,
  no userinfo/fragment, ≤512 — deliberately not the redirect-URI
  validator) and `logo_uri`/`primary_color` (`^#[0-9a-fA-F]{3,6}$`) on
  orgs, accepted on admin client create/update, portal application
  create/update and both org-create paths. `GET /oauth2/authorize-context`
  additionally returns the client logo and the owning org's brand block
  `{org_name, logo_uri?, primary_color?}` (admin-seeded clients keep
  `org:null`); the consent context gains the client display block, org
  banner fields, and server-side localized scope descriptions
  (`oauth2_scopes.description_zh`, V041 backfills the 16 seeded scopes; a
  zh* locale picks zh with en fallback) — every failure degrades to the
  pre-P1-1 shape, never an error. The consent page renders logos only via
  `<img src>` (SVG inert in img context, referrerpolicy=no-referrer,
  letter-avatar fallback); the user and admin SPAs gain an nginx-layer
  CSP (neither had one). The same package removes the
  `auth.allow_pkce_plain` hatch — see Breaking.
- **DB-backed, localized, admin-editable email templates** (P1-2, #278):
  the three previously hardcoded plain-text emails (verification /
  password reset / org invitation) move to an `email_templates` table
  (V040, seeded 3 keys × en/zh-CN with both text and HTML, idempotent).
  Rendering is `{{var}}` with mandatory HTML-escaping of substituted
  values; resolution falls back DB (key,locale) → DB (key,en) →
  compile-time built-in; SMTP delivers text+HTML as
  `multipart/alternative` (empty HTML degrades to the legacy single-part
  message). Admin API (admin-gated): `GET /api/admin/email-templates`,
  `GET/PUT /api/admin/email-templates/{key}/{locale}`, and
  `POST /api/admin/email-templates/{key}/{locale}/test-send` — test-send
  recipients are whitelisted (the admin's own address or
  `email.test_recipients`) under a rolling-24h per-admin quota counted
  from `email_test_sent` audit rows. A save-time content policy rejects
  script/iframe/form/object/embed/base tags, `javascript:`/`data:`/
  `vbscript:` schemes, and outbound http(s) links outside
  `email.allowed_link_domains`; verification/reset link domains derive
  only from `config.frontend.url`, so those emails carry no org branding
  regardless of configuration. New error codes 3017-3020; audited as
  `email_template_updated` / `email_test_sent`; admin SPA page
  (list/edit/test-send) with en/zh i18n.
- Custom attributes + claims mapping (P1-3, #280): `users.custom_attributes`
  (self-service `GET/PUT /api/me/profile/custom-attributes`, depth ≤ 2,
  ≤ 8 KiB, strict key grammar) and the `claim_mappings` table with admin CRUD
  (`/api/admin/claim-mappings`; reserved-claim blacklist, source whitelist
  `custom_attributes.<key>`/`user.display_name`, `openid` trigger forbidden).
  Mapped claims publish on id_token (code + refresh paths, re-evaluated at
  rotation) and userinfo, gated on the mapping's trigger scope;
  `claims_supported` advertises enabled mapping claims.
- **Organization management completion** (P1-4, #281): admin
  `PATCH /api/admin/organizations/{slug}` (name/logo_uri/primary_color,
  slug immutable, P1-1 brand validators reused; audited `org_updated`)
  and `DELETE /api/admin/organizations/{slug}` — soft delete (V042
  `organizations.deleted_at` + a partial live-slug index) with a closed
  cascade in one advisory-locked transaction: the slug is tombstoned to
  `slug#del-<id>` and both create paths reject re-registering the name
  (409 — same-name impersonation guard, audit rows still point at the old
  id), pending invitations and succession nominations are voided, org
  consents revoked, owned clients suspended (their new client-credentials
  auth answers `invalid_client`), memberships detached; audited
  `org_deleted`. `GET .../{slug}/members` (roster, users:read) and
  `DELETE .../{slug}/members/{userId}` (users:write, last-owner
  protected — transfer ownership first; audited `org_member_removed`)
  complete member administration. Introspection overlays the
  client-owner row so tokens of suspended (org-deleted or
  open-platform-moderated) clients introspect `active:false` (residual
  window bounded by the access-token TTL), and every organizations read
  path filters `deleted_at` — `org_ctx` disappears at the next refresh.
  The admin console gains the org detail page (edit, roster, ownership
  transfer, delete behind a cascade-explaining danger zone).
- TypeScript/JavaScript SDK `fulla-oauth2` (clients/ts, P1-5 #282): a
  generated typed surface from the single OpenAPI spec (pinned
  `@hey-api/openapi-ts` 0.99.0; the emitted fetch client is self-contained —
  zero runtime dependencies) plus a handwritten auth layer (client-sdk D5):
  authorization-code flow with PKCE S256 + state/nonce
  (`completeAuthorizationFlow` rejects state mismatches and error callbacks
  before any network call), rotating refresh, and a client-credentials M2M
  client (proactive refresh under clock skew, serialized refreshes, exactly
  one 401-triggered retry). vitest red lines lock the RFC 7636 test vector,
  the byte-exact redirect_uri round-trip, confidential-client Basic auth
  (F-017), and refresh-replay/401-loop semantics. `tools/clients/
  regen_clients.py --ts-only` and the clients-sdk workflow drift-gate the
  generated tree; `clients/ts/package.json` joins the pyproject==cmake
  version linkage. npm publishing runs via a manual-dispatch workflow
  (decision D7: NPM_TOKEN lands before the v1.6.0 tag; until then build and
  pack are verified and publish is skipped with a notice).
- **nextjs-demo** (`examples/nextjs-demo`): App Router reference web app —
  login → callback (state+PKCE verified server-side) → httpOnly-cookie
  session → userinfo → protected API (`/api/me`) → RP-initiated logout —
  consuming the SDK exactly as an npm consumer would (`file:` dependency
  against the built dist; public client, so zero secrets in the repo). Its
  Playwright smoke joins interop.yml as the FOURTH driver: unlike the three
  json-mode RP libraries it drives a real browser through the whole chain
  (cookies, redirects, the real login form).
- **Audit log CSV export + partition retention** (P1-6, #283):
  `GET /api/admin/logs/export` (admin role, `audit:read`) accepts the
  list endpoint's filters (action/outcome/actor_id) plus a MANDATORY time
  window (`from`/`to`, epoch seconds; an explicit `all=true` is the only
  waiver, else 400 `AUDIT_EXPORT_WINDOW_REQUIRED`); output is row-capped
  by `audit.export_max_rows` (default 500k; the per-request `limit` can
  only lower it) with a count-first 400 `AUDIT_EXPORT_TOO_LARGE` carrying
  a narrowing hint (unbounded-export DoS guard). CSV cells are
  formula-injection hardened per OWASP — a leading `= + - @` tab or CR
  gets an apostrophe prefix before RFC 4180 quoting (`user_agent`/`ip`/
  `details` are fully user-controlled) — and every export writes an
  `audit_exported` audit row. Retention: `audit.retention_months`
  (0/unset = keep forever) makes the cleanup cycle drop monthly audit
  partitions whose whole month precedes the cutoff (the real V025
  `audit_logs_pYYYY_MM` naming, re-validated before DROP; the DEFAULT
  partition is never a candidate).
- **Dynamic client registration documented + surfaced in the admin console**
  (P1-7, #284): `POST /oauth2/register` (RFC 7591, admin-gated) existed but
  was invisible to integrators. build-an-app.md (EN + zh-CN mirror + llms)
  gains a "Programmatic registration (RFC 7591)" section with a curl
  sequence verified end-to-end against a fresh dev stack (admin token via
  the seeded portal client → register → 201), a request-field table and the
  `post_logout_redirect_uris` authority semantics. The admin console
  Applications page adds a "Register (RFC 7591)" form (client name/type,
  token_endpoint_auth_method dropdown — locked to `none` for PUBLIC, per
  F-017 — redirect URIs, RFC 7591 grant checkboxes without device code,
  post-logout array; deliberately NO logo_uri field, which the DCR body
  does not process). Success shows the generated `client_secret` exactly
  once, same display semantics as the portal. Audit reuses
  `client_registered`. Four new mock-driven e2e tests cover the modal shape,
  the PUBLIC lock, the full register→secret-once→list-appearance chain
  (with request-body contract assertions) and the client-side redirect-URI
  guard.
- **Permission-based RBAC enforcement across all three gates** (P1-8,
  #285, implements ADR-0014): a role's permissions — V043 seeds the
  catalog with the nine V023 resource-scope names + `admin`, retires the
  four legacy V005 names in place, and grants the admin role the full
  set — are enforced end to end, so delegated administration (a helpdesk
  role holding only `users:read`, per the shipped config example) works:
  token issuance rejects any admin-class scope outside the user's
  permission union (the 2-step portal login tiers scopes through the same
  engine — it previously handed a delegated console unfiltered
  admin-class scopes), the admin-role requirement check resolves
  permission-based via the shared RolePermissionResolver, and
  `rbac_rules` entries accept an object form `{"permissions": [...]}`
  matched most-specific-first (the `/api/admin/.*` catch-all and the
  default-deny baseline are untouched).
  `GET/PUT /api/admin/roles/{roleId}/permissions` (full-replace; unknown
  names fail the whole replace; audited `role_permissions_updated`;
  resolver cache invalidated on commit) manages the sets, with a
  permission multi-select on the admin Roles page. A login-flow bug
  found en route is fixed on both paths: the login leg passed `public_sub`
  where the subject resolver needs the numeric id, silently dropping the
  admin scope.

## [1.5.0] - 2026-10-16

The correctness & trust release: the 2026-10 IAM gap analysis drove a P0 sprint
that unifies the token subject, scope-gates userinfo claims, makes MFA backup
codes actually consumable, and gives discovery metadata a CI-enforced
reconciliation contract — verified end-to-end by a new three-library RP
interop gate. One migration (V039, additive).

### ⚠️ Breaking / Required reading before upgrading

- **Token subject unified on the UUID `public_sub` (hard cut)**: previously the login path minted the UUID subject while the authorize-silent and consent paths minted the NUMERIC internal id — one human could resolve to two RP identities. Every issuance path now mints the UUID. Relying parties that stored the numeric subject will see it become the UUID at the user's next login/refresh: re-map accounts via a secondary identity (e.g. email) or force re-login. Legacy numeric-subject refresh families are normalized once at rotation (via `oauth2_subject_mappings`); an unresolvable numeric subject is rejected fail-closed, never guessed.
- **userinfo claims are scope-gated (OIDC Core §5.4)**: `name`/`preferred_username`/`picture` now require the `profile` scope and `email`/`email_verified` the `email` scope; `sub` alone is unconditional. Tokens that previously received profile/email claims under a bare `openid` scope now receive `sub` only — request the matching scopes. The standard `preferred_username` claim is emitted (the legacy `username` key dual-emits until v1.6.0).
- **PKCE is S256-only at the authorize endpoint** (RFC 9700 §2.1.1 direction): `code_challenge_method=plain` is rejected, and an omitted method no longer defaults to plain (the RFC 7636 §4.3 default) — a challenge must name S256 explicitly. The `auth.allow_pkce_plain` config escape hatch (default false) re-enables plain for one release.

### Added

- **MFA backup codes are usable at login** (they were generated, stored and displayed but never consumable — a lost authenticator locked the account out). A failed TOTP attempt falls through to the backup codes on both the wired and legacy verify paths; matching is case-insensitive over the hex (the two historical write paths hashed with different case), consumption is a one-shot string-equality CAS (`UPDATE … WHERE id=$ AND mfa_backup_codes=$old RETURNING id`), the audit trail gains `mfa_backup_code_used`, and the token response carries `backup_codes_remaining` — exhausting the last code forces a TOTP re-bind prompt on the security page.
- **Application display name on the login and consent screens**: new public `GET /oauth2/authorize-context?client_id=` (active clients only; every failure degrades to the raw id), a "Continue to {app}" header when resuming an authorization, and the consent screen renders the registered name instead of the raw client id.
- **`DELETE /api/me/webauthn/credentials/{credentialId}`**: passkeys finally removable; the delete predicate binds ownership (user_id AND credential_id) so foreign and unknown ids answer the same generic 404; audited as `webauthn_credential_deleted`.
- **Dedicated `post_logout_redirect_uris` registration** (V039): end_session previously validated the post-logout redirect against the client's LOGIN redirect list. A non-empty dedicated registration is now authoritative (a login-valid URI not registered for logout is rejected); empty preserves the legacy fallback. Dynamic registration accepts/echoes the new array.
- **Catalog-backed discovery + reconciliation contract**: `scopes_supported` is served from the DB scope catalog (60 s cache; memory-mode fallback) on both metadata endpoints — `org` and the resource-scope family stop being implemented-but-unadvertised; `claims_supported` is reconciled to the actually emitted set; new integration tests freeze grants/auth-methods/PKCE/scopes/claims on BOTH endpoints so metadata drift fails CI.
- **RP interop smoke gate** (`tests/interop/` + `.github/workflows/interop.yml`): openid-client v6, authlib and go-oidc drive discovery → auth-code + PKCE(S256) → strict id_token verification → userinfo sub-consistency → refresh rotation → end-session against a real stack; all three verified green against the live server (identical subject across libraries — the unification proven cross-library). Runs on master/release branches as the release gate.
- **ADR-0014**: the RBAC permission-enforcement design contract (permissions = a role's resource-scope set, integrated into BOTH existing admin-scope gates; delegated administrators unlocked) for the v1.6.0 implementation.

### Changed

- **Audience is written on every issuance path** (authorization code, client credentials, refresh rotation): the `audience` column existed since V002 but was never written, so introspection's `aud` was permanently empty. No new protocol parameters — RFC 8707 resource indicators stay on the roadmap.
- Subject resolution is dual-key end to end: `getInternalUserId` falls back from the mapping table (numeric-keyed local rows, V027) to `users.public_sub` with the liveness check preserved.

### Fixed

- Documentation drift from the gap analysis: the unimplemented **front-channel logout claim removed from README**; the oidc-guide id_token claims tables rewritten (profile/email claims come from userinfo with scope gating, not the id_token; `auth_time`/`amr`/`acr` documented); TECH_SPECS and the drogon AGENTS.md now state the real password hashing (PBKDF2-SHA256, 310k iterations).
- The consent-context endpoint's session gate accepts the OIDC subject (it still compared the numeric internal id and 403'd every request after the subject unification).
- Memory-mode deployments no longer reach `getDbClient()` on the new code paths (Debug builds abort there, not throw): the backup-code consumption, WebAuthn credential delete, dual-key subject fallback and scope-catalog fetch all degrade gracefully instead.

## [1.4.0] - 2026-10-09

The multi-tenancy release: organizations become real protocol-level tenants, the
self-service open platform ships, external login providers become
deployment-configurable, and the commercial licensing page goes live. Six
migrations (V033–V038) — all additive except the documented dead-column drop.

### ⚠️ Breaking / Required reading before upgrading

- **`users.org_id` admin write surface removed** (V036 organization-anchor unification): the admin create/update APIs no longer accept `users.org_id` — organization membership is expressed exclusively through the M:N `organization_members` table (and `oauth2_client_owners.org_id` for applications). The column itself is retained but deprecated until v2.0. The dead `oauth2_clients.org_id` column (never written or read) IS dropped by V036.
- **External-login frontend build variables removed**: `VITE_GITHUB_CLIENT_ID` / `VITE_GOOGLE_CLIENT_ID` / `VITE_WECHAT_APPID` are gone from the SPA and the Docker build chain. Provider availability is now server-side config (`custom_config.external_auth.*` plus the new `tiers` block) discovered at runtime via the public `GET /api/auth/providers` endpoint — flipping a tier or removing credentials takes effect on backend restart, no frontend rebuild. Deployments that set the old variables simply ignore them.
- **Non-member organization endpoints answer 404, not 403**: `/api/me/organizations/{slug}/*` membership failures now render the same shape as a nonexistent org (anti-enumeration, closing the org-slug existence oracle). Members who lack a manager role still get 403. Scripts keying on the old 403 for non-members must expect 404.
- **Organization invitations are single-use, email-verified, 72h, and now stored hashed** (SHA-256, the password-reset pattern): a database dump can no longer redeem invitations. Pending invitations created by pre-1.4.0 dev builds hold plaintext and are not redeemable — re-issue them.

### Added

- **Organization context in the OAuth2/OIDC protocol** (tenant semantics): the authorize endpoint accepts an `org_id` hint (numeric id or slug) validated by the org context gate — the requester must be a live member, and the client must belong to that org or hold an active organization consent; organizations can additionally require MFA for org-context authorization (`require_mfa`, enforced at the gate). The binding flows through the code→token chain (including refresh), tokens issued with the `org` scope carry an **`org_ctx` claim** (`{org_id, org_name, roles[]}` — active organization only, never the membership list), userinfo re-checks membership on every request, and introspection exposes `org_id`.
- **Organization-level admin consents + consent-request workflow**: org owners/admins can grant consents on behalf of the organization (members then skip the personal consent prompt for covered scopes — prompt behavior only, never scope enlargement); members without manager rights file consent **requests** that managers approve/reject from the portal. Revocation affects future authorizations only (per-tenant ruling; in-flight tokens are untouched).
- **Owner succession**: owners nominate a successor (two-step nominate→accept with optimistic arbitration), a soft-deleted owner's seat auto-effects from a pending nomination, and the admin `POST /api/admin/organizations/{slug}/transfer-ownership` rescues orgs with no eligible successor (previous owners demote to admin).
- **Organization-scoped client credentials**: tokens for org-owned applications carry the `org_id` claim (subject stays the client id); introspection reports it.
- **Self-service open platform**: `POST /api/me/applications` (quota'd per user, rate-limited, https-or-loopback redirect URIs), the portal's **My Applications** page (credential rotation shown once, suspend/resume, org transfer, deletion), org-owned application management, RFC 7591 dynamic registration at `POST /oauth2/register` (admin-gated), and organization invitations with single-use tokens.
- **External login provider tiers + runtime discovery**: `external_auth.tiers.{domestic,international}` gate WeChat and GitHub/Google respectively (default both on; env aliases `FULLA_EXTERNAL_TIER_*`); the new public `GET /api/auth/providers` returns each enabled provider with a fully built `authorize_url`, and the login page renders its social buttons from that response.
- **Commercial licensing page** (`/commercial`, en + zh): the open-core commitment (protocol semantics free forever, core never moves behind a paywall, no SSO tax), dual-license options, tier-by-org-size pricing structure (no numbers — quotes on request), and the enterprise roadmap under a customer-triggered wording. README links it from the License section.
- **Profile display name / avatar URL** user fields (admin + self-service PATCH with format validation).
- `llms.txt` / `llms-full.txt` AI-native documentation artifacts, generated from the docs tree in CI (never stale).

### Changed

- **Audit trail gains actor attribution and an organization dimension**: authenticated org/open-platform mutations no longer audit as `anonymous` (the auth filter's user id is used), and org-scoped actions populate the V036 `audit_logs.org_id` column.
- **Client cache invalidation ordering** hardened: application updates invalidate the Redis client cache after the write commits (a pre-commit DEL could re-serve a stale row for a full TTL).
- Organization membership lookups on decision endpoints distinguish infrastructure failures from business states (#230 policy: 5xx instead of masquerading 404/409); consent-grant and succession transactions carry exactly-once completion guards.
- Open-platform config blocks are complete in every shipped config (env-override channels all land); the user SPA's new account pages use the semantic surface token (dark-mode correct).

### Fixed

- **Six self-service portal mutations sent form-encoded bodies to JSON-only endpoints** and always failed against the real backend (create org, invite, accept invitation, nominate successor, create application, profile update) — the mock-based e2e suite could not catch it; the specs now assert the request content type.
- White input fields in dark mode on the new account pages (`bg-white` → `bg-surface`).
- Consent-panel and members-panel race guards cover their error paths (a late failure for a previously open org no longer renders over the switched-to panel); post-mutation refresh no longer flickers or clears the invite input.

### Known behaviors (operator notes)

- **The fail-closed client-owners lookup is on the auth hot path**: every client resolution now also reads `oauth2_client_owners`, and any error there (including for admin-seeded clients with no owners row) resolves as suspended/invalid — security-correct by design, but a transient failure of that one table is an auth outage, and suspensions propagate only after replica lag.
- **Introspection reports the token's stored `org_id` without a live membership re-check** (bounded by the access-token TTL); userinfo and id_token issuance DO re-check — resource servers keying tenant authorization on introspection should treat it as token facts, not current membership.
- Social login authorize URLs remain stateless (pre-existing login-CSRF posture; the account-link flow already carries a one-time state) — tracked for a follow-up.

## [1.3.2] - 2026-09-17

### Added

- **Production switch for passkeys (WebAuthn)**: the `FULLA_WEBAUTHN_RP_ID` / `FULLA_WEBAUTHN_RP_NAME` / `FULLA_WEBAUTHN_RP_ORIGINS` env overrides now actually reach a docker deployment — the production compose file passes them through, and the prod config ships a `webauthn` block with an empty `rp_origins`, so passkeys stay fail-closed (#142) until the operator sets `FULLA_WEBAUTHN_RP_ID` + `FULLA_WEBAUTHN_RP_ORIGINS`. Previously the env rows existed but overrode nothing: env overrides only land on config paths that exist, and the prod config had the block commented out.

### Fixed

- **`full-test.sh` on a fresh Linux environment died at "drogon_ctl not found"**: the ORM-regeneration step needs `drogon_ctl`, which only appears in the Conan cache after the first build. `env_common.sh` now discovers it (PATH → build output → Conan cache, the same pattern `build.sh` and CI already use), and `full-test.sh` bootstraps itself with a one-time build pass when nothing is installed yet.

## [1.3.1] - 2026-09-15

### Fixed

- **TOTP entries in authenticator apps showed the internal codename**: adding MFA rendered the entry as `OAuth2Server:<opaque subject>` — the issuer defaulted to the internal codename and the setup endpoint passed the public subject as the account label. The issuer now defaults to `Fulla` (configurable via `custom_config.mfa.totp_issuer` or the `FULLA_MFA_TOTP_ISSUER` env override) and entries are labeled with the username. Existing authenticator entries keep working; re-adding the entry picks up the new name.
- **The bootstrap admin was locked out of the console after the first password change**: the seeded placeholder email (`admin@example.com`) can never be verified and the login flow's email-verified gate sits after the forced password change — the first real login was rejected with `5001 AUTHZ_ACCESS_DENIED: email not verified`. The bootstrap admin now ships `email_verified=true` (the operator's identity is confirmed out-of-band by whoever runs the deploy). Existing v1.3.0 deployments: `UPDATE users SET email_verified=true WHERE username='admin';`
- **A real but unverified mailbox completed the forced password change into a dead end**: the change now delivers the verification email (fire-and-forget) and the response says so, instead of a bare "sign in again". Pair it with the new `FULLA_BOOTSTRAP_ADMIN_EMAIL` variable: when a real admin mailbox and working SMTP delivery are both configured, the bootstrap admin is created unverified and the standard verification flow applies.
- **User-facing names de-branded from the internal codenames**: the `/health` `service` field, the WebAuthn relying-party display name (passkey dialog) and the email sender display name default now read `Fulla`; the GitHub API User-Agent is `fulla-server`.
- **The "Link GitHub Account" button was unreadable in dark theme**: it hardcoded light-theme colors that the dark theme's neutral remap turned into light-on-light; it now uses the themed primary button.
- **Developer setup scripts on a fresh Windows machine**: `setup_database.bat` / `full_test.bat` failed at "psql not found in PATH" (the PostgreSQL installer does not add its bin dir; the scripts now discover it from the installer default locations), and once connected, the missing-role case reported misleading guidance (over TCP, a missing role and a wrong password are indistinguishable by design — the fresh-install fix, `CREATE ROLE ... CREATEDB`, now leads the triage).
- **The arm64 docker image build failed on the conan cmake bootstrap**: the cmake recipe downloads its source from GitHub, which 403s the shared anonymous-IP pools of GitHub-hosted arm runners; the build now pins the platform cmake (`[platform_tool_requires]` + `--lockfile-partial`).

## [1.3.0] - 2026-09-14

### Changed

- **⚠️ Breaking (client identity) — the first-party OAuth2 clients are renamed**: `vue-client` → **`fulla-portal`** (user portal) and `admin-console` → **`fulla-admin-console`** (admin console). The old names described the UI framework instead of the product, and the admin console's client had never been declared in any shipped config. Deployments upgrading from ≤ 1.2.0 must rename the existing rows once so consents and tokens keep pointing at a live client (run before or right after starting the new version — the startup seeder fills in whatever is still missing):
>
> ```sql
> UPDATE oauth2_clients SET client_id = 'fulla-portal' WHERE client_id = 'vue-client';
> UPDATE oauth2_client_scopes SET client_id = 'fulla-portal' WHERE client_id = 'vue-client';
> UPDATE oauth2_clients SET client_id = 'fulla-admin-console' WHERE client_id = 'admin-console';
> UPDATE oauth2_client_scopes SET client_id = 'fulla-admin-console' WHERE client_id = 'admin-console';
> ```
>
> Frontend deployments compiled with `VITE_CLIENT_ID=vue-client` must rebuild with the new id (the Docker images ship `fulla-portal` by default).
- **⚠️ Breaking (environment variables) — `FULLA_VUE_CLIENT_SECRET` / `FULLA_VUE_REDIRECT_URI` renamed to `FULLA_PORTAL_CLIENT_SECRET` / `FULLA_PORTAL_REDIRECT_URI`**, with the old names still honored as deprecated aliases (both map to the same config paths, so an un-migrated `.env` keeps working). New: `FULLA_ADMIN_CONSOLE_REDIRECT_URI` registers the admin console's production redirect URI.

### Added

- **Startup seeding of config-declared OAuth2 clients (#204)**: production had no path from the plugin config's `clients` block to the database (the dev seed SQL is DEV-ONLY), so a freshly deployed server passed credential and email-verified checks at login and then failed code issuance with `3001 VALIDATION_INVALID_INPUT` — the client-existence guard, logging nothing at ERROR level; the admin console's client was missing from every config entirely. A startup seeder now inserts config-declared clients (both first-party clients ship declared in all configs) into `oauth2_clients` / `oauth2_client_scopes` idempotently (`ON CONFLICT DO NOTHING` — config seeds the initial state, admin-API edits stay authoritative across restarts; PUBLIC clients get a random unused secret hash, CONFIDENTIAL plaintext is salted-hashed per the F-002 rule). Production deployments no longer need any manual client SQL.

### Fixed

- **Registration no longer leaves users guessing about email verification**: the success screen used to flash "Account created successfully" for two seconds and auto-redirect to the login form — which rejects unverified accounts — while discarding the backend's "check your email" note. The page now stays put, names the address the verification email was sent to, and links to login explicitly.

## [1.2.0] - 2026-09-14

### Security

This release lands the P0 batch of the 2026-09 line-by-line backend security/correctness audit (46 findings, independently re-verified; the remaining hardening items continue in follow-up PRs).

- **One database migration ships with this release and applies automatically on startup**: V032 adds an `oauth2_codes.nonce` column (idempotent `ADD COLUMN IF NOT EXISTS`) — see the nonce fix below.
- **OIDC nonce was silently dropped (audit P0-1)**: controllers threaded the authorize-request `nonce` into code generation, but no repository wrote it and the column did not exist — `id_token.nonce` was always empty (OIDC Core §3.1.3.7), breaking replay detection for code-flow relying parties. The nonce is now persisted at code issuance and echoed in the exchanged ID token, round-tripped through both the Postgres and the Redis grant repositories.
- **Logout/revocation left refresh tokens alive (audit P0-2)**: the cascade inside `revokeAccessToken` matched the incoming access-token hash against the wrong column (the refresh tokens' own hash), so it never hit — access-token revocation and logout left the paired refresh token usable for up to 30 days. The cascade now joins on `access_token` and additionally kills the whole rotation family, so a rotated refresh token dies together with the (possibly stale) access token presented at logout.
- **Password reset revoked nothing for social/MFA sessions (audit P0-3)**: the reset flow revoked tokens by internal user id while login/MFA/social token rows are keyed by the public subject — the response claimed all sessions were revoked while every public-sub-keyed token stayed valid. Revocation is now dual-keyed (public_sub OR internal id, same shape as account deletion) and outstanding password-reset tokens for the user are consumed.
- **Authorization codes could be minted past the `/oauth2/authorize` boundary (audit P0-4)**: the login/consent/MFA/device paths generated codes without checking that the client exists, the redirect_uri is registered, and the scopes are within the client allowlist — an authenticated open redirect. A shared issuance guard now runs on all four paths; `code_challenge` format is validated per RFC 7636 §4.2; MFA verify maps guard failures to its frozen generic 401 contract (anti-enumeration).
- **Standalone-Redis grant storage dropped PKCE material (audit P0-5)**: the Redis-backed code store lost the code_verifier pair, nonce, and auth context, and skipped redirect_uri matching when the request side was empty; its semantics are now aligned with the Postgres store.
- **Static file serving no longer echoes credentials (audit P1-15)**: `GET /config.json` served the server's own configuration — including DB/Redis credentials in dev and prod layouts. `allow_all` is disabled and `file_types` narrowed to innocuous assets in all shipped configs.
- **Companion hardening (audit P1/P2)**: the exception handler no longer echoes arbitrary CORS origins with credentials (and emits `Vary: Origin`); bearer tokens in URL query parameters are rejected per RFC 9700; the login failure limiter keys on the TCP peer unless `auth.rate_limit_trust_forwarded_for` is explicitly enabled; failed logins burn one PBKDF2 pass to equalize timing across miss/locked/policy-rejection paths; CSPRNG failure no longer mints deterministic tokens; `mfa_token` carries the public subject instead of the internal id; RSA keys under 2048 bits are rejected; userinfo returns 401 instead of a fabricated 200 for an unresolvable subject; cross-client code exchange returns `invalid_grant`; refresh-token introspection no longer fabricates `iat`/`nbf`; an unrecognized `token_endpoint_auth_method` fails closed.

### Added

- **Verification email on self-registration + unauthenticated resend (#198)**: self-registered users previously could not obtain the verification email without first signing in — a deadlock whenever the next step requires a verified address. Registration now sends the email immediately, and a new rate-limited `POST /api/verify-email/resend-by-email` endpoint resends it given only the address; responses are generic to prevent address enumeration (the endpoint is disabled under memory storage).

### Changed

- **Prod config hardening**: `auth.rate_limit_trust_forwarded_for: true` (nginx fronts the prod layout and sets `X-Forwarded-For`); Hodor `sub_limits` now also covers `/oauth2/mfa/verify` and the new resend endpoint.
- **Dev seed scope drift**: the seeded portal client granted scopes via `is_default` (openid + profile) while advertising `openid profile email` — exposed by the new strict scope allowlist. The seed now grants the three advertised scopes explicitly; **existing dev databases need the seed re-applied (or the `email` scope row inserted)**.
- **Deploy templates**: the prod compose `migrate` service now builds the migration image locally instead of pulling a release image (which lagged brand-new migrations), `FULLA_BOOTSTRAP_ADMIN_PASSWORD` passes through to the migrate job, and `AUTO_MIGRATE=false` is the documented default in the env example (the stack runs the dedicated one-shot migrate job instead).

## [1.1.1] - 2026-09-10

### Changed

- **Two database migrations ship with this release and apply automatically on startup**: V030 backfills a generated username for accounts registered with a blank username (all such rows currently store NULL), and V031 lowercases every stored email to the canonical form (registration and login now canonicalize on both code paths — previously a mixed-case registrant could only sign in by typing their email with the exact original casing). **Upgrade note:** V031 aborts (and the server refuses to start) if the database contains two accounts whose emails differ only by case — such rows need manual dedup first; run `SELECT email, count(*) FROM users GROUP BY lower(email) HAVING count(*) > 1;` before upgrading if unsure.

### Fixed

- **Device approval crashed the entire server (browser-e2e audit A-2)**: `POST /oauth2/device/approve` moved its completion callback into both continuations of a single DB lookup; whichever lost the race invoked an empty `std::function` and aborted the event loop — killing the process on every approval miss (DoS-grade: any admin mistyping a device code took the server down). The callback plumbing is now cycle-free, DB faults are distinguished from unknown codes (`DB_CONNECTION_ERROR` vs `VALIDATION_DEVICE_CODE_INVALID`), and the previously untested admin leg gained integration coverage including the full approve→redeem closure.
- **`/health/ready` hung forever with Redis configured but unreachable (A-1)**: the Redis PING was queued with callbacks that never fire on connect failure and the dev config disabled command timeouts. Readiness now always answers — degraded 503 within ~2 s — via an in-controller guard, dev configs enable the native 2 s redis timeout, and the admin dashboard renders its stat cards independently of readiness instead of skeletonizing.
- **Anonymous OAuth authorize flows were dropped after login (U-3)**: an unauthenticated user bounced from `/oauth2/authorize` to the login page landed on the portal dashboard after signing in — the relying party never received its authorization code. The login page now rebuilds the authorize URL (PKCE/state/nonce preserved) for both the password and MFA branches.
- **The SPA callback page burned externally-initiated authorization codes (U-4)**: it redeemed every `?code=` it received even when the flow belonged to another application (always failing PKCE and consuming the one-time code). It now redeems only when the stashed verifier correlates with the callback `state`, and otherwise shows an "authorization complete — return to your application" notice.
- **Blank-username accounts could be deleted with zero confirmation typing (U-2)**: registrations leaving the username blank stored NULL, which the account center read back as an empty string — exactly matching an empty confirm input in the Danger Zone. Registration now generates a `user_<8 hex>` username (with a collision retry; **V030 backfills existing NULL rows**), and the frontend guard rejects an empty confirm input outright.
- **MFA-enabled users were locked out by a loopback redirect_uri mismatch reported as a bad password (U-6)**: the MFA verify leg strictly validates `redirect_uri`, and the seeded client registered only `127.0.0.1` while the portal default sends `localhost` — the rejection surfaced as "incorrect username or password". Both loopback spellings are now registered by the seed and dev configs (production configs unchanged).
- **Self-service password change left a zombie session (U-1)**: the server revoked every token but the SPA kept its optimistic authenticated state, bouncing the user off `/login` into a dashboard of 401s. The session is now dropped locally and the user lands on `/login` with a "sign in again" notice; the guest router guard restores the session before deciding.
- MFA setup renders the backend's `otpauth://` URI as a scannable QR code next to the manual key (U-5); passkey failures are classified instead of masquerading as network errors (M-3); security/login form labels are programmatically associated with their inputs (M-1); `run_server.bat` no longer false-negatives on forward-slash build paths (M-4).
- **⚠️ Breaking (admin API) — `GET /api/admin/oidc/keys` reports the live signing keystore (#110)**

- **⚠️ Breaking (admin API) — `GET /api/admin/oidc/keys` reports the live signing keystore (#110)**: the flat `kid`/`kty`/`alg`/`use`/`key_status` fields are replaced by a `keys[]` array (per-key `kid`/`kty`/`alg`/`use` plus `status`: `active` = signs new tokens, `published` = verification-only during a rotation grace window), `active_kid`, and `key_count`. External admin integrations should read the signing key material from `/.well-known/jwks.json` as before; this endpoint now summarizes rotation state.
- `POST /oauth2/end_session` (like GET) accepts `client_id` as the RP identification when `id_token_hint` is absent (#88): the `post_logout_redirect_uri` must still be registered for that client.
- Error messages now re-translate on locale switch in both frontends (#158): error state stores the normalized error code instead of the resolved string, and banners re-resolve the catalog message at render time through the injected reactive locale getter; text already on screen follows a subsequent language switch (previously it kept the locale it was triggered in).

### Added

- Signing-key rotation keystore (#110): `plugins.OAuth2Plugin.config.oidc.signing_keystore_dir` (`<kid>.pem` files + `active_kid` marker); JWKS publishes every loaded key, verification routes on the JWT `kid`, rotation is a documented three-restart procedure (see `docs/operate/configuration-guide.md` §9).
- Coverage ratchet gate (#105): CI fails when any library's line coverage drops more than 0.5pp below `tools/coverage/ratchet-baseline.json`; re-baselining is a deliberate reviewed PR edit.
- AOT i18n precompilation + bundle-size budget gate (#159): `@intlify/unplugin-vue-i18n` precompiles the UI catalogs and production builds bundle vue-i18n runtime-only (main chunk −118 KB user / −105 KB admin); `scripts/check-frontend-size.mjs` fails when total or entry-chunk JS exceeds the recorded baseline +10% (wired into `_frontend.yml`; the entry-chunk cap doubles as the compiler-back guard).
- Frontend Docker image build smoke (#160): PR CI builds both frontend images (admin image and the `frontend-runtime` stage) with `push: false`, path-filtered to `frontends/**` + `deploy/docker/**`, so image-build regressions fail the PR instead of surfacing at release time.

## [1.1.0] - 2026-09-01

### Security

- **⚠️ Breaking (security hardening) — legacy password hash rejected by default (#103)**: `auth.allow_legacy_hash` now defaults to **false** (a missing config key is also treated as false); unsalted SHA-256 hashes are rejected outright on every path, including old-password verification during a password change. Existing legacy-hash users should migrate via **email/admin-initiated password reset** (a reset writes a PBKDF2 hash, completing the migration) or by temporarily reopening the window (login transparently re-hashes the credential); note that **changing the password alone cannot self-migrate** (the old-password check runs through the retired branch as well). Policy rejections do not count toward account lockout. Dev seeds and all scripts now use PBKDF2 (same passwords); `bench_users.sql` moved to `benchmarks/fulla/seed` (no longer shipped in the production image).
- **⚠️ Breaking (security hardening) — real WebAuthn signature verification (#142)**: registration and authentication now perform genuine W3C WebAuthn Level 2 verification (ES256 only, fmt="none"; challenge binding with 300 s TTL and unconditional consumption; UV required; signCount clone detection). **V028 purges the existing credential table** (all pre-existing rows are unverified client-asserted material — users must re-register their passkeys); **`webauthn.rp_origins` is now a required config key** (the finish endpoints fail closed when it is absent); the old request-body contracts (`{credential_id, public_key}` registration / bare credential_id login) are rejected, closing the hole that allowed impersonation with nothing but a credential_id. New error codes `WEBAUTHN_INVALID_ATTESTATION` (3015) and `WEBAUTHN_CHALLENGE_MISMATCH` (3016).
- **⚠️ Breaking (security hardening) — social login response shape change (#70)**: `/api/{google,wechat}/login` now issues a first-party token pair instead of returning the provider profile (token rows store **public_sub** — this also fixes existing GitHub tokens 404ing across the /api/me family); the GitHub endpoint spec was corrected accordingly. All three providers now auto-create an account on first login (global switch `external_auth.auto_create_on_first_login`, default true; when disabled, an unlinked login returns 403 `AUTH_SOCIAL_ACCOUNT_NOT_LINKED` (5003)); issuance is recorded via the `SOCIAL_LOGIN_TOKEN_ISSUED` audit event (not a consent row).

### Fixed

- **Self-registration / admin-created user authorize→consent 500 (#143)**: both creation paths now write the (local, id) subject mapping (consent's getInternalUserId sole resolution path); a one-shot V027 backfill plus startup self-heal turns "every user has a local mapping" into a startup invariant.
- **WebAuthn hardening (#142 review round)**: crossOrigin=true assertions rejected (this RP does not support cross-origin ceremonies); the registration challenge store sweeps lazily (entries abandoned after begin no longer linger); signCount clone detection switched to an atomic compare-and-set (concurrent assertions with the same credential no longer both pass); `social_token_client_id` is checked for registration before issuance.
- **AdminBootstrapper first-boot admin creation now sets `salt`** (users.salt NOT NULL — the true-fresh-DB first-boot path previously always failed; latent defect exposed by a new test).
- **`setup-database` root-cause classification and self-heal**: precise fix commands per cause — unreachable / authentication failure (wrong password or missing role; anti-enumeration makes them indistinguishable) / database cannot be dropped (in use or not owner) / missing CREATEDB; on Linux/WSL CREATEDB is auto-granted via `sudo -u postgres psql` and retried; test scripts give explicit skip guidance when the staged config is missing.

### Added

- **Google/WeChat login loop closure (#70)**: service-layer four-state account creation/binding, `SocialCallbackPage` (/callback/google, /callback/wechat), Google button on the login page (gated by `VITE_GOOGLE_CLIENT_ID`).
- **WebAuthn support surface and ops docs (#142)**: rp_id/rp_origins configuration, the single-instance challenge-store limitation, the cookie contract (the authentication flow requires credentials:'include').
- Helm `secrets.bootstrapAdminPassword` pass-through (#103).

## [1.0.1] - 2026-08-30

### Security

- **License change: MIT -> AGPL-3.0**. Starting with this version the project
  is licensed under the GNU Affero General Public License v3.0; the v1.0.0
  release remains MIT. The core stays fully open source — individuals,
  study, self-hosting and internal use are unaffected. Vendors offering the
  software (modified or not) as a hosted service must release their
  modifications per AGPL-3.0 §13, or obtain a commercial license
  (open-core: enterprise features are distributed separately). A CLA is
  required for contributions so the project can keep dual-licensing.
- **consent endpoint authentication closure (F1)**: `POST /oauth2/consent` was previously completely unauthenticated (knowing a user_id was enough to approve or deny on the user's behalf). It now enforces four gates: an authenticated session, user_id bound to the session identity, a server-generated random one-time CSRF nonce (10-minute TTL), and redirect_uri registration validation on the deny branch (fixing an open redirect). The SPA ConsentPage sends back `consent_csrf`. New error codes `AUTH_SESSION_REQUIRED` (4007) and `VALIDATION_PASSWORD_TOO_SHORT` (3014).
- **bootstrap admin (#103)**: on first start, when no admin-role user exists, the server auto-creates `admin` (PBKDF2-SHA256; password from `FULLA_BOOTSTRAP_ADMIN_PASSWORD` or randomly generated and printed to the log once). The dev seed `admin/admin` remains dev-only.
- **password policy (#103)**: registration gains server-side minimum-length validation (`auth.min_password_length`, default 8; the previously hardcoded 8 on change/reset now flows through the same config); new error code `VALIDATION_PASSWORD_TOO_SHORT`.
- **legacy hash migration gate (#103)**: `auth.allow_legacy_hash` (default true during the migration window) controls the unsalted SHA-256 verification path; close it once migration is confirmed complete.

### Changed

- `POST /oauth2/consent` responses add 400/401/403 (openapi synced); deny returns 400 instead of 302 for an unregistered redirect_uri.
- `/api/register` password parameter adds minLength 8; the too-short error on change/reset switches from `VALIDATION_FORMAT_ERROR` to `VALIDATION_PASSWORD_TOO_SHORT`.
- Docs: README/deployment guide drop public credential examples; admin creation switches to the bootstrap flow.

### Documentation

- **Docs governance wrap-up (PR #114/#116, governance doc v4, [docs/documentation-governance.md](docs/documentation-governance.md))**: the user-facing docs tree restructured into seven audience zones (evaluate / integrate / deep dives / operate / contribute / benchmark / adr); 12 ADRs + three trust archives (compliance due diligence, rename impact, repository audit) checked in; fulla.dev launched as a Docusaurus bilingual site — **English primary** (`docs/` is the English canonical) + `/zh-CN` Chinese site (translation tree `website/i18n/zh-CN/`, same structure and URLs, navbar switch); three new deep dives (token lifecycle / session management / multi-tenancy); the site ships offline Chinese search and a dead-link gate. Docs change obligation: **dual-write in the same PR** (en/zh in sync, see CONTRIBUTING).

## [1.0.0] - 2026-08-26

> **Series reset note:** the project was **renamed from authforge to fulla**
> (Fulla is the keeper of Frigg's secret coffer in Norse mythology), and the
> version series **resets to 1.0.0** with this release — the rename is
> treated as a new product identity; SemVer constrains package identities,
> not the repository (the PyPI package `fulla-oauth2`, the
> `ghcr.io/voidvec/fulla-*` images, and the CMake package `fulla` are all
> new identities). Prior history is preserved in the authforge-era
> [1.0.0]–[1.4.1] entries below (git commit history fully retained).

### Rename & Branding

- **Repository-wide rename authforge → fulla**: C++ namespaces and public
  header paths (`#include <fulla/...>`), CMake packages and targets
  (`fulla::*`), binaries (`fulla-server` / `fulla-tests`), the Go module
  path, the Helm chart, and the benchmark facility; the api-diff baseline
  was regenerated for the new symbol surface (179 headers, ratified with
  `--force`, PR #94).
- **Environment variable prefix unified to `FULLA_*`** (previously
  `OAUTH2_*`, 903 occurrences; protocol class names such as `OAuth2Plugin`
  are unchanged).
- **Infrastructure naming normalized**: database/role `fulla_db` /
  `fulla_user`, container names `fulla-*`, Redis key prefix `fulla:cache:`,
  authforge-prefixed Prometheus metrics renamed to `fulla_*` (`oauth2_*`
  functional metric names unchanged) (upgrading invalidates the whole cache
  at once — expected one-time behavior).
- **Frontend branding**: Fulla Admin / Fulla, package names `fulla-admin` /
  `fulla-user`.
- **Repository governance professionalized (PR #93)**: AI-tool workspaces
  untracked, kiro design docs moved to `docs/history/design/kiro-specs/`,
  `.claude/` is the single authoritative rules source.

### Compatibility

- **C++ SDK consumers**: breaking (include paths, namespaces, and the CMake
  package name all changed); migration is essentially one sed pass (mapping
  table in `docs/adr/rename-impact-fulla.md` §3).
- **Existing JWTs / sessions / database schema**: fully compatible (the
  protocol surface carries no project name; table names and migrations are
  unchanged).
- The Python SDK package is renamed to `fulla-oauth2`; the old
  `authforge-oauth2` is discontinued.

## [1.4.1] - 2026-08-24

Security and bug-fix release (no new API surface): a batch of High-severity
security fixes + social-session fixes + cache-consistency hardening. All
changes are defensive tightening or fixes of existing behavior; no breaking
changes.

### Security Fixes

- **#78 [High] `/oauth2/end_session` no longer trusts an unsigned id_token_hint**: the hint must now pass `JwkManager::verifyJwt` (newly exported symmetric verification entry: strict RS256, kid matching, EVP_DigestVerify, iss/exp/sub policy) before it can influence the logout decision; verification failure / expiry / issuer mismatch / mismatch with the browser session subject → 400 `AUTH_INVALID_ID_TOKEN_HINT` (new ErrorCatalog 4006, Error Envelope), returned before any fan-out. Previously, knowing any user's public sub was enough to force-logout that user across all RPs. Note: under strict semantics, replaying an old id_token_hint after a restart (ephemeral keys) or a key rotation returns 400 — a legitimate RP should hold an unexpired token before logout (window bounded by the access TTL).
- **#79 [High] Redis cache-aside refill race**: write-path invalidation switched to a shared **delayed double delete** (immediate DEL + a second DEL 200 ms later on the event loop; `cache.invalidation_double_delete_delay_ms` configurable, clamped to [50, 2000]), closing the window where a stale row read on miss is refilled after the immediate DEL and pins a secret/role for a full TTL; the refill side keeps plain SET (NX adds nothing — rationale in design doc §5.4 addendum).
- **#54 [High] social login bypass for soft-deleted users**: the main fix landed in 89c96341 (four-state SocialLinkStatus, deleted_at filtering, locked rejection, full coverage of the MFA/self-service/consent chains); closed here together with test regressions.
- **#80 [Medium] failed invalidation DELs are observable**: every failed DEL attempt is counted into `authforge_cache_invalidation_failures_total{kind}` (IMetrics port) with WARN→retry→ERROR; soft-fail semantics unchanged.

### Bug Fixes

- **#69 GitHub social token hashing unified**: social-issued access/refresh tokens are now stored hashed (same treatment as token-endpoint tokens); social sessions recover from "401 on every request" to working (userinfo / introspect / refresh / revokeTokenFamily all pass). Existing plaintext tokens were already unusable and are simply invalidated (no migration).
- **#75 `/api/me/social` numeric-dispatch branch e2e coverage**: unblocked by #69; new social-token-driven link → list → unlink full-chain HTTP tests.
- **memory-storage `client_type` config key**: `MemoryClientRepository` read only `"type"` while all five configs wrote `"client_type"`, so in memory mode the vue-client configured as PUBLIC silently became CONFIDENTIAL and rejected token requests with an empty secret. The loader now prefers the canonical key (`"type"` kept as fallback).

### SDK / API Surface

- `JwkManager::verifyJwt` (newly exported method) and
  `authforge/storage/redis/DelayedDoubleDelete.h` (newly exported header)
  are both additive; the api-baseline was ratified. No breaking changes.
- `openapi.yaml`: `/oauth2/end_session` description and 400 response updated
  to the verification semantics (ErrorEnvelope schema reference); version
  synced to 1.4.1.

## [1.4.0] - 2026-08-24

Fourth formal release since v1.3.0; the main line is **performance
engineering** (PR #64 merge chain): non-code performance measures (bench-tier
PG instance tuning / pool 64 / cache-on / session TTL=30 bounded retention)
+ wave-1/2 read-cache code optimizations (validateClient cache-line
validation, user profile/roles read caching, token revocation+read merged
into a single EVAL round trip, userinfo reads piggybacking on MGET) +
V025/V026 schema optimizations + deployment default PG 15→17 + competitor
benchmark facility M0–M3 (Keycloak 26.7.1 / Ory Hydra v26.2.0 / Zitadel
v4.17.1 same-environment suites and four-product comparison). **2026-08-23
TTL=30 re-run across the four products: leading in all five comparison
scenarios** (S1 2.1x / S2 2.6x / S3 2.0x / S5 1.9x / S6 1.5x, see
`benchmarks/competitors/results/COMPARISON.md`).

### ⚠️ Breaking / Required reading before upgrading

- **Deployment default PostgreSQL 15 → 17** (`deploy/docker/docker-compose{,.prod,.debug}.yml`, Helm `values.yaml`): motivated by aligning with the benchmark environment (fairness D1: four products on the same PG version) and by client-side libpq 17.x alignment. **An existing 15 data volume cannot start on 17 directly** (a PG major release refuses to mount an old data directory; the database container would restart-loop). Before upgrading you must follow [docs/operate/postgresql-major-upgrade.md](docs/operate/postgresql-major-upgrade.md) for a dump/restore (or pg_upgrade). AuthForge's own benchmark difference between 15 and 17 is within the noise band — this upgrade is not about our own throughput; deployments in no hurry can pin the image tag back to `postgres:15-alpine` (the application is fully compatible with 15).
- **`AuditLogs` ORM model signature change** (V025 `audit_logs` partitioning): the primary key changed from the single `id` column to a composite `(id, timestamp)` key; the drogon-generated model's `getPrimaryKey()` returns `std::tuple<int64_t, int64_t>` (was `int64_t`), `primaryKeyName` becomes `std::vector<std::string>` (was `std::string`), and `setTimestampToNull()` is removed (`timestamp` is now NOT NULL). Zero in-repo callers are affected (api-diff ratified via `--force` and archived); this is only breaking for external code that compiles the `storage-postgres` model headers directly.

> **Version-number decision (explicitly recorded):** the "dependency major
> bump → MAJOR" row of versioning policy §2 targets compile/link-surface
> breaks; the PG17 change is a **deployment-default alignment** (the
> application is compatible with both 15 and 17, and the runbook provides a
> pin-back path), and the AuditLogs signature change has zero in-repo
> callers — neither constitutes an SDK source-level API break (api-diff
> v1.3.0 baseline: zero drift). Decided per the explicit trade-off spirit of
> policy §3 to proceed within a **MINOR** with prominent labeling
> (2026-08-24).

### Added

- **Competitor same-environment benchmark facility (M0–M3)**: parameterized shared facility + officially-recommended config suites for Keycloak / Ory Hydra / Zitadel (S1 discovery / S2 client_credentials / S3 introspect / S5 refresh / S6 userinfo ladder + GC-jitter long runs + cold start + RSS sampling), `run-comparison.sh` one-shot serial run of all four products + `gen-comparison.py` aggregation with no hand-filled numbers. Honest verdicts shipped with the data (S5 methodology artifact fixed, GC-jitter claim closed — same host noise for all four products, full-stack RSS measurement caveats).
- **wave-2 read-cache code optimizations**: `validateClient` validates the cache line directly (P0); user profile/roles Redis read caching (P1); token revocation flag + read value merged into a single EVAL round trip (P2); userinfo read piggyback memo on MGET (P4). A/B measured significant S3/S6 improvements (S6 comparison-table methodology: 18.1k→49.3k QPS).
- **Write-path cache invalidation hooks**: admin user/client write paths and the GitHub binding path invalidate the corresponding cache keys after DB commit (dual subject forms, commit-time alignment, `resetClientSecret` covered).
- **V025 `audit_logs` monthly RANGE partitioning + BRIN**: with a DEFAULT partition fallback and an `ensure_audit_partitions()` rolling maintenance function (idempotent, safe to replay across the whole db-reset chain).
- **V026 token-table redundant index cleanup**: DROP the three single-column token indexes duplicating the PK (INSERT index maintenance 8→6; review confirmed no query pattern depends on them).
- **opt-in LTO build presets**: `linux-release-lto` and friends + bench image preset pass-through (`AUTHFORGE_CMAKE_PRESET`); default presets unaffected.
- **Non-code performance measures landed (bench tier)**: PG instance tuning (-c flag overrides), PG/Redis pools 25→64 (pool-scan verdict), cache-on, `reuse_port=true`, session TTL 120→30 bounded-retention profile (session retention tax -54%, RSS halved), `auto_batch=true` same-day A/B verdict.
- **Four-product comparison re-run 2026-08-23 TTL=30**: the public tables migrated from stale session-methodology numbers to TTL=30 + production-image LTO methodology; Keycloak S6 pool-expiry structural defect fixed (`run-all.sh` recasts the user pool before S6).
- **README performance badge + "how to reproduce" section (P1 outreach item)**: bilingual badge links to COMPARISON.md as the single source of truth, five-scenario table + honest caveats (WSL2 lower bound, SDK/container methodology distinction, no GC-jitter claim), reproduction commands and methodology doc entry points.

### Changed

- **CI Linux matrix leg service containers PostgreSQL 15 → 17** (`_build-test.yml`): CI now covers the deployment-target major version (including V025/V026 DDL behavior on 17); `docs/contribute/ci-cd-guide.md` service table synced.

### Fixed

- Docs drift cleanup (issue #84): PG15 leftovers in the tech-stack table and deployment verification checklist, stale "install from source before first release" notes in the two SDK READMEs (PyPI/nested tags live since v1.3.0), and the wave-2 plan risk-table's "EVAL single key, no cross-slot" misnote (the implementation uses two keys — CROSSSLOT under Redis Cluster; hash-tag to the same slot or split before clustering).
- V025 partition boundaries anchored to UTC — creation/rolling functions no longer depend on the session time zone (047c4d8f).
- Pool-scan script restores swapped-out configs; overlay raises `max_connections` (23ccdc44).
- docker-stats collection bash 5.2 glob regression; same-session RSS filter methodology fix (6951be0d, 3ca37211).
- CI naming validator requires the `[Priority]` segment in test names (68b929fb).

## [1.3.0] - 2026-08-22

Third formal release since v1.2.0, 21 commits. Two main lines: **C1 client
SDKs** (PR #65: Python `authforge-oauth2` + Go — openapi-generated surface +
hand-written auth layers [client_credentials auto-refresh /
authorization_code+PKCE], `regen_clients.py` drift gate + `clients-sdk.yml`
CI + release wiring) and **B2 social account link/unlink** (PR #68:
self-service portal `GET/POST/DELETE /api/me/social/links[/{provider}]`
three endpoints + identity-layer `SocialLinkService` orchestration +
last-credential guard + user-portal Connected Accounts card; including two
review-fix rounds). Purely additive minor, no breaking changes.

### Added

- **clients**: `regen_clients.py` — SDK regeneration + drift-gate tool (pins generator versions, `--check`, pyproject↔cmake version-linkage validation)
- **clients**: Python client SDK (M1) — openapi-python-client generated surface + hand-written auth layer (client_credentials auto-refresh/401 retry, authorization_code+PKCE, introspect Basic)
- **clients**: Go client SDK (M2) — oapi-codegen generated surface + x/oauth2 clientcredentials (AuthStyleInHeader) + authcode/PKCE
- **identity**: `SocialLinkService` + `ISocialAccountRepository` link/unlink repository methods (listForUser excludes `provider='local'` seed rows; 27 unit tests)
- **self-service**: `/api/me/social/links` three endpoints (profile scope + `WITH_SOCIAL` conditional registration; numeric-dispatch user resolution makes GitHub social sessions work; 11 HTTP integration tests + 4 audit events)
- **openapi**: social link endpoints into the spec + SDK regeneration (SocialLinkEntry/List/Result schemas; oasdiff purely additive; v1.3.0 five-point version-source sync)
- **user-portal**: Connected Accounts card + GitHub link callback branch (`state=link` short-circuits before login + session recovery after the full-page round trip; 6 e2e)

### Fixed

- **clients**: Go I3 handles the pointer-typed Issuer in the generated discovery model
- **clients**: the closing path for m2m clients (PR review)
- **self-service**: link accepts only the JSON body's `code` (kept out of access logs); unlink response adds `subject`
- **identity**: `SocialLinkService` separates states for a missing repo dependency vs an illegal provider (assembly defect → 500-class, #74)
- **social-links**: independent review round W1–W4 + S1–S4 — link branch no longer falls through to login (no automatic account creation), Google/WeChat empty-subject guards, openapi disclosure that unlink does not revoke existing sessions, `linked_at` ISO-8601 (Safari-parseable), UNIQUE conflicts classified by constraint name (locale-independent)

### CI/Build

- `clients-sdk.yml` (new): PR path-filtered SDK drift gate + dual-language unit tests; `release.yml` adds the sdk-python job (PyPI publish double-gated on tag+secret — the first release needs a manually registered project and `PYPI_API_TOKEN` configured), and the github-release job pushes the Go nested tag `clients/go/v<version>` (subdirectory modules are invisible to the root tag)

### Test-infra

- `drogon_macro_bool_check.py`: static check for bare `||`/`&&` inside drogon `CHECK`/`REQUIRE` macros added to CI static-checks (#76, PR #77); testing guide gains the [MUST] assertion-style rules

## [1.2.0] - 2026-08-17

Second formal release since v1.1.0, 61 commits. Main lines: #43
resource-scope authorization model, user-management CRUD completion (A2,
PR #52), OIDC back-channel logout backend (B1, PR #50), OpenAPI spec
governance and breaking-change gate (A1/M0, PR #63), benchmark M2–M4
load-bearing validation (PR #48), and the #53–#60 user-management security
hardening batch (PR #62).

### ⚠️ Breaking (security hardening)

> These changes tighten previously lax (or wrong) behavior. Per the
> versioning policy ([§3 gray-zone trade-offs]
> (docs/contribute/versioning-and-release.md#3-the-security-hardening-gray-zone--an-explicit-trade-off-statement))
> they proceed within a MINOR, not a MAJOR. Downstreams relying on the old
> behavior must migrate accordingly.

- **`/api/admin/*` now requires the `admin` scope** (#43, F-010): admin-surface routes are gated by the declarative `(path,method)→scope` registry. Calls holding only the RBAC admin role but whose access token lacks the `admin` scope return 403 (RFC 6750 `insufficient_scope`). Migration: admin-surface clients request the `admin` scope in the token request.
- **Soft-delete contract enforced across the whole chain** (#54): soft-deleted users can no longer obtain new tokens or sessions via social login, MFA login completion, self-service, or any other path.
- **`backchannel_logout_uri` validation tightened** (#57): https enforced; the notifier is crash-safe (transport failures are logged as errors rather than aborting the logout).
- **Dead OpenAPI endpoints removed** (A1/M0): `/api/orgs*`, `/oauth2/device/verify`, and the old `/oauth2/mfa/*` paths removed from the spec — these endpoints no longer existed server-side (calls had been 404ing all along); the spec merely returns to the truth. With the oasdiff breaking-change gate in place, future HTTP-surface breaks require a MAJOR or an explicit exemption in `tools/openapi-governance/oasdiff-breaking-ignore.md`.

### Added

- **#43 resource-scope authorization model**: declarative `(path,method)→required_scopes` registry (`ResourceScopeRegistry`, 42 scope-gated routes) + scope inheritance (`impliedBy`, e.g. `admin` implies `roles:read/write`) + DB-driven admin role resolution + the `/api/admin/scopes/resources` discovery endpoint. Includes the V023 migration.
- **User-management CRUD completion** (A2, PR #52): `GET /api/admin/users` pagination (page/per_page) and filtering (q/role/locked); `createUser` (username vs email UNIQUE conflict distinction → 409; role persistence result reporting roles_assigned / roles_failed); `updateUser` extended (org_id supports integer assignment and null clearing); `deleteUser` soft delete (V024 `deleted_at` migration, revokes existing tokens on delete and reports `tokens_revoked`; last-active-admin protection → 409).
- **OIDC back-channel logout backend** (B1, PR #50): logout_token JWT builder + notifier wired into the logout flow (both `/oauth2/logout` and `end_session` trigger notification, #55); admin API and admin UI form configure `backchannel_logout_uri`; discovery advertises `backchannel_logout_supported`; validator unit tests D1–D6 + admin/discovery endpoint tests.
- **OpenAPI spec governance M0** (A1, PR #63): three-layer endpoint reconciliation (routes 82 = docs 80 = yaml 78, modulo a two-entry exception list); P0 schemas completed from controller-verified contracts (token/introspect/revoke/login form and JSON request bodies, RFC 6749 and application dual error shapes, discovery/JWKS full fields); `info.version` linked to `cmake/Version.cmake` (1.2.0). CI gains the three-layer consistency gate (`tools/openapi-governance/check_spec_governance.py`) + the oasdiff breaking-change gate (PR vs master, v1.29.1 pinned). Acceptance: the generated Python client actually calls token / introspect / discovery, all passing (client-SDK work unblocked).
- **benchmark M2–M4** (PR #48): S3–S6 scenarios (introspect / revoke / userinfo / discovery stateless endpoints); `config.bench.json` centralized config; 40 result JSONs + SUMMARY.md load-bearing verdicts — SDK-in-memory methodology measured **2.5 MB peak WS** (far better than the 50–120 MB claims), cold start observed at ~4 s, P99 1–4 ms at low concurrency, discovery ~86k QPS @ 8 vCPU.
- Endpoint tests (59 OAuth2 + 52 Admin) integrated into ctest and the platform CI gate.

### Fixed

- **#53–#60 user-management hardening batch** (PR #62): admin-surface input validation, error-code semantics, and concurrency behavior fixes; #59 frontend fix sending JSON null to clear org_id.
- Social-login default role grant was never actually persisted (role_id unset) — PR #62 review fix.
- `createUser`/`updateUser` UNIQUE conflicts return 409 instead of 500 (PR #52).
- benchmark: container resolution switched to `docker ps` (compose ps output drift); PR #48 review fixes (config swap detection, observer timing); in-memory verdict methodology fix (wrong metric, not a miss).
- Test infra: endpoint wrapper `pkill -f` self-kill bug, ctest pipe-inheritance hang, exit 77 skip when the server is unavailable, CI psql fallback grabbing an arbitrary postgres container.

### Changed

- The `IOAuthHttpClient` family is freed from `WITH_SOCIAL` conditional compilation (core paths such as backchannel logout need the HTTP client, decoupled from the social-login compile switch).
- refactor-baseline endpoint-signature baseline regenerated (78 lines, converging master's standing drift).

### Documentation & CI

- Productization-evolution docs synced (A2/B1/A1 delivery status, benchmark verdicts, issues #53–60 design and implementation plans); the openapi-update skill's four mirrors updated to the governance-gate workflow; CI adds the openapi-governance workflow. api-diff baseline re-ratified per SOP for #43 internal-engine and ORM regeneration drift.

## [1.1.0] - 2026-08-12

First formal release since v1.0.0. Spans 842 commits, including complete
OIDC Core support, OAuth/OIDC compliance-audit fixes (all 31 findings
remediated), the Redis cache layer, WebAuthn/Passkey, the admin console,
and the SDK library-layer restructuring.

### ⚠️ Breaking (security hardening)

> The following changes tighten previously lax (and mostly spec-violating)
> behavior. Per the versioning policy
> ([§3](docs/contribute/versioning-and-release.md#3-the-security-hardening-gray-zone--an-explicit-trade-off-statement))
> they proceed within a MINOR, not a MAJOR. Downstreams relying on the old
> lax behavior must migrate accordingly.

- **PKCE enforced for PUBLIC clients** (RFC 9700 §2.1.1): `require_pkce_for_public` defaults to `true` (set explicitly in `config.json` / `config.dev.json` / `config.ci.json` / `config.prod.json`). Migration: PUBLIC clients must send `code_challenge` / `code_verifier`.
- **redirect_uri forced to https** (RFC 8252 §7.3): exemptions are only the `http://127.0.0.1` and `http://[::1]` loopback IP literals (any port; `localhost` is **not** exempt). New config switch `auth.allow_http_redirect_uri` (on for dev / off for prod). Migration: change `localhost` redirect_uris in seeds/tests to `127.0.0.1`.
- **refresh_token grant enforces client authentication** (RFC 6749 §3.2.1/§6): a CONFIDENTIAL client with a missing or wrong `client_secret` gets 401 `invalid_client` (with `WWW-Authenticate: Basic`). Migration: CONFIDENTIAL clients must include client credentials in refresh requests.
- **token_endpoint_auth_method persisted and enforced**: the column added to `oauth2_clients`. token/introspect/revoke enforce the declared method (`client_secret_basic` accepts only the Basic header / `client_secret_post` only the body / `none` rejects any secret). NULL keeps the old lenient Basic→body fallback. Migration: assigning explicitly via the admin surface is recommended.
- **userinfo requires the openid scope**: an access token whose scope lacks openid returns 403 + `WWW-Authenticate: Bearer error="insufficient_scope"`; M2M tokens (subject `client:*`) are rejected outright.
- **Minimum-path required-scope enforcement**: `/oauth2/userinfo`→`openid`, `/api/me` and `/api/me/*`→`profile`, `/api/admin/*`→`admin` scope.
- **The standalone Redis storage mode is formally deprecated**: LOG_ERROR at startup makes it explicit; in that mode the refresh_token grant returns `unsupported_grant_type`. The target architecture is Postgres storage + Redis cache. See `docs/operate/configuration-guide.md` §3.
- **Internal rate limiting**: `/oauth2/token`, `/oauth2/introspect`, `/oauth2/revoke`, and device_code polling share a sliding-window limiter (default 30 failures/60 s, configurable via `custom_config["auth"]["rate_limit"]`); over the threshold → 429 + `Retry-After`. Failures only; successes reset the window.
- **SDK namespace restructuring**: `oauth2::*` → `authforge::drogon::*`, `common::*` → `authforge::common::*`. Flat `#include <oauth2/Foo.h>` paths are no longer valid; use semantic subdirectory paths (e.g. `<authforge/drogon/plugin/OAuth2Plugin.h>`). SDK consumers must update include paths and namespace qualifiers.

### Added

#### OAuth2 / OIDC protocol

- **OpenID Connect Core**: `id_token` issuance (HS256/RS256), `/.well-known/openid-configuration` discovery, the JWKS endpoint, `userinfo`, and full `prompt` / `max_age` / `auth_time` / `acr` / `amr` support.
- **RP-Initiated Logout** (OIDC): `/oauth2/end_session` (GET+POST), validating `id_token_hint` and `post_logout_redirect_uri`, echoing `state`.
- **Backchannel Logout** (OIDC): `backchannel_logout` support.
- **Device Authorization Grant** (RFC 8628): `/oauth2/device_authorization` endpoint, authentication branching by client_type; too-fast polling returns `slow_down` (interval increases by 5 s and is persisted).
- **Dynamic Client Registration** (RFC 7591): via `/api/admin/clients/*` (admin-only).
- **Client Credentials Grant** (M2M): machine-to-machine token issuance.
- **Token Introspection** (RFC 7662): `/oauth2/introspect`.
- **Token Revocation** (RFC 7009): `/oauth2/revoke`, including refresh-token revocation.
- **Authorization Server Metadata** (RFC 8414): `/.well-known/oauth-authorization-server`.

#### Identity & security features

- **Password hashing upgrade**: PBKDF2-SHA256 (replacing the old SHA-256).
- **Subject UUID**: `public_sub` replaces the auto-increment ID as the external subject.
- **Refresh token reuse detection**: family cascade invalidation (a stolen token reused → the whole family invalidated).
- **Authorization-code atomic consumption** + transactional token-pair persistence.
- **MFA / TOTP** (RFC 6238) and **WebAuthn / Passkey** support.
- **Account lockout**: progressive backoff.
- **Email verification** + **password reset** flows.
- **Structured audit logs** (`audit_logs` table + AuditService).
- **Multi-tenant foundation** (organizations).
- **SMTP mail service** (163 / Gmail / SendGrid generic).
- **Social login**: GitHub, Google.

#### Infrastructure

- **Redis L2 cache**: write-through decorators for client lookup and token caching (Postgres storage + Redis cache architecture), with admin-mutation invalidation.
- **SchemaManager**: numbered automatic migrations (`V0NN_*.sql`, 22 of them), single-transaction execution.
- **Multi-platform CI/CD**: Linux (Ubuntu 22.04), Windows (MSVC 2022), macOS (ARM64).
- **Tag-driven release pipeline**: SDK tarballs + multi-architecture images (amd64/arm64) + cosign keyless signing + SPDX SBOM + git-cliff release notes.
- **API surface guard**: the `api-diff` tool enforces SemVer for SDK public headers in CI (breaking requires a major).
- **arch-guard**: domain-layer boundary checks (no drogon headers included, etc.).
- **Helm chart** + production Compose hardening + versioned migration runner.
- **HTTP performance benchmark facility**.

#### Frontend

- **Production-grade SPA**: AuthForge user frontend (Vue), with PKCE, token lifecycle, the consent page, and email-first login/registration.
- **Admin console**: full management pages for clients/users/scopes/tokens/audit, with the OIDC signing-key view.
- **Design system rework**: a unified UI design language.

#### SDK library restructuring

- Layered library structure: `libs/common` (domain shared kernel), `libs/oauth2`, `libs/identity`, `libs/storage-{postgres,redis,memory}`, `libs/drogon` (adapter).
- Domain services decoupled from Drogon via ports (`ICryptoProvider` / `IUuidGenerator` / `IClock` / `ILogger` / `IAuditSink`), consumable outside a Drogon host.
- SDK packaging: `find_package(authforge-*)` source integration + install-consumption smoke test.

### Fixed

#### OAuth/OIDC compliance audit (31 findings, all remediated)

- **F-002**: the `client_secret` hashing write path unified to salted lowercase SHA-256, matching the verification path (the write path had used unsalted uppercase SHA-256, so clients created via dynamic registration/the admin surface could never authenticate).
- **F-004**: the Redis backend's `client_secret` comparison switched to constant-time; all three backends unified on `constantTimeMemcmp`; removed the LOG_DEBUG that leaked comparison results.
- **F-016**: issuer consistency fixed — access tokens now embed the configured issuer at issuance (previously never written); the three backends' hardcoded `https://oauth.example.com` removed; introspect `iss` and discovery `issuer` byte-identical (OIDC Discovery §3).
- **F-007**: authorization-endpoint errors split per RFC 6749 §4.1.2.1 — unknown client_id / invalid redirect_uri return 4xx directly; other errors 302-redirect with state echoed.
- **F-006**: resource endpoints send the RFC 6750 §3 `WWW-Authenticate: Bearer ... error="invalid_token"` challenge on 401.
- **F-008/F-009/F-013**: the token endpoint's validation gate emits the RFC 6749 §5.2 `error: invalid_request` envelope; redirect_uri strictly matched at authorization_code redemption; the authorize end validates `code_challenge_method ∈ {plain, S256}`.
- **F-019/F-020**: token/introspect/revoke success responses add `Cache-Control: no-store` (RFC 6749 §5.1 / RFC 7009 §2.2.1); terminal-authorize redirects urlEncode `state`/`code`.
- **Full audit report**: see
  `docs/adr/oauth-oidc-compliance-audit.md`.

#### Other fixes

- **Linux teardown crash**: `OAuth2CleanupService`'s destructor accessed a destroyed event loop → added a `stopped_` flag preventing repeated cleanup; clean exit without `std::_Exit(0)`.
- **refresh-token revoke was a no-op** (C3): the revoke path compared the token without hashing it, making RFC 7009 §2.1 revocation ineffective — fixed to hash before comparing.
- **SchemaManager single transaction**: the full migration pass executes inside a single transaction (#46).
- **keepalive logout revoke** (C5): keep-alive sessions correctly trigger token revocation on logout.
- **OpenAPI docs**: multiple fixes including the security field shape and PKCE/MFA/revoke parameter registration.
- **MSVC `/WX`**: resolved the `sharedCb` variable shadowing (C4458) that broke Windows CI.

### Changed

- **Drogon**: v1.9.10 → v1.9.13. `drogon_ctl`-generated ORM validation code switched to `std::wstring_convert<std::codecvt_utf8_utf16<...>>` (`orm_compat.h` handles the C++20 deprecation).
- **Dependency management**: introduced Conan (`conanfile.py` + `conan.lock`) for C++ dependency management.
- **Rate limiting**: migrated to the Drogon Hodor plugin (token bucket), removing the Redis dependency.
- **Token endpoint error responses**: unified to the RFC 6749 §5.2 OAuth2 error envelope (previously the application-internal envelope).
- **DB schema**: 14 new migrations (V009–V022), including refresh_token_family, mfa_support, account_lockout, device_codes, backchannel_logout, token_partitioning_prep, multi_tenant, webauthn, etc.

### Security

- OAuth/OIDC compliance audit: all 31 findings remediated (3 batches).
- Security hardening: SQL injection / XSS / command injection protection, CORS / CSP / HSTS headers, token revocation, account lockout.
- Constant-time `client_secret` comparison across all three storage backends.

---

## [1.0.0] - 2026-01-29

First formal release. OAuth2.0 Authorization Code Grant, access/refresh
tokens, client management, user authentication, the Drogon plugin
architecture, a Vue frontend, PostgreSQL/Redis persistence, RBAC, audit
logs, and WeChat login.

### Added

- OAuth2.0 Authorization Code Grant flow; access token and refresh token support.
- Client registration and management; user authentication (username/password).
- Drogon plugin architecture; controller-based HTTP endpoints; filter middleware; JSON configuration.
- PostgreSQL persistence (ORM migrations) and Redis persistence; synchronous writes; SHA-256 hashing.
- Atomic consumption operations; client secret hash verification; PostgreSQL transaction support.
- User account system; ORM migrations; UUID salt support.
- Vue.js SPA frontend; OAuth2 login flow; protected API access; user profile display.
- WeChat Open Platform API with QR-code login.
- RBAC permission-system foundation; Prometheus metrics; structured audit logs.
- Unit tests, integration tests (Redis/PostgreSQL), E2E integration tests, direct controller tests.

### Security

- Basic authentication (username/password); client secret hashing (SHA-256); CORS configuration.
- SQL injection protection; input validation and sanitization.

---

[1.0.1]: https://github.com/voidvec/fulla/compare/v1.0.0...v1.0.1
[Unreleased]: https://github.com/voidvec/fulla/compare/v1.6.0...HEAD
[1.1.0]: https://github.com/voidvec/fulla/compare/v1.0.1...v1.1.0
[1.1.1]: https://github.com/voidvec/fulla/compare/v1.1.0...v1.1.1
[1.2.0]: https://github.com/voidvec/fulla/compare/v1.1.1...v1.2.0
[1.3.0]: https://github.com/voidvec/fulla/compare/v1.2.0...v1.3.0
[1.3.1]: https://github.com/voidvec/fulla/compare/v1.3.0...v1.3.1
[1.3.2]: https://github.com/voidvec/fulla/compare/v1.3.1...v1.3.2
[1.4.0]: https://github.com/voidvec/fulla/compare/v1.3.2...v1.4.0
[1.5.0]: https://github.com/voidvec/fulla/compare/v1.4.0...v1.5.0
[1.6.0]: https://github.com/voidvec/fulla/compare/v1.5.0...v1.6.0
[1.0.0]: https://github.com/voidvec/fulla/releases/tag/v1.0.0
