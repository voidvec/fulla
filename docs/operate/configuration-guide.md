# Configuration Guide

## 1. Environment Variable Injection

The application supports overriding key configuration items with environment variables. This matters
especially in Docker/Kubernetes environments — sensitive values should not be hardcoded in
`config.json`.

### Supported Environment Variables

| Variable | Description | Config path overridden | Example |
|---|---|---|---|
| `FULLA_DB_HOST` | Database host | `db_clients[0].host` | `postgres` |
| `FULLA_DB_NAME` | Database name | `db_clients[0].dbname` | `fulla_db` |
| `FULLA_DB_PASSWORD` | Database password | `db_clients[0].passwd` | `secret` |
| `FULLA_REDIS_HOST` | Redis host | `redis_clients[0].host` | `redis` |
| `FULLA_REDIS_PASSWORD` | Redis password | `redis_clients[0].passwd` | `secret` |
| `FULLA_PORTAL_CLIENT_SECRET` | Portal client secret (legacy alias: `FULLA_VUE_CLIENT_SECRET`) | `plugins[OAuth2Plugin].config.clients.fulla-portal.secret` | `...` |

> For the full production environment variable list (30+ entries), see the variable table in
> [Production Deployment](deployment.md); this table lists only the six core items of the
> injection mechanism.

### How It Works

1. **Load hook**: at startup, `loadConfiguration()` in `main.cc` first calls `common::config::ConfigManager::load()`, then `ConfigManager::validate()`.
2. **Parse**: the base `config.json` is read into a `Json::Value` object.
3. **Inject**: the environment variables above are checked; when present, the corresponding nodes in the `Json::Value` are updated in place.
4. **Load**: Drogon loads the modified configuration object directly via `drogon::app().loadConfigJson(config)`; no temporary files are written to disk.

### Verification

A dedicated test, `EnvInjectionVerify` (`EnvConfigTest.cc`), guarantees this logic is correct.

### `.env` file vs. process environment

`loadDotEnv()` parses a `.env` file (searched as `.env`, `../.env`, `../../.env`
relative to the working directory) **into memory**; it never exports the values
into the process environment. Two accessors read the result, and every read in
production code goes through one of them (arch-guard rule R5):

- **`.env`-aware** (`ConfigManager::getEnv`): `.env` wins over the process
  environment. The config overrides above and `FULLA_ENV` use it.
- **Process environment only** (`ConfigManager::getProcessEnv`): the `.env`
  file is not consulted. This is deliberate for the keys that carry
  credentials or decide startup behavior and must be real environment
  variables (container / orchestrator injection): `FULLA_SIGNING_KEY`,
  `FULLA_JWT_KEY_PATH`, `FULLA_AUTO_MIGRATE`, `FULLA_BOOTSTRAP_ADMIN_PASSWORD`,
  `FULLA_BOOTSTRAP_ADMIN_EMAIL`, the `FULLA_SMTP_*` family and
  `DETAILED_VALIDATION_ERRORS`.

A key of the second group that is set in `.env` is **ignored**, and startup
reports it:

```
[ConfigManager] WARNING: FULLA_AUTO_MIGRATE is set in .env but is read from the process environment only; export it as a real environment variable (the .env value is ignored)
```

It used to be ignored silently. The production signing-key error says the
same for `FULLA_SIGNING_KEY` / `FULLA_JWT_KEY_PATH`.

`FULLA_ENV` is read the same way everywhere. It used to honor `.env` in two
places and ignore it in two others, so a `.env`-only `production` skipped the
signing-key and client-registry checks. When `.env` and the process
environment disagree on it, the `.env` value applies to every reader and
startup reports the disagreement — keep `FULLA_ENV` in one place.

## 2. Docker Deployment

The repository ships a `docker-compose.yml` that orchestrates the full stack (see [Docker Deployment](docker-deployment.md) for details).

### Service Stack

- **fulla-frontend**: Vue SPA + Nginx (built from the `frontend-runtime` stage of `deploy/docker/Dockerfile`).
- **fulla-admin**: admin console frontend (built from `frontends/admin/Dockerfile`).
- **fulla-backend**: Drogon backend (built from the `backend-runtime` stage of `deploy/docker/Dockerfile`).
- **fulla-postgres**: PostgreSQL 17 (schema under `apps/server/migrations/` applied at backend startup via `FULLA_AUTO_MIGRATE=true`).
- **fulla-redis**: password-protected Redis 7.
- **fulla-prometheus**: metrics collection.

### Quick Start

```bash
# 构建并启动（在仓库根目录执行）
docker compose -f deploy/docker/docker-compose.yml up -d --build

# 查看日志
docker compose -f deploy/docker/docker-compose.yml logs -f fulla-backend

# 停止
docker compose -f deploy/docker/docker-compose.yml down
```

