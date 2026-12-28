---
title: Webhooks
description: 审计事件 Webhook 订阅、HMAC-SHA256 签名与防重放契约、退避重试策略、SSRF 防护与数据保留策略。
---

# 审计事件 Webhooks

Fulla 支持将已持久化到 Postgres `audit_logs` 的审计事件（`audit_events::kAllEvents`）通过 HTTPS 异步推送至外部 Webhook 接收端。Webhook 派发挂载在 Postgres 审计持久化回调（`AuditLogger::setRecordedListener`）之后，在 `storage_type: memory` 模式下不会触发。

---

## 1. 管理端点与 RBAC 权限作用域

| 方法 | 路径 | 所需 Scope | 说明 |
| --- | --- | --- | --- |
| `GET` | `/api/admin/webhooks` | `webhooks:read` | 列出所有订阅（仅返回 `secret_set` 布尔值，不回显明文 `secret`）。 |
| `GET` | `/api/admin/webhooks/{webhookId}` | `webhooks:read` | 查询单个订阅详情（不含明文 `secret`）。 |
| `POST` | `/api/admin/webhooks` | `webhooks:write` | 创建订阅；服务端生成 `whsec_<64 hex>` 并在本次响应中返回一次明文 `secret`。 |
| `PUT` | `/api/admin/webhooks/{webhookId}` | `webhooks:write` | 更新 `endpoint_url`；省略 `events`、`description` 或 `enabled` 时保留原值，显式传入 `events: []` 才会订阅全量事件。 |
| `POST` | `/api/admin/webhooks/{webhookId}/rotate-secret` | `webhooks:write` | 轮换签名密钥，并在本次响应中返回一次新 `whsec_<64 hex>`。 |
| `DELETE` | `/api/admin/webhooks/{webhookId}` | `webhooks:write` | 删除订阅，并**级联删除**其 `webhook_deliveries` 投递历史记录。 |

`webhooks:read` 与 `webhooks:write` 在 `V046__webhook_subscriptions.sql` 中初始化并由 `admin` 超级权限隐含授予。仅拥有 `roles:read` / `roles:write` 的委托管理员默认无法注册或查看 Webhook，防止通过通配 Webhook 旁路读取审计流。

### 事件过滤规则（`events`）

- 所有过滤项必须属于封闭审计事件集合（`audit_events::kAllEvents`，定义于 `libs/common/include/fulla/common/observability/AuditActions.h`）。
- 未知事件名会被 `400 VALIDATION_FORMAT_ERROR` 拒绝。
- `POST` 创建时省略 `events` 或传入 `events: []` 表示订阅**全量**审计事件。
- `PUT` 更新时若省略 `events`、`description` 或 `enabled`，服务端会从已有记录保留原值；如需切换为全量订阅需显式传入 `events: []`。
- 若数据库中存储的 `events` JSON 损坏或无法无损解析，Fulla 采用 fail-closed 策略直接跳过该订阅，绝不回退成全量放行。

---

## 2. 接收端协议契约与签名校验

每次投递以 `HTTP POST` + `Content-Type: application/json` 发送，携带以下 4 个请求头：

| 请求头 | 格式 | 用途 |
| --- | --- | --- |
| `X-Fulla-Timestamp` | Unix 秒级时间戳整数字符串 | 时间窗防重放校验与签名前缀。 |
| `X-Fulla-Signature` | `sha256=<小写十六进制>` | 使用订阅 `secret` 对 `"<timestamp>.<rawBody>"` 计算的 HMAC-SHA256。 |
| `X-Fulla-Event` | 审计事件名（如 `login_success`） | 接收端在解析 JSON 前识别事件类型。 |
| `X-Fulla-Delivery` | 唯一事件投递 ID（UUID / `evt_...`） | 幂等/去重键（同一事件在重试时保持不变）。 |

### 请求体格式

```json
{
  "id": "b7f9c2a1-...",
  "event": "login_success",
  "timestamp": 1764384000,
  "outcome": "success",
  "actor": { "type": "user", "id": "sub-123" },
  "target": { "type": "session", "id": "sess-456" },
  "org_id": "12",
  "request_id": "req-789",
  "details": {}
}
```

### 接收端验签步骤

1. 校验请求头包含 `X-Fulla-Timestamp` 与 `X-Fulla-Signature`，且时间偏差在可接受窗口内（推荐 `|now - timestamp| <= 300` 秒）。
2. 在反序列化或重新格式化 JSON 之前读取**原始请求体字节流**。
3. 拼接 `signed_payload = f"{timestamp}.{raw_body}"` 并计算 `expected = "sha256=" + hmac_sha256_hex(secret, signed_payload)`。
4. 使用恒定时间比较函数（如 `hmac.compare_digest` / `crypto.timingSafeEqual`）比对 `expected` 与 `X-Fulla-Signature`。
5. 按 `X-Fulla-Delivery` 做幂等去重，并在 `10s` 内返回 `2xx`。

