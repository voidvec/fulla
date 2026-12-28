---
title: Webhooks
description: Audit event webhook subscriptions, HMAC-SHA256 signing contract, replay protection, retry schedule, SSRF safeguards, and retention.
---

# Audit Event Webhooks

Fulla can asynchronously push persisted `audit_logs` events (`audit_events::kAllEvents`) over HTTPS to external webhook receivers. Webhook dispatch hooks into Postgres audit persistence (`AuditLogger::setRecordedListener`); it does not fire when running in `storage_type: memory`.

---

## 1. Admin API & RBAC Scopes

| Method | Path | Required Scope | Notes |
| --- | --- | --- | --- |
| `GET` | `/api/admin/webhooks` | `webhooks:read` | Lists subscriptions (`secret_set` bool only; never echoes plaintext `secret`). |
| `GET` | `/api/admin/webhooks/{webhookId}` | `webhooks:read` | Fetches one subscription without `secret`. |
| `POST` | `/api/admin/webhooks` | `webhooks:write` | Creates a subscription; returns `whsec_<64 hex>` once in `secret`. |
| `PUT` | `/api/admin/webhooks/{webhookId}` | `webhooks:write` | Updates `endpoint_url`; omitted `events`, `description`, or `enabled` preserve stored values. Pass `events: []` explicitly to subscribe to all events. |
| `POST` | `/api/admin/webhooks/{webhookId}/rotate-secret` | `webhooks:write` | Rotates the signing secret and returns the new `whsec_<64 hex>` once. |
| `DELETE` | `/api/admin/webhooks/{webhookId}` | `webhooks:write` | Deletes the subscription and **cascade-deletes** its `webhook_deliveries` rows. |

Both `webhooks:read` and `webhooks:write` are implied by the `admin` super-permission (`V046__webhook_subscriptions.sql`). Delegated admin roles with `roles:read`/`roles:write` cannot register wildcard webhooks to read the audit stream unless explicitly granted `webhooks:*`.

### Event Filtering (`events`)

- Allowed values belong strictly to the closed audit event vocabulary (`audit_events::kAllEvents`, defined in `libs/common/include/fulla/common/observability/AuditActions.h`).
- Unknown event names are rejected with `400 VALIDATION_FORMAT_ERROR`.
- On `POST`, omitting `events` or passing `events: []` subscribes to **all** audit events.
- On `PUT`, omitting `events`, `description`, or `enabled` keeps the existing stored values; pass `events: []` explicitly to widen a subscription to all events.
- If a stored `webhook_subscriptions.events` row cannot be parsed losslessly (corrupted JSON), Fulla fails closed by skipping that subscription rather than widening it to all events.

---

## 2. Receiver Wire Contract & Signature Verification

Each delivery sends an `HTTP POST` request with `Content-Type: application/json` and four headers:

| Header | Format | Purpose |
| --- | --- | --- |
| `X-Fulla-Timestamp` | Unix epoch seconds (integer string) | Replay window check and signed prefix. |
| `X-Fulla-Signature` | `sha256=<lowercase hex>` | HMAC-SHA256 over `"<timestamp>.<rawBody>"` keyed with `secret`. |
| `X-Fulla-Event` | Audit event name (e.g. `login_success`) | Event type for receiver routing before parsing JSON. |
| `X-Fulla-Delivery` | Unique event delivery ID (e.g. UUID / `evt_...`) | Idempotency / deduplication key (unchanged across retries of the same event). |

### Payload Schema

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

### Verification Recipe (Receiver Side)

1. Reject requests missing `X-Fulla-Timestamp` or `X-Fulla-Signature`, or whose timestamp skew exceeds your tolerance window (recommended: `|now - timestamp| <= 300` seconds).
2. Read the **exact raw request bytes** before JSON parsing/re-serialization.
3. Construct `signed_payload = f"{timestamp}.{raw_body}"` and compute `expected = "sha256=" + hmac_sha256_hex(secret, signed_payload)`.
4. Compare `expected` and `X-Fulla-Signature` using a constant-time equality function (`hmac.compare_digest` / `crypto.timingSafeEqual`).
5. Deduplicate on `X-Fulla-Delivery` to absorb at-least-once retries, and respond `2xx` within `10s`.