### Configuration Handling under Docker

`docker-compose.yml` mounts `apps/server/config/config.json` into the container read-only;
the `environment` section injects environment variables (see §1), and at runtime
`ConfigManager::load()` plus environment injection override the file defaults.

## 3. Storage Backend Selection

The OAuth2 plugin's `config.storage_type` determines the persistence backend:

| `storage_type` | Status | Notes |
|---|---|---|
| `postgres` | **Supported (the only production backend)** | Full token persistence, refresh token rotation and reuse detection. |
| `redis` | **Deprecated** | Never persisted refresh tokens historically (`saveRefreshToken`/`getRefreshToken` are no-ops), so rotation and reuse detection silently fail. The mode still starts (for compatibility; it logs an ERROR at startup), but the `refresh_token` grant is rejected with `unsupported_grant_type`. Do not use in new deployments. |
| `memory` | Test only | For unit/integration tests; not for production. |

Target architecture: **Postgres as the storage layer, fronted by an online Redis L2 cache**
(keyspace `fulla:cache:*`, configured via the `cache` block in `config.json` — `enabled` /
`ttl_seconds` / `invalidation_double_delete_delay_ms`; invalidation uses the delayed
double-delete, see `DelayedDoubleDelete`). There is no standalone Redis storage mode.

## 4. Issuer Configuration

`config.metadata.issuer` (custom config) is the single source of truth for the server's issuer
URL. `OAuth2Plugin` reads it once at startup and uses it consistently for:

- the `iss` claim stamped on issued access tokens (authorization_code / refresh_token / client_credentials / device_code grants);
- `iss` in introspection responses (backfilled from the configured value when the stored row carries none);
- the discovery documents (`/.well-known/openid-configuration`, `/.well-known/oauth-authorization-server`).

Constraints:

- Trailing slashes are normalized away automatically; do not rely on them.
- Defaults to `http://localhost:5555` when unset, with a `LOG_WARN`.
- Production deployments **must** configure an `https://` issuer; a plaintext http issuer on a non-loopback host triggers a startup warning.
- Introspection `iss` and the discovery documents' `issuer` are guaranteed byte-for-byte identical (as OIDC Discovery §3 requires).

## 4a. Admin Console Origin & Device Verification URI (#146)

`config.admin_console.url` (custom config) is the ORIGIN (scheme + host [+ port], no
path) of the admin console SPA — `https://admin.example.com` in production,
default `http://localhost:5174` (the dev vite server). It feeds exactly one
consumer today: the RFC 8628 device-authorization response's
`verification_uri`/`verification_uri_complete`, which default to
`{admin_console.url}/admin/devices` — the real device-approval page. Before #146
the default pointed at `/oauth2/device`, a path with no page behind it.

- Explicit override: `config.device_authorization.verification_uri` (full URL)
  wins over the derived default; `verification_uri_complete` is always derived
  (`verification_uri` + `?user_code=<code>`).
- Trailing slashes on `admin_console.url` are normalized away.

## 4b. Forced First-Login Password Change (#145)

Accounts created with `users.must_change_password = true` — the bootstrap admin
(both the random and the `FULLA_BOOTSTRAP_ADMIN_PASSWORD` variants) and users
created/updated via the admin API with `must_change_password: true` — must
change the password before any authorization code is issued:

- `/oauth2/login` answers `200 {"password_change_required": true, ...}` instead
  of issuing a code;
- `/oauth2/authorize` redirects to the frontend login page (which renders the
  change-password form); `prompt=none` answers `error=login_required`;
- `POST /oauth2/consent` answers 403 `AUTH_PASSWORD_CHANGE_REQUIRED`.

The change path is `POST /oauth2/password/change` (session-authenticated,
requires `old_password`, enforces `auth.min_password_length`, revokes all
tokens, clears the flag). `PUT /api/me/password` also clears the flag. An
admin-set flag on an existing account takes effect at that user's next login.

## 4c. Authorize Login/Consent Redirect Targets

When `/oauth2/authorize` must involve the user (not logged in, re-auth forced,
or consent required), it redirects to the login/consent screen. The target is
resolved like this:

1. `config.oauth2.login_url` / `config.oauth2.consent_url` — a non-empty value
   wins. Both can be set from the environment with `FULLA_OAUTH2_LOGIN_URL`
   and `FULLA_OAUTH2_CONSENT_URL`.
2. Otherwise the backend-relative `/login` | `/consent` — the unchanged
   default. The backend serves `/login` itself; it serves no `GET /consent`
   (that page is a SPA route).

