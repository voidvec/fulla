# Multi-Replica Non-Sticky E2E Smoke (P2-4b)

Verifies full multi-replica horizontal readiness without sticky sessions (`ip_hash`
or load-balancer session affinity):

- **Shared signing keys**: both `fulla-server` replicas load the same RSA PEM
  key via `FULLA_JWT_KEY_PATH`.
- **Shared challenge/rate-limit state (`FULLA_SHARED_STATE_BACKEND=redis`)**:
  - `RedisFailureRateLimiter` (`IFailureRateLimiter`)
  - `RedisConsentChallengeStore` (`IConsentChallengeStore`)
  - `RedisWebAuthnChallengeStore` (`IWebAuthnChallengeStore`)
- **Shared browser-session state (`FULLA_SESSION_STORE=redis`, `session.store=redis`)**:
  - `RedisSessionStore` (`ISessionStore`, shared revocation authority)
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
3. Session governance revokes a second browser session; its Redis-backed
   authentication state is rejected on both replicas.
4. Logout (`/oauth2/end_session`) invalidates both replicas (`/oauth2/authorize`
   returns redirect to `/login` on both replicas).
5. Disposable user registration -> TOTP MFA setup + verify -> MFA login
   (`mfa_pending` blocks `/oauth2/authorize` on the other replica) ->
   `/oauth2/mfa/verify` elevates session (`amr: ["pwd", "mfa"]`) -> follow-up
   silent `/oauth2/authorize` succeeds across replicas.
6. Failed `client_credentials` token requests distributed across replicas hit HTTP
   `429 Too Many Requests`.

## Usage

This runner is destructive: it drops a dedicated Postgres database and flushes a
dedicated Redis logical DB. It has **no shared-development defaults**. The
container names, database namespace, Redis DB, and an exact confirmation of the
destructive scope must all be supplied explicitly. Validation happens before
Docker is invoked; missing or mismatched scope fails without touching data.

Start disposable infrastructure (or use equivalent job-owned CI containers):

```bash
docker run -d --name fulla-multi-replica-e2e-pg \
  -e POSTGRES_USER=fulla_user -e POSTGRES_PASSWORD=123456 \
  -e POSTGRES_DB=postgres -p 55432:5432 postgres:17-alpine
docker run -d --name fulla-multi-replica-e2e-redis \
  -p 56379:6379 redis:7-alpine --requirepass 123456
```

Run with the exact scope acknowledgement:

```bash
PG_CONTAINER=fulla-multi-replica-e2e-pg \
PG_DATABASE=fulla_multi_replica_e2e \
REDIS_CONTAINER=fulla-multi-replica-e2e-redis \
REDIS_DB=1 \
MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE='DROP DATABASE fulla_multi_replica_e2e ON fulla-multi-replica-e2e-pg; FLUSHDB 1 ON fulla-multi-replica-e2e-redis' \
  bash tests/e2e/multi-replica/run-e2e.sh
```

`PG_DATABASE` must stay in the reserved `fulla_multi_replica_e2e[_<suffix>]`
namespace, and `REDIS_DB` must be `1`–`15`; Redis DB `0` is never selected or
flushed. The confirmation value must exactly match:

```text
DROP DATABASE <PG_DATABASE> ON <PG_CONTAINER>; FLUSHDB <REDIS_DB> ON <REDIS_CONTAINER>
```

To validate the guard without a server binary, Docker, or any data changes,
append `--validate` to the same environment assignment, for example:

```bash
PG_CONTAINER=fulla-multi-replica-e2e-pg \
PG_DATABASE=fulla_multi_replica_e2e \
REDIS_CONTAINER=fulla-multi-replica-e2e-redis REDIS_DB=1 \
MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE='DROP DATABASE fulla_multi_replica_e2e ON fulla-multi-replica-e2e-pg; FLUSHDB 1 ON fulla-multi-replica-e2e-redis' \
  bash tests/e2e/multi-replica/run-e2e.sh --validate
```

Infrastructure containers are not removed by the runner. Remove only the
disposable containers after the run:

```bash
docker rm -f fulla-multi-replica-e2e-pg fulla-multi-replica-e2e-redis
```

### Overrides

| Variable | Required | Default | Meaning |
|---|---|---|---|
| `FULLA_SERVER_BIN` | no | auto-detect release/Debug builds | server binary under test |
| `PG_CONTAINER` | yes | none | dedicated/job-owned Postgres container |
| `PG_DATABASE` | yes | none | reserved E2E database name; dropped and recreated |
| `PG_PORT` | no | `55432` | host-published Postgres port used by replicas |
| `REDIS_CONTAINER` | yes | none | dedicated/job-owned Redis container |
| `REDIS_DB` | yes | none | dedicated nonzero Redis logical DB; flushed |
| `REDIS_PORT` | no | `56379` | host-published Redis port used by replicas |
| `REDIS_PASS` | no | `123456` | Redis password |
| `MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE` | yes | none | exact acknowledgement naming both destructive targets |
| `NGINX_CONTAINER` | no | `fulla-nginx-e2e` | disposable proxy container (Docker nginx path) |
| `NGINX_IMAGE` | no | `nginx:stable-alpine` | proxy image |
| `NGINX_PORT` | no | `5555` | proxy port; advanced if occupied |
| `REPLICA1_PORT` / `REPLICA2_PORT` | no | `5556` / `5557` | replica listener ports |
| `FULLA_RATE_LIMIT_MAX_FAILURES` | no | `4` | shared failure-limit threshold |
| `KEEP_STACK` | no | unset | retain proxy container and logs for debugging |

An isolated CI job may explicitly opt in its job-owned containers even when they
use generic names such as `fulla-model-pg` and `fulla-diag-redis`. For example,
set `PG_DATABASE=fulla_multi_replica_e2e_ci`, `REDIS_DB=1`, and use the matching
exact confirmation string. Never point these variables at shared development
containers or databases.

### Routing assertions

nginx's `X-Upstream-Addr` is `$upstream_addr`: normally one `host:port`, or a
comma-separated retry chain. `smoke.py` records the final responder and requires
MFA pending/elevation requests and rate-limit failures to be observed on
different upstreams. Probes are bounded but do not assume a particular
round-robin parity or request ordering.
