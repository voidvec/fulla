# High Availability (HA), Backup, and Isolated Restore Runbook

This guide covers **P3-5 (H1 / H2 / H3)** for running Fulla across 2+ stateless non-sticky replicas with fail-closed HA guards, bounded PostgreSQL connection pools, out-of-process logical backups, and isolated restore drills.

---

## 1. Explicit HA Profile (`FULLA_HA_MODE=true`)

Single-node local/dev defaults remain unchanged (`ha.enabled=false`). Enabling HA mode (`FULLA_HA_MODE=true` or Helm `ha.enabled=true`) enforces **fail-closed** checks at three layers:

1. **Helm template time** (`deploy/helm/fulla/templates/_helpers.tpl`):
   - External PostgreSQL (`postgresql.enabled=false`) and external Redis (`redis.enabled=false`) are mandatory. In-chart single-instance PG/Redis are demo-only and never qualify as data-tier HA.
   - Shared persistent signing key Secret (`backend.jwtKey.existingSecret`) is mandatory.
   - `backend.autoMigrate=false` is mandatory (schema migrations run exclusively via the single Helm `migration-job.yaml` hook Job).
   - Minimum 2 replicas (`backend.replicaCount >= 2` or `backend.autoscaling.minReplicas >= 2`).
   - Total DB connection budget check: `maxReplicas * backend.dbPoolSize <= ha.dbMaxConnectionsBudget`.
   - `backend.podDisruptionBudget.minAvailable` and `maxUnavailable` are mutually exclusive; when `backend.autoscaling.enabled=true`, `Deployment` omits `spec.replicas` so upgrades do not fight HPA.
2. **Server startup (`ConfigManager::validate`)**:
   - Validates pure configuration invariants (safe for both the HTTP server and `fulla-server --migrate-only`):
     - `storage_type != memory`
     - `FULLA_SESSION_STORE=redis`
     - `FULLA_SHARED_STATE_BACKEND=redis`
     - Non-empty default `redis_clients` host
     - Persistent signing key declared (`FULLA_JWT_KEY_PATH` / `FULLA_SIGNING_KEY` / `oidc.signing_key_path` / `oidc.signing_keystore_dir`)
     - `FULLA_AUTO_MIGRATE != true`
     - `FULLA_DB_POOL_SIZE` and `FULLA_REDIS_POOL_SIZE` in `1..64`
3. **Kubernetes Readiness Probe (`GET /health/ready`)**:
   - In HA mode, `storage_type == memory` or an unconfigured/unreachable Redis client returns **HTTP 503** instead of falling back to 200.

### Rate-Limiting Responsibilities in HA
- **Global authentication failure lockout & throttling**: enforced cluster-wide via `RedisFailureRateLimiter` (`FULLA_SHARED_STATE_BACKEND=redis`).
- **Drogon `Hodor` plugin**: acts solely as a per-pod local DoS flood shield and does not replace Redis global auth rate limiting.

### Deploying HA with Helm
Start from [values-ha.yaml](../../deploy/helm/fulla/values-ha.yaml):

```bash
helm upgrade --install fulla deploy/helm/fulla \
  -f deploy/helm/fulla/values-ha.yaml \
  --set externalDatabase.host=pg-primary.db.svc.cluster.local \
  --set externalRedis.host=redis-master.cache.svc.cluster.local \
  --set backend.jwtKey.existingSecret=fulla-jwt-signing-key \
  --set secrets.existingSecret=fulla-prod-secrets
```

For multi-release namespaces (e.g., an isolated restore verification deployment in the same namespace), disable the legacy alias Service:

```bash
--set backend.legacyAliasService.enabled=false
```

---

## 2. Local 2-Replica Non-Sticky HA Drill

