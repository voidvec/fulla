# 高可用（HA）、定时备份与隔离恢复手册

本文档说明 Fulla **P3-5（H1 / H2 / H3）** 的多副本无粘性高可用部署、Fail-Closed 门禁、可控数据库连接池预算、应用外逻辑备份与隔离空库恢复操作规范。

---

## 1. 显式高可用模式（`FULLA_HA_MODE=true`）

单机开发与测试默认配置保持不变（`ha.enabled=false`）。显式启用高可用模式（`FULLA_HA_MODE=true` 或 Helm `ha.enabled=true`）将在三个层面执行 **Fail-Closed** 检查：

1. **Helm 模板渲染阶段**（`deploy/helm/fulla/templates/_helpers.tpl`）：
   - 必须使用外置 PostgreSQL（`postgresql.enabled=false`）与外置 Redis（`redis.enabled=false`）。Chart 内置单实例数据库/Redis 仅用于本地演示，不构成数据层高可用。
   - 必须配置共享持久化 JWT 签名密钥 Secret（`backend.jwtKey.existingSecret`）。
   - 必须关闭 Pod 自动迁移（`backend.autoMigrate=false`），统一通过单次执行的 Helm `migration-job.yaml` Hook Job 完成数据库迁移。
   - 至少部署 2 个后端副本（`backend.replicaCount >= 2` 或 `backend.autoscaling.minReplicas >= 2`）。
   - 总数据库连接预算硬校验：`maxReplicas * backend.dbPoolSize <= ha.dbMaxConnectionsBudget`。
   - `backend.podDisruptionBudget.minAvailable` 与 `maxUnavailable` 互斥；启用 `backend.autoscaling.enabled=true` 时，Deployment 省略固定 `spec.replicas` 以免与 HPA 冲突。
2. **服务端启动阶段（`ConfigManager::validate`）**：
   - 校验纯配置不变量（同时兼容 HTTP 主进程与 `fulla-server --migrate-only` 迁移任务）：
     - `storage_type != memory`
     - `FULLA_SESSION_STORE=redis`
     - `FULLA_SHARED_STATE_BACKEND=redis`
     - 已配置非空的默认 `redis_clients` 主机地址
     - 已声明持久化签名密钥来源（`FULLA_JWT_KEY_PATH` / `FULLA_SIGNING_KEY` / `oidc.signing_key_path` / `oidc.signing_keystore_dir`）
     - `FULLA_AUTO_MIGRATE != true`
     - `FULLA_DB_POOL_SIZE` 与 `FULLA_REDIS_POOL_SIZE` 位于 `1..64` 范围内
3. **Kubernetes Readiness 探针（`GET /health/ready`）**：
   - 高可用模式下，若 `storage_type == memory` 或 Redis 未配置/不可达，探针一律返回 **HTTP 503** 摘除流量，绝不降级放行。

### 高可用模式下的限流职责划分
- **全局认证失败锁定与限流**：由 `RedisFailureRateLimiter`（`FULLA_SHARED_STATE_BACKEND=redis`）跨副本全局强制执行。
- **Drogon `Hodor` 插件**：仅作为单 Pod 进程内防洪保护，不替代 Redis 全局限流。

### 使用 Helm 部署高可用集群
基于 `deploy/helm/fulla/values-ha.yaml` 启动部署：

```bash
helm upgrade --install fulla deploy/helm/fulla \
  -f deploy/helm/fulla/values-ha.yaml \
  --set externalDatabase.host=pg-primary.db.svc.cluster.local \
  --set externalRedis.host=redis-master.cache.svc.cluster.local \
  --set backend.jwtKey.existingSecret=fulla-jwt-signing-key \
  --set secrets.existingSecret=fulla-prod-secrets
```

若在同一 Namespace 中部署多个 Release（例如隔离恢复演练），可关闭固定别名 Service `fulla-backend`：

```bash
--set backend.legacyAliasService.enabled=false
```

---

## 2. 本地 2 副本无粘性高可用演练