The defaults only reach the SPA where a gateway fronts both on one origin.
Behind the production stack's nginx or a Helm ingress, `/login` and
`/consent` are routed to the frontend, so nothing needs to be configured
there. A stack without a shared gateway — `deploy/docker/docker-compose.yml`
(the backend on 5555, the SPA on 8080) — has to tell the backend where the
two pages are, which is why that file sets both variables to the SPA's
address. Do the same for any deployment where the SPA is on another origin
than the one `/oauth2/authorize` is reached on:

```bash
FULLA_OAUTH2_LOGIN_URL=https://portal.example.com/login
FULLA_OAUTH2_CONSENT_URL=https://portal.example.com/consent
```

Left at the defaults in such a deployment, the authorize endpoint sends the
browser to the backend's own login page (unstyled: its inline styles are
blocked by the backend CSP) and, when consent is required, to a 404.

A configured URL may already carry a query string; the authorize parameters
are then appended with `&` instead of `?`. Non-string and empty values count
as "not set" rather than being thrown from `asString()`. An override never
creates a key, which is why every shipped config carries both keys as empty
strings. A variable whose key the loaded config file lacks is reported at
startup instead of being silently ignored (see deployment.md, "Backend
configuration").

Related: the SPA consent page submits `POST /oauth2/consent` with `json=true`
and navigates the browser itself from the JSON `location` field — a native
form POST + 302 is killed by Chrome's `form-action` enforcement (which also
checks the redirect following a form submission). The 302 contract remains the
default for non-JSON callers.

## 5. Client Token-Endpoint Authentication Methods (F-017)

Each client declares, via the `oauth2_clients.token_endpoint_auth_method` column, how it
authenticates at `/oauth2/token`, `/oauth2/introspect`, and `/oauth2/revoke`:

| Value | Semantics |
|---|---|
| `client_secret_basic` | The secret **must** be sent in the `Authorization: Basic` header; a `client_secret` in the body is rejected. |
| `client_secret_post` | The secret **must** be sent in the POST body; the Basic header is rejected. |
| `none` | PUBLIC client; any `client_secret` present is rejected. |
| NULL / empty | Legacy lenient fallback: accepts the Basic header and also a body secret (Basic→body fallback). |

When the field is omitted at creation through the registration/admin endpoints, the following
defaults are stored:

- `PUBLIC` clients → `none` (they have no secret to begin with).
- `CONFIDENTIAL` clients → `client_secret_basic`.

Seed clients declare it explicitly: `fulla-portal` and `fulla-admin-console` → `none`;
`backend-svc` → `client_secret_basic`. Existing clients with NULL values keep their
pre-upgrade behavior; the upgrade does not break existing deployments.

Config seeding and the admin API honor the key:

- **Config seeding honors the key.** The bootstrap seeder now reads
  `token_endpoint_auth_method` from each `plugins.OAuth2Plugin.config.clients`
  entry (previously it ignored the key entirely and always wrote
  `client_secret_basic` for CONFIDENTIAL clients, so an RP that authenticates
  with a body secret could not be seeded from config). Combination rule:
  `PUBLIC` accepts only `none`; `CONFIDENTIAL` accepts only
  `client_secret_basic`/`client_secret_post` — an illegal explicit combination
  fails that client's seed with a startup ERROR (the client is NOT seeded).
  The in-memory repository applies the same rule.
- **The admin API can change it.** `PUT /api/admin/clients/{clientId}` accepts
  `token_endpoint_auth_method` (same value domain + combination rule, checked
  against the row's `client_type`), and the admin console's application detail
  page exposes it as a dropdown. Changes take effect immediately at the
  token/introspect/revoke endpoints (F-017 reads the client row; the client
  cache is invalidated on write).

## 6. OIDC prompt / max_age / auth_time (F-022)

The authorization endpoint supports the `prompt` and `max_age` parameters from OIDC Core
§3.1.2.1:

- **`prompt=none`**: no UI of any kind. No session → 302 `error=login_required`;
  consent required → `error=consent_required`. Errors redirect back to the validated
  `redirect_uri` carrying the echoed `state`. Combining `none` with other values (such as
  `none login`) is self-contradictory and returns 400 outright.
- **`prompt=login`**: forces re-authentication even when a session already exists.
- **`prompt=consent`**: forces the consent page even when existing consent already covers the requested scopes.
- **`max_age=<seconds>`**: forces re-authentication if the session's `auth_time` (set at
  login / MFA verification) is older than `max_age`.

`auth_time` and `amr` are persisted with the authorization code and included in the id_token
at redemption: `auth_time` (when greater than 0), `amr` (a JSON array when set), `acr`
(`1` = password only, `2` = MFA). The discovery document advertises
`prompt_values_supported`, `acr_values_supported`, and related claims.

