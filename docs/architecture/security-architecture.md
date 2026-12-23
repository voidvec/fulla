# OAuth2 Security Architecture

This document describes the system's security threat model and the corresponding defense mechanisms, covering token lifecycle management, secret storage, and anti-attack strategies.

## 1. Threat Model

| Threat | Description | Defense | Related docs |
|----------|------|----------|----------|
| **Replay Attack** | An attacker intercepts an auth code and attempts to redeem it before or after the legitimate client. | **Atomic Consume** + **One-Time Use Enforcement**. | [Data Consistency](data-persistence.md) |
| **Credential Leakage** | A database breach leaks client secrets. | **SHA256 Salted Hash**. The database stores only hashes, never plaintext. | [Data Persistence](data-persistence.md) |
| **Token Theft** | An access token is intercepted. | **Short-lived Token** (1 hour) + **Refresh Token Rotation**. | This document |
| **CSRF** | An attacker tricks a user into an unintended authorization. | OAuth clients must validate the returned **state**. Third-party login enforces its own browser-bound state (see below). | [API Reference](../domains/api-reference.md) |

### Third-party login state binding

GitHub/Google/WeChat login requires a browser-bound, one-time state before any
upstream exchange or account write. The authorize flow first initializes an
HttpOnly `SameSite=Lax` binding cookie (204), then issues a one-time state
tied to that cookie (200, 600-second TTL). The callback exchange must present
an allowed `Origin`, the binding cookie and the state, and submits credentials
only in the request body (JSON or form); query credentials and replayed or
unsolicited callbacks are rejected, and a mismatched attempt does not consume
the transaction. Implemented by
[PR #308](https://github.com/voidvec/fulla/pull/308); hardening tracked in
[issue #249](https://github.com/voidvec/fulla/issues/249). Account linking
keeps its separate one-time state flow.

## 2. Token Lifecycle Management

### 2.1 Access Token

- **Lifetime**: 1 hour.
- **Purpose**: Access to protected resources (e.g. `/userinfo`).
- **Validation**: stateless (JWT) or stateful (DB lookup). This project uses **stateful** validation, which supports immediate revocation.

### 2.2 Refresh Token

- **Lifetime**: 30 days.
- **Purpose**: Exchanged for a new token once the access token has expired.
- **Security mechanism: Rotation**
  - On every refresh, the server issues not only a new access token but also **a new refresh token**.
  - The old refresh token is invalidated immediately.
  - **Detection**: If an old refresh token is presented again, the system treats it as token theft and cascades revocation of every token under that `token_family` (implemented; see §7.2).

## 3. Secrets Management

### 3.1 Client Secrets

- **Storage**: `sha256(secret + salt)`
- **Transport**: Only over HTTPS, using the client's configured authentication method (HTTP Basic or a POST-body secret where supported).

### 3.2 Configuration Files

- Sensitive values (such as DB and Redis passwords) should be injected via **environment variables** rather than hardcoded in `config.json`.
- In production deployments, configuration file permissions should be strictly restricted.

## 4. Best-Practice Recommendations

- **HTTPS**: Production **must** enable HTTPS/TLS; without it, OAuth2 offers no security whatsoever.
- **PKCE**: Mobile/SPA clients should enable PKCE (Proof Key for Code Exchange) — this backend implements it and enforces it by default for **all** authorization_code clients (`auth.require_pkce`; S256 only — `plain` is rejected).
- **IP allowlist**: For high-privilege clients, restrict the source IPs allowed to redeem tokens.

## 5. Token Storage Security

All tokens (access tokens, refresh tokens) are stored in the database **as SHA-256 hashes only** — never in plaintext.

- **Storage format**: `SHA-256(token_value)`
- **Validation flow**: client submits token → server computes the hash → compares against the stored hash
- **Benefit**: Even if the database leaks, an attacker cannot recover a valid token

## 6. Password Hashing Policy

### 6.1 Current Standard (OWASP 2023)

- **Algorithm**: PBKDF2-SHA256
- **Iterations**: 310,000 (per the OWASP 2023 recommendation)
- **Salt**: A unique random salt per user (16 bytes)
- **Output**: 32-byte key

### 6.2 Legacy Password Migration

Legacy SHA-256 hashes are **rejected by default**, even when the password is
correct. All shipped configurations, and a missing `auth.allow_legacy_hash`,
close the migration window. This policy rejection does not increment account
lockout counters; clients receive the generic authentication failure.

Use the existing email or administrator-triggered password-reset flow to write
a PBKDF2 hash. Changing the old password through a path that rejects legacy
verification does not migrate the account. Bootstrap reuses an existing admin
row; setting `FULLA_BOOTSTRAP_ADMIN_PASSWORD` does not reset that row.

An operator may explicitly reopen `auth.allow_legacy_hash` for a temporary,
identity-login-only migration window: successful legacy verification then
attempts a PBKDF2 rehash. The Drogon `PasswordHasher` helper always rejects
legacy hashes. Do not assume the window applies to every password-check path,
and verify that no legacy rows remain before closing it.
See [Legacy Password-Hash Migration](../operate/configuration-guide.md).

## 7. Refresh Token Rotation and Family Tracking

### 7.1 Family-Based Tracking

Every refresh-token chain shares a `token_family` identifier:

- A unique `token_family` ID is generated when the first RT is issued
- Subsequent rotated RTs inherit the same `token_family`
- The system can track the lifecycle of the entire token chain

### 7.2 Reuse Detection and Cascading Revocation

When a revoked refresh token is presented again:

1. **Detection**: The received RT is marked revoked in the database
2. **Verdict**: Treated as token theft (the attacker holds an old RT)
3. **Response**: Cascading revocation of **all** tokens under that `token_family`
4. **Outcome**: Both the legitimate user and the attacker must re-authenticate

### 7.3 Sequence Diagram

```mermaid
sequenceDiagram
    participant U as 用户
    participant S as 服务器
    participant A as 攻击者
    U->>S: 使用 RT-1 刷新
    S-->>U: 撤销 RT-1，颁发 RT-2（同 family）
    A->>S: 使用 RT-1 刷新（重用!）
    S->>S: 检测到 RT-1 已撤销
    S->>S: 级联撤销 family 下所有 Token
    U--xA: 下次请求失败，需重新登录
```

## WebAuthn Verification Scope

WebAuthn is implemented with CBOR attestation parsing, COSE ES256 keys and
cryptographic assertion verification. Registration supports `fmt="none"`
with an empty attestation statement; it does not verify manufacturer
attestation chains. Both registration and authentication require user presence
and user verification, an allowed origin and the configured RP ID. Challenges
are checked and assertion counters use a conditional update where applicable.
The retired unverified completion methods fail closed. Authenticators outside
this supported surface are rejected.

## 8. Subject Privacy

### 8.1 UUID public_sub

- **External identifier**: UUID v4 is used as the `public_sub` (public subject identifier)
- **Internal identifier**: The database auto-increment ID is used only for internal joins
- **Anti-enumeration**: UUIDs are unpredictable; attackers cannot enumerate users by incrementing IDs
- **OIDC compatibility**: The `sub` claim in `id_token` uses `public_sub`

### 8.2 Comparison

| Approach | Enumerable | Information leakage | OIDC compatible |
|------|--------|----------|-----------|
| Auto-increment ID | ✗ predictable | Leaks the user count | ✓ |
| UUID public_sub | ✓ unpredictable | No information leakage | ✓ |

## HTTP Security Response Headers

A global middleware attaches the following to every response: `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`,
`Referrer-Policy: strict-origin-when-cross-origin`, and `Content-Security-Policy` (a restrictive policy for the API domain).

## Global Rate Limiting: Hodor (enabled in production configuration only)

Global-side rate limiting is handled by Drogon's official **Hodor** plugin (token bucket +
in-process CacheMap, at the IP/user/global levels), and it is **mounted only in `config.prod.json`**
(the development configuration does not include the plugin). Current production thresholds
(authoritative source is `config.prod.json`; this is a snapshot): `/oauth2/login` IP capacity 3 /
user capacity 2; `/oauth2/token` 5/min; all other endpoints 5000 global and 30 per IP. Rejected
responses are returned via the error envelope `VALIDATION_RATE_LIMITED` (429).

> Note on the relationship to F-018: this is **global-side** rate limiting (any request,
> anti-scanning); the in-process failure-count rate limiting in `configuration-guide` §8 is
> **authentication-side** brute-force protection (login/token failure counts). The two coexist
> and cover different surfaces.

## Security Operations Checklist

**Routine verification**: no secrets committed to the repository (`git grep` spot checks + the
Secret Hygiene CI gate); all `.env*` files ignored; frontend production builds contain no
embedded credentials.

**Key rotation**: `oidc.signing_keystore_dir` loads multiple RSA keys at startup
(#110; see [Configuration Guide §9](../operate/configuration-guide.md)).
Each `<kid>.pem` is published in JWKS, `active_kid` selects the signing key,
and verification uses the token's `kid`. With `oidc.key_rotation.enabled: true`
(v1.8.0+), `KeyRotationCoordinator` polls either a keystore directory or
HashiCorp Vault KV v2 and atomically swaps keys without restart (`jwk_rotated` /
`jwk_revoked` audited). Without automatic rotation enabled, follow the manual
publish → switch → retire procedure across replicas. `GET /api/admin/oidc/keys`
reports the live key set. Rotate DB/SMTP/social credentials through environment
configuration and a rolling restart.

**Defense-in-Depth Controls (v1.8.0+)**:
- **At-rest PII & MFA protection**: optional AES-256-GCM key ring (`FULLA_DATA_ENCRYPTION_KEYS`) encrypts `users.mfa_secret` (`enc:v1:<kid>:<b64url>`) with AAD binding; `FULLA_EMAIL_BLIND_INDEX_KEY` computes HMAC-SHA256 email blind indexes. Malformed keys fail startup closed.
- **RFC 8707 audience & cross-RS isolation**: tokens bound to external resource URIs are rejected by default on AS endpoints; malformed audiences fail closed.
- **Tamper-evident audit trail**: per-stream SHA-256 hash chain on `audit_logs` + optional RS256 signed checkpoints in `audit_chain_checkpoints`, verifiable offline via `scripts/ops/verify-audit-chain.py`.
- **HA replay & SSRF defense**: Redis `SET NX` claims prevent cross-replica TOTP replay; outbound webhook, upstream OIDC, and Backchannel Logout requests enforce HTTPS + DNS/IP SSRF blocking in production.

**Incident response**: suspected leak → immediately rotate the affected credentials → if
historical commits are involved, rewrite them with `git filter-repo` (not the deprecated
filter-branch) and force-push → notify.

**pre-commit hook template** (optional):

```bash
#!/bin/sh
if git diff --cached | grep -qiE '(api[_-]?key|secret|password)\s*[:=]'; then
  echo "possible credential in commit"; exit 1
fi
```