Python 校验示例：

```python
import hashlib, hmac, time

def verify_fulla_webhook(secret: str, raw_body: bytes, ts_header: str, sig_header: str, tolerance_sec: int = 300) -> bool:
    try:
        ts = int(ts_header)
    except ValueError:
        return False
    if abs(time.time() - ts) > tolerance_sec:
        return False
    signed = f"{ts}.".encode("utf-8") + raw_body
    expected = "sha256=" + hmac.new(secret.encode("utf-8"), signed, hashlib.sha256).hexdigest()
    return hmac.compare_digest(expected, sig_header)
```

### 密钥格式与轮换（`whsec_`）

- 密钥由服务端 CSPRNG 生成，格式为 `whsec_` + 64 位小写十六进制字符（32 字节随机数）。
- 明文 `secret` **仅**在 `POST /api/admin/webhooks`（`201`）与 `POST /api/admin/webhooks/{id}/rotate-secret`（`200`）响应中返回一次；后续 `GET`/`PUT` 仅返回 `secret_set: true`。
- 调用 `rotate-secret` 后新密钥立即生效并刷新投递服务内存快照。

---

## 3. 重试调度、故障恢复与数据保留

- **至少一次（At-least-once）投递**：`processDueRetries` 使用 `UPDATE ... RETURNING` + `FOR UPDATE SKIP LOCKED` 原子认领到期任务（`pending` → `delivering`，超过 `300s` 未完成的心跳滞留任务可被重新接管）。
- **指数退避节奏**（`1m` / `5m` / `30m`，3 次重试后标为 `dead`）：
  - 首次投递失败（第 1 次尝试）：`status = 'pending'`，**60 秒**后重试。
  - 第 1 次重试失败（第 2 次尝试）：`status = 'pending'`，**300 秒**（5 分钟）后重试。
  - 第 2 次重试失败（第 3 次尝试）：`status = 'pending'`，**1800 秒**（30 分钟）后重试。
  - 第 3 次重试失败（第 4 次尝试）：标记为终态 `status = 'dead'`，`next_attempt_at = NULL`。
- 若遇到数据库瞬时查询失败，`refreshSubscriptions` 保留上一次健康快照，认领到的投递在无法确认订阅状态时释放回 `pending`，不会误杀恢复中的待重试记录。
- **投递记录保留**：后台清理定时器按 `custom_config.webhooks.delivery_retention_days`（默认 `30` 天，设为 `0` 可关闭自动清理）定期清理 `delivered` / `dead` 终态记录。删除订阅时会级联删除其关联投递记录。

---

## 4. 安全与 SSRF 防护

- 订阅目标强制要求 `https://`，禁止空白符、控制字符及 URL 用户信息段（`@`）。
- 默认策略（`custom_config.webhooks.allow_private_targets = false`）拒绝 `localhost`、`*.localhost`、`*.local`、回环地址（`127.0.0.0/8`、`::1`）、RFC 1918 内网（`10/8`、`172.16/12`、`192.168/16`）、链路本地 / 云元数据地址（`169.254.0.0/16`、`fe80::/10`）、CGNAT（`100.64.0.0/10`）、ULA（`fc00::/7`）、基准测试网段 `198.18.0.0/15`、未指定地址（`0.0.0.0/8`、`::`）及组播/保留网段。
- 除注册/更新时校外网解析外，**每次实际发送前均重新执行 DNS 解析与 IP 校验**（缓解 DNS Rebinding）；解析失败或命中私网 IP 时拒绝发包并记录失败重试。
- **Fake-IP DNS 代理（#579）**：透明代理工具（Clash、Surge、sing-box 等）在 fake-IP 模式下会把**所有**域名解析为 `198.18.0.0/15` 内的合成地址。运行在此类代理之后的 fulla 会因此拒绝所有 webhook 目标——包括完全合法的公网接收端——并报投递错误 `blocked target URL: private or reserved target address`。诊断方法：在 fulla 宿主机上解析接收端域名（`getent hosts <host>` / `nslookup`）；若返回 `198.18.x.x` 或 `198.19.x.x`，根因是 fake-IP 地址池而非接收端。处置方式：把接收端域名从代理的 fake-IP 池排除，或让 fulla 的出站流量绕开透明代理。防护按设计 fail-closed——此场景开 `allow_private_targets: true` 是错误处置（它会同时放行真正的私网目标）。
- 如确需投递到内网接收端，可在 `custom_config` 中显式开启：

```json
"webhooks": {
  "allow_private_targets": true,
  "delivery_retention_days": 30
}
```
