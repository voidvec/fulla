# Multi-Replica Non-Sticky E2E Smoke (P2-4b)

Verifies full multi-replica horizontal readiness without sticky sessions (`ip_hash`
or load-balancer session affinity):

- **Shared signing keys**: both `fulla-server` replicas load the same RSA PEM
  key via `FULLA_JWT_KEY_PATH`.
- **Shared state (`FULLA_SHARED_STATE_BACKEND=redis`)**:
  - `RedisFailureRateLimiter` (`IFailureRateLimiter`)
  - `RedisConsentChallengeStore` (`IConsentChallengeStore`)
  - `RedisWebAuthnChallengeStore` (`IWebAuthnChallengeStore`)
  - `RedisSessionStateBridge` (hydrates/persists Drogon `JSESSIONID` auth state
    across replicas and propagates session rotation / logout)
- **Non-sticky round-robin nginx**: alternates every HTTP request across `:5556`
  and `:5557` and emits `X-Upstream-Addr` so `smoke.py` asserts real load
  balancing.

## Flow Verified by `smoke.py`

1. Discovery + JWKS key ID consistency across replicas.
2. Login -> cross-replica `prompt=consent` -> `/oauth2/consent/context` ->
   `/oauth2/consent` approve -> consent CSRF replay rejection (`400`) ->
   PKCE token exchange -> `/oauth2/userinfo` -> refresh rotation.
3. Logout (`/oauth2/end_session`) invalidates both replicas (`/oauth2/authorize`
   returns redirect to `/login` on both replicas).
4. Disposable user registration -> TOTP MFA setup + verify -> MFA login
   (`mfa_pending` blocks `/oauth2/authorize` on the other replica) ->
   `/oauth2/mfa/verify` elevates session (`amr: ["pwd", "mfa"]`) -> follow-up
   silent `/oauth2/authorize` succeeds across replicas.
5. Failed `client_credentials` token requests distributed across replicas hit HTTP
   `429 Too Many Requests`.

## Usage

```bash
bash tests/e2e/multi-replica/run-e2e.sh
```

Environment overrides match [tests/e2e/upstream-oidc/README.md](../upstream-oidc/README.md)
(`FULLA_SERVER_BIN`, `PG_CONTAINER`, `PG_PORT`, `REDIS_CONTAINER`, `REDIS_PORT`,
`NGINX_PORT`, `REPLICA1_PORT`, `REPLICA2_PORT`).