## 7. RP-Initiated Logout (F-027) and Session Invalidation (F-028)

`/oauth2/end_session` (GET + POST) terminates the server-side session. To redirect after
logout, the client must supply a `post_logout_redirect_uri`, and it **must** be one of the
client's registered redirect URIs; the client is identified by the `aud` claim of the
`id_token_hint`. The hint's signature **is** verified (RS256 + kid + iss/exp/sub policy,
issue #78); failed verification is rejected with 400 `AUTH_INVALID_ID_TOKEN_HINT`. Without
a valid hint plus a registered URI, the request is rejected with 400; on success a 302
redirect carries the echoed `state`, and a 200 is returned when no redirect URI is provided.

`POST /oauth2/logout` (the existing API logout) additionally calls `session()->clear()`
(F-028), so the server-side session is terminated together with access-token revocation.

## 8. Authentication Failure Rate Limiting (F-018)

The token / introspect / revoke / device-code polling endpoints share one in-process
sliding-window rate limiter, bucketed by `(client_ip, client_id)`. Once **failed** attempts
within the rolling window (default 60s) reach `max_failures` (default 30), subsequent
requests return **HTTP 429** with a `Retry-After` header and an OAuth2-style
`{error, error_description}` body. Only **failures** count; a single success resets the
counter, so normal load (and integration suites making many consecutive successful requests)
is never rate-limited.

Configured via `custom_config.auth.rate_limit` (all `config*.json` carry the defaults
explicitly):

```json
"custom_config": {
  "auth": {
    "require_pkce": true,
    "allow_http_redirect_uri": true,
    "rate_limit": {
      "max_failures": 30,
      "window_seconds": 60
    }
  }
}
```

PKCE at the authorize endpoint is **S256-only** (P0-5, RFC 9700 §2.1.1): a
`code_challenge_method=plain` request (or an omitted method, which RFC 7636
§4.3 would default to plain) is rejected with `invalid_request`. The
`auth.allow_pkce_plain` escape hatch that shipped in v1.5.0 as a one-release
transition for legacy PUBLIC clients was **removed in v1.6.0** (see §14) — the
config key no longer exists, and `code_challenge_method=plain` is rejected
regardless of configuration.

The `rate_limit` object may be omitted; when it is missing, built-in defaults are used
(30 / 60). The limiter is a function-local singleton (`RateLimiter::instance()` from
`libs/common/include/fulla/common/utils/RateLimiter.h`); the four protected endpoints share
one counter table within the same process. This is minimal brute-force / token-probing
protection; multi-instance deployments require shared storage (Redis), which is future work.

## 9. JWKS Key Rotation (#110 — keystore directory)

`plugins.OAuth2Plugin.config.oidc.signing_keystore_dir` points at a **keystore directory**
and is the key-rotation mechanism:

```
<path>/
  2026-09.pem        # one RSA private key per file; FILENAME (minus .pem) = kid
  2026-12.pem
  active_kid         # one-line text file naming the signing kid (e.g. "2026-12")
```

Semantics:

- **Signing** always uses the key named by `active_kid`; the JWT header carries that kid.
- **Verification** routes on the token's header kid across ALL loaded keys, and the JWKS
  endpoint (`/.well-known/jwks.json`) publishes every loaded public key — so outstanding
  tokens keep resolving while their key remains in the directory.
- `GET /api/admin/oidc/keys` reports the live state: every kid, which one is `active`,
  which are merely `published`.
- The keystore takes **precedence** over `FULLA_SIGNING_KEY` / `FULLA_JWT_KEY_PATH` /
  `signing_key_path`, and a configured-but-broken directory is a **hard startup failure**
  (never a silent fallback to a different key source).

**Rotation procedure**:

- **Zero-downtime automatic hot rotation (v1.8.0+)**: configure `oidc.key_rotation` (`enabled: true`, `source: "file"` or `"vault"` for HashiCorp Vault KV v2, `poll_interval_seconds`, `max_stale_seconds`). `KeyRotationCoordinator` polls the key source in the background and atomically swaps the `JwkManager` snapshot without restarting, emitting `jwk_rotated` and `jwk_revoked` audit events.
- **Manual restart-based rotation (default when `oidc.key_rotation.enabled` is false)**: three restarts per cycle:

1. **Publish**: drop the new `<kid>.pem` into the directory, restart. Both keys are now in
   the JWKS; the OLD key keeps signing. Wait at least the JWKS `Cache-Control` max-age
   (1 h) before step 2 — a strictly-caching RP otherwise cannot resolve the new kid yet.
2. **Switch**: edit `active_kid` to the new kid, restart. New tokens carry the new kid;
   old tokens still verify (old key still published).