[deploy/docker/docker-compose.ha.yml](../../deploy/docker/docker-compose.ha.yml) launches two `fulla-backend` replicas behind a strict round-robin Nginx load balancer ([nginx-ha.conf](../../deploy/docker/nginx-ha.conf), no `ip_hash`, no sticky cookies), sharing PostgreSQL 17, Redis 7, and a read-only RSA PEM key:

```bash
openssl genrsa -out /tmp/fulla-ha-signing.pem 2048
FULLA_HA_KEY_FILE=/tmp/fulla-ha-signing.pem \
  docker compose -f deploy/docker/docker-compose.ha.yml up --build
```

Inspect `X-Upstream-Addr` response headers across consecutive login, consent, MFA, token refresh, and session revocation calls to confirm requests alternate across both replicas with zero protocol errors.

---

## 3. Out-of-Process Logical Backups (H2)

Backups run outside the Fulla application process via [scripts/ops/backup-postgres.sh](../../scripts/ops/backup-postgres.sh) or the optional Helm CronJob (`backup.enabled=true` in [backup-cronjob.yaml](../../deploy/helm/fulla/templates/backup-cronjob.yaml)):

- **Format**: `pg_dump --format=custom --no-owner --no-privileges --compress=6` + `SHA256SUMS` + `backup-manifest.json`.
- **Scope note**: Logical `pg_dump` snapshots are point-in-time at dump start, **not** continuous WAL/PITR archives.
- **Encryption**: Native S3/MinIO server-side encryption (`--sse AES256` or `--sse aws:kms`) plus optional client-side AEAD encryption via `age` (`--age-recipient`). Bare unauthenticated `openssl enc` modes are intentionally not used.
- **Least privilege**: Operators provision the S3/MinIO bucket and IAM credentials out-of-band; neither the script nor the CronJob creates buckets or modifies bucket ACLs.

Example MinIO / S3 run:

```bash
PGHOST=pg.internal PGUSER=fulla_backup PGDATABASE=fulla_db PGPASSWORD=... \
  ./scripts/ops/backup-postgres.sh \
  --s3-bucket fulla-prod-backups \
  --s3-prefix fulla-backups \
  --sse AES256 \
  --retention-count 14
```

---

## 4. Isolated Empty-Database Restore & Anti-Resurrection Checklist (H3)

Use [scripts/ops/restore-postgres.sh](../../scripts/ops/restore-postgres.sh) against a **newly created empty database**:

```bash
createdb -h pg-drill.internal -U fulla_user fulla_restore_drill

PGHOST=pg-drill.internal PGUSER=fulla_user PGPASSWORD=... \
  ./scripts/ops/restore-postgres.sh \
  --target-db fulla_restore_drill \
  --from-s3 s3://fulla-prod-backups/fulla-backups/20261215T020000Z
```

Safety guarantees enforced by the script:
1. Refuses to run if `public` schema contains any existing tables (`COUNT(*) != 0`).
2. Never drops databases, volumes, or Redis data.
3. Verifies `SHA256SUMS` before executing `pg_restore --single-transaction --exit-on-error`.
4. Prints `schema_migrations` version, core table row counts, and measured RTO in seconds.

### Mandatory Post-Restore Redis & Key Hygiene (Preventing Credential Resurrection)
When restoring PostgreSQL to an earlier snapshot:
1. **NEVER restore an old Redis RDB/AOF snapshot over a live cluster or reuse stale cache keys** — doing so can resurrect revoked refresh tokens, revoked access tokens, or expired sessions.
2. Point the restored Fulla deployment at a **fresh/empty Redis instance or isolated Redis DB/namespace**:
   - Active user sessions are invalidated cleanly (users re-authenticate).
   - Token L2 caches cold-start from the authoritative restored PostgreSQL tables.
   - Replay caches (JTI / PAR / consent nonces) start clean while short-lived in-flight flows naturally expire.
3. Verify `FULLA_ISSUER` and the mounted signing keyset (and historical Vault decryption keys once K2 is enabled) match the restored database before opening ingress traffic.