Example in Python:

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

### Secret Format & Rotation (`whsec_`)

- Secrets are generated server-side as `whsec_` followed by 64 lowercase hexadecimal characters (`32` CSPRNG bytes).
- The full plaintext `secret` is included in the response **only** on `POST /api/admin/webhooks` (`201`) and `POST /api/admin/webhooks/{id}/rotate-secret` (`200`). All `GET` / `PUT` responses expose `secret_set: true` only.
- Calling `rotate-secret` replaces the stored secret immediately and refreshes the delivery service snapshot.

---

## 3. Retry Schedule, Recovery & Retention

- **At-least-once delivery**: `processDueRetries` claims rows atomically with `UPDATE ... RETURNING` + `FOR UPDATE SKIP LOCKED` (`pending` → `delivering`, reclaiming stale `delivering` rows older than `300s`).
- **Backoff schedule** (`1m` / `5m` / `30m`, dead after 3 retries):
  - Initial attempt fails (attempt 1): `status = 'pending'`, retry in **60s**.
  - Retry 1 fails (attempt 2): `status = 'pending'`, retry in **300s** (5m).
  - Retry 2 fails (attempt 3): `status = 'pending'`, retry in **1800s** (30m).
  - Retry 3 fails (attempt 4): `status = 'dead'`, `next_attempt_at = NULL`.
- Transient subscription-lookup errors release the claim back to `pending` rather than marking deliveries `dead`.
- **Retention**: A periodic cleanup job deletes terminal `delivered` and `dead` rows from `webhook_deliveries` older than `custom_config.webhooks.delivery_retention_days` (default: `30` days; set `0` to disable automatic pruning). Deleting a subscription via `DELETE /api/admin/webhooks/{webhookId}` cascades its delivery history.

---

## 4. Security & SSRF Safeguards

- Subscriptions must use `https://` without whitespace, control characters, or URL userinfo (`@`).
- By default (`custom_config.webhooks.allow_private_targets = false`), Fulla blocks `localhost`, `*.localhost`, `*.local`, loopback (`127.0.0.0/8`, `::1`), RFC 1918 private networks (`10/8`, `172.16/12`, `192.168/16`), link-local / cloud metadata (`169.254.0.0/16`, `fe80::/10`), CGNAT (`100.64.0.0/10`), ULA (`fc00::/7`), the benchmarking range `198.18.0.0/15`, unspecified (`0.0.0.0/8`, `::`), and multicast/reserved ranges.
- DNS resolution is checked both on subscription registration/update (when resolvable) and **re-validated on every outbound delivery attempt** (mitigating DNS rebinding). If resolution fails or returns a private IP on delivery, the attempt fails closed without sending an HTTP request.
- **Fake-IP DNS proxies (#579)**: transparent-proxy tooling (Clash, Surge, sing-box and friends) in fake-IP mode resolves EVERY hostname into a synthetic address inside `198.18.0.0/15`. A fulla server running behind such a proxy therefore rejects every webhook target — including perfectly legitimate public receivers — with the delivery error `blocked target URL: private or reserved target address`. Diagnosis: resolve the receiver hostname from the fulla host (`getent hosts <host>` / `nslookup`); if it answers `198.18.x.x` or `198.19.x.x`, the fake-IP pool is the cause, not the receiver. Remedies: exclude the receiver domain from the proxy's fake-IP pool, or run fulla's egress outside the transparent-proxy namespace. The guard is fail-closed by design — `allow_private_targets: true` is the wrong remedy here (it would also expose real private targets).
- On-premise receivers reachable only via private networks can opt in explicitly:

```json
"webhooks": {
  "allow_private_targets": true,
  "delivery_retention_days": 30
}
```