3. **Retire**: after the maximum token lifetime has elapsed (access + refresh chain —
   size this from your token TTLs, not the clock of step 2), delete the old `<kid>.pem`
   and restart. Tokens from the old key now fail verification with an unknown-kid error.

Skipping step 3 leaves the old key published forever (harmless, but keeps the compromise
surface open); performing it early invalidates outstanding old-key tokens.

Key generation is standard tooling, e.g.
`openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out 2026-12.pem`.
Protect the directory like any private-key material (file permissions / secret mounts).

## 10. Legacy Password-Hash Migration Window (#103)

fulla verifies passwords exclusively through PBKDF2-SHA256
(`$pbkdf2-sha256$310000$<salt>$<hash>`). The pre-1.0 unsalted-SHA256 format
is **retired and rejected by default** on every path:

- `auth.allow_legacy_hash` is `false` in all shipped configs, and a
  *missing* key also means `false` (assembly-level default). While
  `false`, a login attempt against a legacy-format hash is denied before
  any password verification — with the **correct** password too.
- The denial is a **policy rejection, not a wrong password**: it does not
  advance the account-lockout counter (a username alone must not let an
  attacker lock a legacy user out, and a later window reopen must not be
  blocked by `locked_until`).
- Each denial logs `AUTH_LEGACY_HASH_REJECTED` (WARN) with the internal
  user id — the operator-facing signal for who still needs migration. The
  client always receives the generic `AUTH_INVALID_CREDENTIALS`; nothing
  distinguishes "legacy denied" from "wrong password" from the outside.

**Who is affected?** Only databases seeded before v1.0.1 that still hold
legacy-format rows. Inventory SQL:

```sql
SELECT count(*) FROM users WHERE password_hash NOT LIKE '$pbkdf2-sha256$%';
```

**Migration paths that need no window:**

- **Email password reset** — the reset flow always writes PBKDF2, so a
  legacy user who resets migrates transparently on completion.
- **Administrator-triggered reset** — same effect.

**Change-password does NOT migrate a legacy user**: it verifies the old
password through the same retired branch and therefore fails; use a reset
instead.

**Reopening the window (temporary, login-only):** set
`auth.allow_legacy_hash: true` and restart. Legacy users can then log in
and are transparently rehashed to PBKDF2 on that first successful login
(identity login path only). Because policy rejections never advanced the
lockout counter, no unlock is required before reopening. Close the window
again once the inventory query returns `0`; the window (and the
identity-side rehash code) is scheduled for removal in v1.1.

## 11. WebAuthn / Passkeys (#142)

Passkey registration and authentication perform REAL cryptographic
verification (W3C WebAuthn Level 2 §7.1/§6.1): ES256 only, `fmt="none"`
attestations only, and the assertion signature is checked against the COSE
public key stored at registration time. Configuration:

```json
"webauthn": {
    "rp_id": "localhost",
    "rp_name": "Fulla",
    "rp_origins": ["http://localhost:5173"]
}
```

- `rp_id` — Relying Party id (the registrable domain the credential is
  scoped to; `localhost` for local development).
- `rp_origins` — STRICT allowlist of accepted `clientDataJSON` origins.
  **Required before the finish endpoints accept anything**: while the list
  is empty (or the key absent), registration/authentication finish fail
  closed. Production must list the exact portal origin(s), e.g.
  `["https://auth.example.com"]`.
- Challenge lifetime is 300 seconds (code-enforced). The REGISTRATION
  challenge is bound to the Bearer subject (the register endpoints sit
  behind the token filter; the SPA sends no session cookie); the
  AUTHENTICATION challenge is bound to the caller's session — the login
  flow requires cookies (`credentials: 'include'`).
- `userVerification` is `required` in both begin responses and enforced
  (`UV=1`) on authentication — authenticators without user-verification
  capability cannot register credentials here (they would never
  authenticate). Sign-count regression is treated as authenticator
  cloning: the assertion is rejected and a `webauthn_clone_detected`
  audit action is recorded.
- **V028 cleared all pre-existing credential rows**: every stored row was
  client-asserted material that never passed attestation verification (and
  authenticateFinish used to accept a bare credential id as proof of
  possession). Users re-register their passkeys after upgrading.
- Single-instance deployments: the subject-bound registration challenge
  store is in-process (same limitation class as the consent_csrf nonce).
  Multi-instance deployments need shared challenge storage (follow-up).

## 12. Email Templates (P1-2, #278)

The three production emails (email verification, password reset, org
invitation) render from DB-backed, editable, localized templates
(V040 `email_templates`: 3 keys × `en`/`zh-CN` seeds, each row carrying
subject + HTML + plain-text). Sending stays env-driven (`FULLA_SMTP_*`
variables select Console vs SMTP); templates add localization, editability
and multipart/alternative HTML delivery on top.

