# Fulla — High-Performance Open-Source IAM Core (C++20)

[中文文档](README.zh-CN.md)

![CI](https://github.com/voidvec/fulla/actions/workflows/ci.yml/badge.svg)
![Security](https://github.com/voidvec/fulla/actions/workflows/security.yml/badge.svg)
[![Release](https://img.shields.io/github/v/release/voidvec/fulla)](https://github.com/voidvec/fulla/releases/latest)
[![PyPI](https://img.shields.io/pypi/v/fulla-oauth2.svg)](https://pypi.org/project/fulla-oauth2/)
[![Go Reference](https://pkg.go.dev/badge/github.com/voidvec/fulla/clients/go/v2.svg)](https://pkg.go.dev/github.com/voidvec/fulla/clients/go/v2)
[![npm](https://img.shields.io/npm/v/@fulla/client.svg)](https://www.npmjs.com/package/@fulla/client)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)
![Conan](https://img.shields.io/badge/Conan-2.x-6699CB.svg)
![License](https://img.shields.io/badge/license-AGPL_v3-blue.svg)
[![Benchmark](https://img.shields.io/badge/benchmark-5%2F5%20scenarios%20lead-brightgreen)](benchmarks/competitors/results/COMPARISON.md)

Fulla is a high-performance **open-source identity & access management (IAM) core** built in
C++20: a production-grade OAuth2.0/OIDC authorization server (RFC 6749/7662/7009/8414) with
full support for user authentication, MFA, WebAuthn, RBAC and multi-tenancy — usable as a
**ready-to-run product** (Docker/Helm) or as an **embeddable C++ SDK**
(`find_package(fulla-*)`). Includes admin console, user-facing frontend, and a comprehensive
test suite.

> **Live Demo:**
> - **Admin Console (Interactive Preview, no login required):** [admin.fulla.dev/admin/?demo=1](https://admin.fulla.dev/admin/?demo=1)
> - **User Portal (Live Instance, invite-only registration):** [app.fulla.dev](https://app.fulla.dev) — [request an invite code](https://github.com/voidvec/fulla/discussions)
> - **60s Product Walkthrough Video:** [Watch on fulla.dev/#demo](https://fulla.dev/#demo) ([direct MP4](https://fulla.dev/media/fulla-demo.mp4))
>
> [![Fulla 60s Product Walkthrough](website/static/media/fulla-demo-poster.png)](https://fulla.dev/#demo)
>
> **Roadmap — open core:** the open-source core is the base for optional commercial
> enhancement modules (enterprise integration & support offerings, planned). Everything
> needed to run a complete IAM is and stays open source under AGPL-3.0 — see
> [Commercial Licensing](https://fulla.dev/commercial) for the enterprise roadmap and
> our open-core commitments.

---

## Capability Map

What the product does, by domain. Deep-dive links go to the guides under `docs/`.

| Domain | Capabilities | Deep dive |
|--------|--------------|-----------|
| **Authentication** | Login/registration (optional invite-only), email verification, password reset, TOTP MFA (AES-256-GCM at rest, HA replay guard), WebAuthn (FIDO2), GitHub/Google/WeChat + generic OIDC-in federation (PKCE/nonce/JWKS), progressive account lockout | [Security Architecture](docs/architecture/security-architecture.md) · [Social & Upstream Login](docs/domains/social-login.md) |
| **Authorization (OAuth2/OIDC)** | Auth-code + PKCE, client-credentials, refresh rotation + `offline_access_policy`, device flow, PAR (RFC 9126), `private_key_jwt` (RFC 7523), Resource Indicators (RFC 8707), Token Exchange (RFC 8693), dynamic client registration, consent, introspection, revocation, OIDC discovery/JWKS/UserInfo (GET/POST), end-session + back-channel logout | [Architecture Overview](docs/architecture/architecture-overview.md) · [OIDC Guide](docs/domains/oidc-guide.md) |
| **Access control** | RBAC (built-in admin/user + custom roles), granular scopes, DB-driven resource-scope registry, triple check (client restriction + role + consent), SCIM 2.0 user/group provisioning | [RBAC Guide](docs/domains/rbac-guide.md) · [SCIM 2.0](docs/domains/scim.md) |
| **Token lifecycle** | Issuance, TTL-bounded retention, family-based refresh rotation, revocation by token/client/user, cache-aside with delayed double-delete invalidation, JWK hot rotation (keystore + Vault KV v2) | [Token Lifecycle](docs/domains/token-lifecycle.md) · [Token Refresh & Revocation](docs/domains/token-refresh-and-revocation.md) |
| **Multi-tenancy** | Organizations, org-scoped clients and users, organization consents + consent-request workflow, owner succession, `org_ctx` claims, tenant-aware administration | [Multi-Tenancy](docs/domains/multi-tenancy.md) |
| **Observability & Audit** | Prometheus bounded metrics, OpenTelemetry OTLP tracing, structured JSON logging, tamper-evident audit hash chain + CSV/JSONL export + RS256 checkpoints, audit webhooks, health probes (live/ready) | [Observability](docs/operate/observability.md) · [Webhooks](docs/domains/webhooks.md) |
| **Operations** | Docker Compose (`prod` / `ha`) & Helm deploys, HA backup/restore runbook, cosign-signed multi-arch images, SBOMs, config-file + env-driven configuration | [Production Deployment](docs/operate/deployment.md) · [HA, Backup & Restore](docs/operate/ha-backup-restore.md) |
| **Session & Privacy** | Server-side SSO sessions with active session governance (`/api/me/sessions`), GDPR Art. 20 self-service data export (`/api/me/export`), CSV bulk user import | [Session Management](docs/domains/session-management.md) |

## Module Map

The 8 CMake packages behind the [SDK layering](#sdk-layering) diagram — what each owns
and where its public headers live (`libs/<name>/include/fulla/…`):

| Package | Owns | Notes |
|---------|------|-------|
| `fulla::common` | Shared kernel: value objects, Result, error catalog, ports (clock, crypto, metrics, email, audit) | Zero Drogon dependency |
| `fulla::oauth2` | OAuth2/OIDC engine: grant flows, token service, PKCE, JWK manager, scope decision engine | Protocol core, storage-agnostic |
| `fulla::identity` | Authentication domain: users, sessions, MFA, WebAuthn, social accounts, role provider | Required by the current product build |
| `fulla::drogon` | Drogon adapters: HTTP controllers, filters, views, OAuth2 plugin, admin services | What a server host links |
| `fulla::storage::memory` | In-memory repositories (tests, embedded single-process use) | Zero external deps |
| `fulla::storage::postgres` | PostgreSQL repositories + Drogon ORM models, schema manager | PostgreSQL 14+ |
| `fulla::storage::redis` | Redis cache-aside layer with delayed double-delete invalidation | Wraps any repository tier |
| `fulla::storage` concepts | `IClientRepository` / `IGrantRepository` / `ITokenRepository` / `IConsentRepository` contracts | Verified cross-tier by the contract test suite |

Conan/CMake options (`with_social` / `with_webauthn`) remove the corresponding services and controllers. Dependency limitations are documented below.

---

## Architecture

```
fulla/
├── apps/server/        # Authorization server backend (Drogon C++ framework)
├── libs/               # SDK library packages (fulla::common/oauth2/identity/storage-*/drogon)
├── frontends/admin/    # Admin console frontend (Vue 3 + TailwindCSS)
├── frontends/user/     # User-facing frontend (Vue 3 + Pinia + TailwindCSS)
├── clients/            # Generated + auth-wrapped SDKs (Python, Go, TypeScript)
├── examples/           # SDK consumer examples (find_package smoke hosts)
├── deploy/             # Docker Compose (dev/prod/ha), Helm chart, nginx, Grafana/Prometheus
├── tests/              # Backend test suite (unit / integration / contract)
├── scripts/            # Build, test, and operations scripts (backup, audit-chain verify)
├── website/            # Docusaurus documentation site (fulla.dev, EN + zh-CN)
└── docs/               # Project documentation (EN canonical)
```

### SDK Layering

The backend is split into 8 CMake packages with an enforced dependency direction (Domain layer never depends on Drogon; verified by `tools/arch-guard` in CI). Arrows read "depends on":

```mermaid
graph TD
    server["fulla-server<br/>(apps/server)"] --> drogon
    drogon["fulla::drogon<br/>plugin · controllers · filters · views"] --> oauth2
    drogon --> identity
    drogon --> memory
    drogon --> redis
    drogon --> postgres
    memory["fulla::storage::memory"] --> oauth2
    redis["fulla::storage::redis"] --> oauth2
    postgres["fulla::storage::postgres<br/>(ORM models)"] --> identity
    oauth2["fulla::oauth2<br/>OAuth2/OIDC engine"] --> common
    identity["fulla::identity<br/>auth · MFA · WebAuthn · RBAC"] --> common
    common["fulla::common<br/>shared kernel · ports"]
```

Conan/CMake options `with_social` / `with_webauthn` disable their corresponding compiled surfaces. Identity must remain enabled; `with_identity=False` is unsupported. Disabling WebAuthn removes libcbor from the dependency graph, crypto/test compilation and exported SDK dependency closure; see the [SDK runtime contract and validation matrix](docs/sdk/sdk-runtime-contract.md#5-dependency-declarations).

### Tech Stack

| Layer | Technology |
|-------|------------|
| Backend Framework | Drogon (C++20) |
| Database | PostgreSQL 14+ |
| Cache | Redis 7+ |
| Admin Console | Vue 3 + Vite + Pinia + TailwindCSS |
| User Frontend | Vue 3 + Vite |
| Testing | CTest (C++) + Playwright (E2E) + PowerShell (API) |
| Monitoring | Prometheus + Audit Logging |
| Deployment | Docker Compose / Nginx |

---

## Features

### OAuth2/OIDC Core Protocols

| Feature | Standard | Endpoint |
|---------|----------|----------|
| Authorization Code + PKCE | RFC 6749 / RFC 7636 | `/oauth2/authorize`, `/oauth2/login`, `/oauth2/token` |
| Client Credentials | RFC 6749 | `/oauth2/token` (grant_type=client_credentials) |
| Token Refresh | RFC 6749 | `/oauth2/token` (grant_type=refresh_token) |
| Token Introspection | RFC 7662 | `/oauth2/introspect` |
| Token Revocation | RFC 7009 | `/oauth2/revoke` |
| OIDC Discovery | RFC 8414 | `/.well-known/openid-configuration` |
| JWKS | RFC 7517 | `/.well-known/jwks.json` |
| UserInfo | OIDC Core | `/oauth2/userinfo` |
| User Consent | OAuth2 | `/oauth2/consent` |
| Device Authorization | RFC 8628 | `/oauth2/device_authorization` |
| Dynamic Client Registration | RFC 7591 | `/oauth2/register` |

### User Authentication & Security

| Feature | Endpoint |
|---------|----------|
| User Registration | `POST /api/register` |
| Password Reset | `/api/password-reset/request`, `/api/password-reset/confirm` |
| Email Verification | `/api/verify-email`, `/api/verify-email/resend` |
| MFA (TOTP) | `/api/me/mfa/setup`, `/api/me/mfa/verify`, `/api/me/mfa/disable` |
| WebAuthn (FIDO2) | `/api/me/webauthn/register/*`, `/oauth2/webauthn/authenticate/*` |
| Google Login | `/api/google/login` |
| WeChat Login | `/api/wechat/login` |
| Account Lockout | Progressive lockout (5/10/15/20 failed attempts) |

### User Self-Service

| Feature | Endpoint |
|---------|----------|
| Profile | `GET /api/me` |
| Change Password | `PUT /api/me/password` |
| Authorized Apps | `GET/DELETE /api/me/authorized-apps` |
| Account Deletion | `DELETE /api/me` |

### Admin Console (frontends/admin)

| Module | Features |
|--------|----------|
| Dashboard | User count, app count, active tokens, failed login stats |
| App Management | Client CRUD, secret rotation, scope assignment, grant type config |
| User Management | User list/details, role assignment, disable/enable, lock status |
| Role Management | Role CRUD (protects built-in roles: admin/user) |
| Scope Management | Scope CRUD (protects built-in scopes: openid/profile/email/admin) |
| Token Management | Token listing, revocation by client/user, individual revocation |
| Organization Management | Multi-tenant organization create/list/get + ownership transfer |
| Audit Log | Paginated view, filter by event type/result |
| OIDC Keys | Signing key information |
| System Settings | Health monitoring |

### RBAC Permission System

- Role-based access control (admin / user / custom roles)
- URL pattern matching for permission checks (`/api/admin/.*` requires admin role)
- Triple-scope permission control (Client restriction + Role validation + Consent check)

### Observability

- Prometheus metrics export (`/metrics`)
- Structured audit logging (login, token issuance/revocation, password changes, etc.)
- Health check endpoints (`/health`, `/health/live`, `/health/ready`)

---

## Performance

Same-environment comparison against Keycloak 26.7.1, Ory Hydra v26.2.0, and Zitadel v4.17.1
(single idle host, serial same-session runs, each product on its officially recommended config,
identical PostgreSQL 17 backend, identical wrk staircase 2→128). Fulla runs its documented
bench profile (pool 64/64, cache on, `auto_batch`, `reuse_port`, opt-in LTO build, TTL=30
retention-bounded sessions). **All five comparison scenarios lead** (2026-08-23 refresh,
[full report + methodology](benchmarks/competitors/results/COMPARISON.md)):

| Scenario | Fulla | vs runner-up |
|---|---|---|
| discovery (`/.well-known/openid-configuration`) | 87,499 QPS | 2.1x Keycloak |
| client_credentials token issuance | 14,438 QPS | 2.6x Keycloak |
| token introspection | 22,458 QPS | 2.0x Ory Hydra |
| refresh_token rotation | 5,506 QPS | 1.9x Keycloak |
| userinfo | 49,302 QPS | 1.5x Keycloak |
| cold start (stack → first 200) | 1.26 s | 14.5x faster than Keycloak |

Honest qualifiers: measured on WSL2 8 vCPU / 16 GB (numbers are lower bounds, not bare-metal);
the "lightweight" story holds for the **embedded-SDK footprint (2.5 MB peak working set)**, not
the full container stack; per-segment P99 jitter is host-noise-dominated on this rig and is not
claimed as a differentiator (see the report's GC section).

### How to reproduce

```bash
# One command, four products, same-session serial (needs Docker + an idle host; ≈3 h end-to-end):
bash benchmarks/competitors/run-comparison.sh --fresh
# Regenerate the report from the committed result JSONs (no hand-typed numbers):
python3 benchmarks/reporting/gen-comparison.py
```

Methodology and fairness deviations (per-product config sources, what is and isn't aligned):
[competitor-benchmark-design.md](docs/benchmark/competitor-benchmark-design.md).
Fulla-side scenario details: [benchmarks/README.md](benchmarks/README.md).
Capacity/soak tooling and its measurement gates: [S07 protocol](docs/benchmark/capacity-evidence.md).

---

## Quick Start

### Path A — Docker Compose (recommended for evaluation)

```bash
docker compose -f deploy/docker/docker-compose.yml up -d --build
```

- User Frontend: `http://localhost:8080`
- Admin Console: `http://localhost:8081`
- Backend API: `http://localhost:5555`

> **Dev-only credentials (#112):** this compose file hardcodes weak passwords
> (DB `123456`, Redis `redis_secret_pass`, fulla-portal `123456`, seeded
> `admin`/`admin`, stored as a PBKDF2 hash since #103) and the seed admin
> account exists for evaluation only.
> PostgreSQL (127.0.0.1:5433) and Redis (127.0.0.1:6380) are loopback-bound on
> purpose. For anything beyond local evaluation use the production stack
> below — the production validator (`FULLA_ENV=production`) rejects these
> defaults at startup.

**Production (single node)** runs the released images behind TLS. Ports 80 and
443 must be free on the host, and a domain must point at it:

```bash
bash scripts/generate-jwt-keys.sh                                 # signing key
bash scripts/generate-certs.sh                                    # bootstrap TLS certificate
cp deploy/env/docker.env.example .env.docker                     # edit: passwords, domain, FULLA_VERSION
chmod 600 .env.docker
dcp() { docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker "$@"; }
dcp pull && dcp up -d fulla-postgres fulla-redis
dcp --profile migrate run --rm migrate                           # schema, before the backend first starts
dcp up -d
```

Keys, real certificates, SMTP and upgrades: [Production Deployment Guide](docs/operate/deployment.md).

### Path B — Build from source

The canonical build is Conan 2 + CMake presets (identical to CI):

```bash
# 1. Export the local patched Drogon recipe once (clean Conan cache) and resolve locked dependencies
conan export tools/conan/drogon --user=fulla --channel=patched
conan install . --output-folder=build/linux-release --build=missing \
  -s build_type=Release -s compiler.cppstd=20

# 2. Configure + build
#    Presets: linux-release / windows-msvc / macos-arm64 (+ -debug / -asan / -tsan variants)
cmake --preset linux-release
cmake --build --preset linux-release

# 3. Run the backend test suite
ctest --test-dir build/linux-release --output-on-failure
```

`manage.ps1` (Windows) and `manage.sh` (Linux/macOS) wrap the same flow as convenience commands, e.g. `.\manage.ps1 build-backend`.

To run the full stack locally (backend requires PostgreSQL + Redis):

```powershell
# Backend
cd apps\server
..\..\build\windows-msvc\apps\server\Release\fulla-server.exe

# Admin console — http://localhost:5174/admin/
cd frontends\admin && npm install && npm run dev

# User frontend — http://localhost:5173
cd frontends\user && npm install && npm run dev
```

### Path C — Consume as an SDK

Embed Fulla into your own C++ host via `find_package` (SDK tarball from [Releases](https://github.com/voidvec/fulla/releases), or `cmake --install` from source):

```cmake
# Full stack: one package pulls the whole closure (engine + Drogon plugin/controllers)
find_package(fulla-drogon CONFIG REQUIRED)
target_link_libraries(my-host PRIVATE fulla::drogon)

# Or engine-only (no Drogon dependency):
find_package(fulla-oauth2 CONFIG REQUIRED)
find_package(fulla-storage-memory CONFIG REQUIRED)
target_link_libraries(my-engine PRIVATE fulla::oauth2 fulla::storage::memory)
```

> v1.x promises **source-level SemVer** for the public headers (`include/fulla/**`), enforced by an api-diff gate in CI — no binary ABI guarantee. Resolve third-party dependencies with the repository's `conanfile.py` + `conan.lock`. Details: [SDK Integration Guide](docs/sdk/sdk-integration-guide.md) · [SDK Runtime Contract](docs/sdk/sdk-runtime-contract.md); reference consumers: [`examples/full-stack-host`](examples/full-stack-host), [`examples/third-party-host`](examples/third-party-host) (both CI-verified).

### Path D — Client SDKs (Python / Go / TypeScript)

Non-C++ services talk to Fulla over its HTTP API with generated, typed clients plus a handwritten auth layer (token lifecycle is never templated):

```python
# Python (distribution fulla-oauth2, import fulla)
from fulla import m2m_client

client = m2m_client("http://localhost:5555", "backend-svc", "…", scopes=["tokens:read"])
```

```go
// Go (github.com/voidvec/fulla/clients/go/v2)
client, _ := af.NewM2MClient(ctx, "http://localhost:5555", "backend-svc", "…", []string{"tokens:read"})
```

```ts
// TypeScript/JavaScript (npm fulla-oauth2) — PKCE auth-code flow, rotating
// refresh, M2M, plus the generated typed endpoints. Zero runtime deps.
import { AuthorizationCodeFlow, PkcePair, randomToken } from 'fulla-oauth2';

const flow = new AuthorizationCodeFlow('http://localhost:5555', 'fulla-portal', {
  redirectUri: 'http://localhost:8080/callback', scopes: ['openid', 'profile'],
});
const pkce = await PkcePair.generate();
// redirect to: flow.buildAuthorizeUrl({ state: randomToken(), nonce: randomToken(), pkce })
```

All three are generated from the single-source OpenAPI spec (`apps/server/openapi.yaml`) with a CI freshness gate. See [`clients/python`](clients/python), [`clients/go`](clients/go) and [`clients/ts`](clients/ts); a runnable web-app integration (login → callback → session → protected API → logout) lives in [`examples/nextjs-demo`](examples/nextjs-demo). Package registry publishing (PyPI / Go module proxy / npm) starts with the first tagged release shipping them.

### Default Credentials

| Username | Password | Role |
|----------|----------|------|
| admin | *(auto-generated on first boot — see the server log once, or set `FULLA_BOOTSTRAP_ADMIN_PASSWORD`)* | admin |

---

## AI-Readable Docs

fulla's documentation is published in LLM-friendly form — if you are an AI agent (or building one), start here:

- **[`https://fulla.dev/llms.txt`](https://fulla.dev/llms.txt)** — indexed overview: one line per doc page with links.
- **[`https://fulla.dev/llms-full.txt`](https://fulla.dev/llms-full.txt)** — all documentation pages concatenated (single file).

For a coding agent setting fulla up, the shortest path is Path A above (`docker compose -f deploy/docker/docker-compose.yml up -d --build`), then read the [Getting Started](https://fulla.dev/docs/intro) and [Build an app](https://fulla.dev/docs/guides/build-an-app) pages. Both files are regenerated from `docs/` by `node scripts/gen-llms-txt.mjs` and fail CI when stale.

---

## Deployment

| Target | Entry point | Notes |
|--------|-------------|-------|
| Docker Compose (dev) | `deploy/docker/docker-compose.yml` | Full stack + PostgreSQL + Redis, single command |
| Docker Compose (prod) | `deploy/docker/docker-compose.prod.yml` | TLS/nginx, released images, `--env-file` driven; see "Production (single node)" above |
| Kubernetes (Helm) | `deploy/helm/fulla` | Chart with values-driven config; schema migration runs as a Helm hook Job |

```bash
helm install fulla deploy/helm/fulla -f my-values.yaml
```

Full walkthroughs: [Production Deployment Guide](docs/operate/deployment.md) · [Windows / Docker Desktop](docs/operate/deployment-windows-docker-desktop.md) · [Security Checklist](docs/architecture/security-architecture.md)

---

## Releases & Supply Chain Security

Releases are cut from SemVer tags (`vX.Y.Z`) by [`release.yml`](.github/workflows/release.yml):

- **SDK package** — `fulla-sdk-<ver>-linux-x86_64.tar.gz` (8 static libs + headers + CMake package configs) with `.sha256` checksum, attached to the GitHub Release.
- **Container images** — multi-arch (amd64 + arm64) on GHCR: `ghcr.io/voidvec/fulla-{backend,frontend,admin}:<ver>`.
- **Signatures** — image manifests are signed by digest with cosign (keyless, GitHub OIDC).
- **SBOMs** — SPDX JSON for each image and the source tree (syft), attached to the Release.

Verify before deploying:

```bash
# Image signature
cosign verify ghcr.io/voidvec/fulla-backend:<version> \
  --certificate-identity-regexp 'github.com/voidvec/.+/.github/workflows/release.yml' \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com

# SDK tarball integrity
sha256sum -c fulla-sdk-<version>-linux-x86_64.tar.gz.sha256
```

---

## Testing

### Backend API Tests

```powershell
# Admin API full tests
.\scripts\backend\test-admin-endpoints.ps1

# OAuth2 core flow tests
.\scripts\backend\test-oauth2-endpoints.ps1
```

### Frontend E2E Tests

```powershell
cd frontends\admin
npx playwright test              # Full run
npx playwright test --ui         # UI mode for debugging
npx playwright test --headed     # Headed browser mode
```

### C++ Unit Tests

```powershell
cd build\windows-msvc
ctest --output-on-failure
```

### Test Coverage

| Test Type | Scope |
|-----------|-------|
| C++ Unit/Integration Tests (CTest) | SDK libraries, domain services, storage adapters |
| Admin API (PowerShell) | All Admin endpoints + Organization |
| OAuth2 Core (PowerShell) | Auth flows, token management, user services |
| Frontend E2E (Playwright) | Admin console and user frontend pages/interactions |

---

## API Documentation

- **OpenAPI Spec**: [openapi.yaml](apps/server/openapi.yaml)
- **Swagger UI**: `http://localhost:5555/docs/api` (requires Swagger UI static files)
- **E2E Testing Guide**: [Admin E2E Methodology](docs/contribute/admin-e2e-testing-guide.md)

---

## Documentation

**Read the docs at [fulla.dev](https://fulla.dev)** — the site is built straight from this repo's `docs/` tree.

**Evaluating** — [Architecture Overview](docs/architecture/architecture-overview.md) · [Security Architecture](docs/architecture/security-architecture.md) · [RBAC Guide](docs/domains/rbac-guide.md) · [Benchmarks](benchmarks/competitors/results/COMPARISON.md)

**Integrating** — [SDK Integration Guide](docs/sdk/sdk-integration-guide.md) · [SDK Runtime Contract](docs/sdk/sdk-runtime-contract.md) · [API Reference](docs/domains/api-reference.md) · [OIDC Guide](docs/domains/oidc-guide.md)

**Operating** — [Production Deployment](docs/operate/deployment.md) · [Configuration Guide](docs/operate/configuration-guide.md) · [Observability](docs/operate/observability.md) · [Account Lockout](docs/operate/account-lockout.md)

**Contributing** — [CONTRIBUTING.md](CONTRIBUTING.md) · [Testing Guide](docs/contribute/testing-guide.md) · [CI/CD Pipeline](docs/contribute/ci-cd-guide.md) · [Versioning & Release](docs/contribute/versioning-and-release.md) (patch branches: `release/<MAJOR>.<MINOR>`, created on demand)

Full index: [docs/README.md](docs/README.md)

---

## System Requirements

| Component | Minimum Version |
|-----------|-----------------|
| C++ Compiler | C++20 (MSVC 2022 19.29+ / GCC 11+ / Clang 15+) |
| CMake | 3.21+ |
| PostgreSQL | 14+ |
| Redis | 7+ |
| Node.js | 18+ |
| Docker | 24+ (optional) |

---

## Contributing & Security

- Contributions welcome — see [CONTRIBUTING.md](CONTRIBUTING.md) for build, test, and commit conventions.
- To report a vulnerability, follow [SECURITY.md](SECURITY.md) — please do **not** open a public issue.

---

## Support

Fulla is free and open source. If it is useful to you:

- Use it, report, answer — a reproducible bug report or an answer in
  [Discussions](https://github.com/voidvec/fulla/discussions) is the most direct
  help. Channels are listed in [SUPPORT.md](SUPPORT.md).
- Commercial licensing — for closed-source embedding, commercial terms, or
  enterprise support, reach the maintainer privately through
  [Commercial Licensing](https://fulla.dev/commercial).

---

## License

AGPL-3.0 — see [LICENSE](LICENSE). Prior releases (v1.0.0) remain MIT.

fulla is dual-licensed: the open-source core — everything needed to run a complete IAM,
including all protocol semantics (organization claims, admin consent, org-scoped tokens,
federated login, SCIM 2.0 directory provisioning) — ships under AGPL-3.0; a commercial license is available for closed-source
integration or OEM redistribution that AGPL-3.0 does not permit. The planned enterprise
subscription (policy management, audit compliance, support) never gates
login protocols: core features will not move behind a paywall.

The thin client SDKs ([`clients/python`](clients/python),
[`clients/go`](clients/go), [`clients/ts`](clients/ts)) and the
[Next.js demo](examples/nextjs-demo) are MIT-licensed, so a closed-source
application can call a fulla server without a commercial license.
[LICENSING.md](LICENSING.md) maps every part of the repository to its license.

See [Commercial Licensing](https://fulla.dev/commercial) for details and contact.

---

**Project Status**: Production Ready | **Version**: v2.0.0