`deploy/docker/docker-compose.ha.yml` 在严格轮询的 Nginx 负载均衡（`deploy/docker/nginx-ha.conf`，无 `ip_hash`、无 sticky cookie）之后运行 2 个 `fulla-backend` 副本，共享 PostgreSQL 17、Redis 7 与只读挂载的 RSA 签名密钥：

```bash
openssl genrsa -out /tmp/fulla-ha-signing.pem 2048
FULLA_HA_KEY_FILE=/tmp/fulla-ha-signing.pem \
  docker compose -f deploy/docker/docker-compose.ha.yml up --build
```

通过检查响应头 `X-Upstream-Addr` 可确认同一登录、同意、MFA、刷新与撤销流程中的连续请求在两个副本间交替分发且协议错误为 0。

---

## 3. 应用外定时逻辑备份（H2）

备份任务在 Fulla 主进程之外运行，通过 `scripts/ops/backup-postgres.sh` 或可选的 Helm CronJob（在 `deploy/helm/fulla/templates/backup-cronjob.yaml` 中设置 `backup.enabled=true`）执行：

- **备份格式**：`pg_dump --format=custom --no-owner --no-privileges --compress=6` + `SHA256SUMS` + `backup-manifest.json`。
- **范围说明**：逻辑 `pg_dump` 为备份开始时刻的一致性快照，**并非**连续 WAL / PITR 归档。
- **加密方式**：原生支持 S3/MinIO 服务端加密（`--sse AES256` 或 `--sse aws:kms`），并支持可选的现代 AEAD 客户端加密工具 `age`（`--age-recipient`）；禁止使用无认证的裸 `openssl enc` 模式。
- **最小权限原则**：对象存储 Bucket 与 IAM 权限由运维预先配置，脚本与 CronJob 绝不自动创建 Bucket 或修改其权限策略。

MinIO / S3 备份示例：

```bash
PGHOST=pg.internal PGUSER=fulla_backup PGDATABASE=fulla_db PGPASSWORD=... \
  ./scripts/ops/backup-postgres.sh \
  --s3-bucket fulla-prod-backups \
  --s3-prefix fulla-backups \
  --sse AES256 \
  --retention-count 14
```

---

## 4. 隔离空库恢复演练与防凭据复活清单（H3）

使用 `scripts/ops/restore-postgres.sh` 向**新建的空数据库**执行恢复演练：

```bash
createdb -h pg-drill.internal -U fulla_user fulla_restore_drill

PGHOST=pg-drill.internal PGUSER=fulla_user PGPASSWORD=... \
  ./scripts/ops/restore-postgres.sh \
  --target-db fulla_restore_drill \
  --from-s3 s3://fulla-prod-backups/fulla-backups/20261215T020000Z
```

脚本内置强制安全闸门：
1. 若目标库 `public` schema 包含任意已有表（`COUNT(*) != 0`），立即拒绝执行。
2. 绝不删除已有数据库、持久化卷或 Redis 数据。
3. 执行 `pg_restore --single-transaction --exit-on-error` 前强制校验 `SHA256SUMS`。
4. 恢复完成后输出 `schema_migrations` 版本、核心表行数与实测 RTO（秒）。

### 恢复后 Redis 与密钥防凭据复活红线
当 PostgreSQL 回滚到历史快照时，必须遵守以下安全规范：
1. **严禁将旧 Redis RDB/AOF 快照回灌到线上集群或复用陈旧缓存键**——否则会导致已撤销的 Refresh Token、Access Token 或会话重新生效（凭据复活）。
2. 将恢复后的 Fulla 实例指向**全新的空 Redis 实例或隔离命名空间**：
   - 活跃用户会话被安全作废，用户重新认证；
   - Token L2 缓存从恢复后的权威 PostgreSQL 冷启动回源；
   - JTI / PAR / Consent 防重放缓存从空态安全重建。
3. 开放入口流量前，核对 `FULLA_ISSUER` 及挂载的签名密钥集（以及启用 K2 后的 Vault 历史解密密钥版本）与恢复库一致。