Admin API (admin role + `roles:read`/`roles:write` scopes):
`GET /api/admin/email-templates`, `GET|PUT /api/admin/email-templates/{key}/{locale}`,
`POST /api/admin/email-templates/{key}/{locale}/test-send`. Postgres only —
memory deployments answer 404 (no template store; the engine falls back to
compile-time built-ins for actual sends).

Template variables use `{{name}}` placeholders; every substituted value is
HTML-escaped by the engine (org names are unfiltered free text). Save-time
content policy rejects `<script>/<iframe>/<form>/<object>/<embed>/<base>`
tags, `javascript:`/`data:`/`vbscript:` URLs, and any outbound `http(s)`
href outside the configured allowlist (see `allowed_link_domains` below)
with `EMAIL_TEMPLATE_CONTENT_REJECTED` (400).

Configuration (custom_config):

```json
"email": {
    "allowed_link_domains": ["portal.example.com"],
    "test_recipients": ["admin@example.com"],
    "test_send_quota_per_day": 10,
    "allow_org_logo": false
}
```

- `allowed_link_domains` — hosts permitted in literal `http(s)` hrefs of
  saved templates (exact or subdomain match; entries accept bare hosts or
  `https://host/` spellings). Empty/absent = no external links allowed;
  variable links (`{{verify_link}}`, `{{reset_link}}`) are engine-supplied
  and unaffected.
- `test_recipients` — extra addresses authorized for the admin test-send
  endpoint, in addition to each admin's own account email.
- `test_send_quota_per_day` — rolling-24h per-admin test-send quota
  (default 10; counted from `email_test_sent` audit rows in the last 24
  hours — deliberately NOT a calendar day).
- `allow_org_logo` — placeholder for org-branding variables in invitation
  templates; **remote org logos in email are a recipient-tracking privacy
  surface and stay off by default**. No seeded template references org
  logo variables.

**Link trust anchor (D8 red line)**: verification and reset link domains
derive ONLY from the global `frontend.url` key — org-controlled input is
never interpolated into a security link, and verification/reset emails
carry no org branding regardless of configuration.

## 13. Audit Log Export & Retention (P1-6, #283)

`GET /api/admin/logs/export` (admin role + `audit:read` scope) streams the
audit trail as CSV (attachment). Same filters as the list endpoint
(`action`/`outcome`/`actor_id`) plus a **mandatory time window**
(`from`/`to`, unix epoch seconds) unless the caller explicitly opts into
the full table with `all=true`; a hard row cap guards unbounded exports.
Cells are formula-injection hardened: any cell starting with
`= + - @` or a tab/CR gets an apostrophe prefix (OWASP) — `user_agent`,
`ip` and `details` are fully user-controlled and the export is the
injection egress. Every export is audited (`audit_exported`).

Configuration (custom_config):

```json
"audit": {
    "retention_months": 0,
    "export_max_rows": 500000
}
```

- `retention_months` — audit retention window (default 0 = keep forever).
  The cleanup cycle (the same one that advances the partition horizon)
  drops monthly `audit_logs_pYYYY_MM` partitions whose whole month lies
  before the window. Only partitions matching that exact naming pattern
  are ever candidates; the DEFAULT partition is never dropped. Recovery
  from dropped history = re-import the exported CSVs.
- `export_max_rows` — export row cap (default 500k). The per-request
  `limit` parameter may only LOWER it; over-cap exports answer 400
  `AUDIT_EXPORT_TOO_LARGE` with a hint to narrow the window.

## 14. Branding consumption chain + PKCE plain removal (P1-1, #279)

**PKCE `plain` is now unconditionally rejected.** The
`auth.allow_pkce_plain` escape hatch that shipped in v1.5.0 as a
one-release transition for legacy PUBLIC clients is REMOVED (the window
has closed). The config key is gone: `code_challenge_method=plain` at
authorize answers `invalid_request` regardless of configuration, and
discovery keeps advertising S256 only. Deployments that still relied on
plain must migrate clients to S256 before upgrading to v1.6.0.

**Branding consumption.** Org and client brand fields now reach the
user-facing screens:

- `GET /oauth2/authorize-context` (additive): client `logo_uri` plus the
  owning organization's `{org_name, logo_uri?, primary_color?}` when the
  application is org-owned.
- `GET /oauth2/consent/context` (additive): client display block,
  localized `scope_descriptions` (see below), and the org brand fields on
  the org banner. Branding is display-only and untrusted — it always
  renders paired with the owner attribution label.
- The consent screen renders logos ONLY via `<img src>` (SVG in an img
  context does not execute scripts; never wrapped in an anchor). The
  nginx layer (user + admin SPA) now sets a Content-Security-Policy
  (`img-src 'self' data: https:`) — previously the SPAs carried no CSP
  at all.

**Write paths & validation** (V041 adds `oauth2_clients.logo_uri` and
`oauth2_scopes.description_zh`): admin client create/edit, portal
My Applications create/edit accept `logo_uri`; org self-service create
validates both brand fields. Rules (deliberately NOT the redirect
registration rule):

- `logo_uri`: https-only, loopback hosts exempted for dev, no
  userinfo/fragment, ≤512 chars — does NOT inherit
  `auth.allow_http_redirect_uri`.
- `primary_color`: `^#[0-9a-fA-F]{3,6}$` (the previous acceptance was
  unbounded; the column is VARCHAR(7)).
- `description_zh` (scope admin CRUD, ≤512 chars): the zh-CN
  consent-screen copy. The consent context serves it for zh pages
  (server-side locale dimension); the frontend dictionary is only the
  missing-key fallback. Description changes are audited with a
  before/after diff (`scope_updated`).

## 15. RBAC permission enforcement (P1-8, #285)

Delegated administration is live: the three-gate RBAC model (ADR-0014
rev.1) — scope tiering (chain①), IdentityService scope checks (chain②),
and the AuthorizationFilter role/permission gate (gate③) — now resolves
permissions from the `role_permissions` catalog (V043 seed; legacy V005
names marked retired in place).

- **rbac_rules object form** (additive): an entry may be
  `{"permissions": ["users:read"]}` instead of a role array — the caller's
  role→permission union must cover every listed name. Specific rules match
  BEFORE the `/api/admin/.* -> ["admin"]` catch-all (most-specific-first
  ordering is enforced at load). The shipped config demonstrates the
  helpdesk shape: `/api/admin/users.*` requires `users:read`.
- **Classification vs determination decoupled**: which scopes are
  admin-class still comes from `oauth2_scopes.requires_admin_role`
  (deprecated column, read this release); WHETHER a user passes is now
  permission-based (or the literal admin super-role). Granting a role a
  scope never de-classifies it.
- **Login path tiers scopes too**: the 2-step portal login mints codes
  with ONLY the scopes the three-tier engine validates (previously
  unfiltered — a delegated console received admin-class scopes its user
  held no permission for).
- **Role permission administration**:
  `GET/PUT /api/admin/roles/{id}/permissions` (full-replace; every listed
  name must exist; audited `role_permissions_updated`; single-instance
  cache invalidation on commit — multi-instance drift is a known
  limitation until P3 shared storage).
- **Memory mode**: the compile-time default map (admin → full ten-set,
  user → none) mirrors the V043 seed.

## 16. Invite-Only Registration (P2-5c)

Fulla ships with OPEN registration (anyone may create an account). Deployments
that want gated sign-up flip one key:

```json
"custom_config": {
    "registration": {
        "invite_only": true
    }
}
```

- `invite_only` — default `false`; the key absent also means open
  registration (zero-migration default for existing deployments).
  `GET /api/register/info` (public, anonymous) reports the effective mode so
  the portal's register form can show the invitation-code field
  (`{ "invite_only": false }` by default).
- With the gate on, `POST /api/register` requires `invite_code`: a missing
  code answers `VALIDATION_INVITE_CODE_REQUIRED`; every unusable code
  (unknown / expired / revoked / uses exhausted / bound-address mismatch)
  answers ONE code, `VALIDATION_INVITE_CODE_INVALID` — the refusal never
  reveals which check failed (anti-enumeration, same discipline as the
  login error).
- Admin invitation console: `POST /api/admin/registration-invitations`
  (`email` bound address optional, `max_uses` default 1 cap 1000,
  `expires_in_hours` default 48 max 8760) returns the raw code EXACTLY ONCE
  — only its SHA-256 hash is stored (the organization-invitation
  hash-at-rest precedent; a database dump cannot be redeemed).
  `GET /api/admin/registration-invitations` lists state; `DELETE
  /api/admin/registration-invitations/{id}` revokes (idempotent). Requires
  `users:write` / `admin`.
- Atomicity: redemptions arbitrate through a conditional
  `UPDATE ... RETURNING`, so N concurrent registrations for one single-use
  code create exactly one account. A failed registration returns its use.
- Audit: `registration_invitation_created` / `_used` / `_revoked`. The raw
  code never appears in logs, the audit trail, or the list endpoint.

## 17. Client Metric Export Mode

The `OAuth2Plugin` accepts an optional `metrics.client_counter_export` key under
`plugins[name="OAuth2Plugin"].config` (not `custom_config` and not
`PromExporter.config`) to control whether the four legacy `client_id`-labeled
native Prometheus families are emitted alongside the bounded client aggregates:

```json
{
  "name": "OAuth2Plugin",
  "config": {
    "metrics": {
      "client_counter_export": "bounded"
    }
  }
}
```

- **Default**: omitting `metrics` or `client_counter_export` selects `"legacy"`,
  preserving all existing dashboards and official configuration profiles.
- **Allowed values**: exact lowercase strings `"legacy"` or `"bounded"` (no
  whitespace trimming or case folding). Any non-object `metrics` block,
  non-string value, or unknown value fails plugin startup with an
  `invalid_argument` diagnostic naming the config path (never logging secrets).
- **Lifecycle**: immutable per `DrogonMetrics` instance (no hot reload); switch
  or roll back by editing config and restarting the process. `config.prod.json`
  ships with `"bounded"` by default as of v1.9.0. See
  [Observability §1.4](observability.md#14-bounded-client-aggregates-and-migration)
  for the full consumer migration and rollback runbook.

## 18. Enterprise Runtime, Compliance & Observability Controls (v1.8.0+)

- **Audience & RFC 8707 Resource Indicators**: `auth.enforce_audience` (default `true` in production), `auth.resource_indicator`, and `auth.allow_insecure_resource_uri` (`false` in production).
- **RFC 8693 Token Exchange**: `oauth2.token_exchange.enabled`, `max_ttl_seconds`, and per-client/resource policies managed via `/api/admin/delegation-policies`.
- **High Availability (`ha`)**: `FULLA_HA_MODE=true` enforces `storage_type=postgres`, Redis shared state (`session`, `rate_limit`, `consent`, `par`, `jti`, HA TOTP replay claim), and fail-closed `/health/ready` when Redis is unreachable.
- **Compliance Encryption & Blind Index**:
  - `FULLA_DATA_ENCRYPTION_KEYS` (`kid1:hex64,kid2:hex64`) + `FULLA_DATA_ENCRYPTION_ACTIVE_KID`: AES-256-GCM at-rest encryption for `users.mfa_secret` (`enc:v1:<kid>:<b64url>`) with multi-key rotation. Malformed keys fail startup closed.
  - `FULLA_EMAIL_BLIND_INDEX_KEY` (64 hex chars / 32 bytes): HMAC-SHA256 deterministic lookup index stored in `users.email_blind_index`.
- **Observability & Audit Checkpoints**:
  - `FULLA_OTEL_ENABLED`, `FULLA_OTEL_EXPORTER_ENDPOINT`, `FULLA_OTEL_SERVICE_NAME`, `FULLA_OTEL_SAMPLE_RATIO`: OTLP HTTP/JSON distributed tracing with W3C `traceparent` propagation.
  - `FULLA_LOG_FORMAT=json`: structured JSON log output with secret/token redaction and preserved severity levels.
  - `FULLA_AUDIT_CHAIN_STREAM_ID`: per-replica audit hash-chain stream prefix; set `custom_config.audit.checkpoint_signing_key_file` (RSA PEM) and optional `checkpoint_key_id` to periodically sign and persist RS256 checkpoints into `audit_chain_checkpoints`.

## 19. Database Client Resilience (Drogon 1.9.14+)

- **`db_clients[].reconnect_interval`** (seconds, Drogon 1.9.14 `#2611`, Drogon default `1.0`): interval between automatic PostgreSQL reconnect attempts when the database is unreachable. `config.prod.json` sets `2.0` to dampen reconnect storms and log volume during DB failovers.
- **`db_clients[].timeout`** (seconds): maximum time a queued SQL request waits for a pool connection before failing fast. All shipped profiles now use finite bounds (`30.0` in `config.json` / `config.dev.json`, `60.0` in `config.bench.json` / `config.prod.json`) rather than `-1.0` (infinite wait), preventing silent request pileups under pool exhaustion.

## 20. Coroutines Migration Switch (v2.0.0+, Transition Flag)

- **`custom_config.coroutines.migrated_routes_enabled`** (boolean, default `true`; env override `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=1|0`): temporary **Transition Flag** (per [ADR-0017](../adr/ADR-0017.md) and [Versioning & Release §10](../contribute/versioning-and-release.md#transition--migration-flags)) read once at startup.
- **Exact scope**: setting `false` / `0` routes only **existing inventory entries** (`tools/migration-inventory/coroutine-migration-inventory.json`) back to their frozen callback twins. Newly authored coroutine-only handlers are outside the inventory and continue running as coroutines (roll back via container image rollback or `git revert` if needed).
- **Sunset**: once the migration inventory is empty and stable for >= 2 MINOR releases and 30 days, the key emits a startup deprecation warning for one MINOR cycle and is removed in the following MINOR release.

