# OAuth2 Observability Design

The system provides Prometheus metrics through the IMetrics adapter and structured, context-aware metric logs for monitoring and troubleshooting.

## 1. Prometheus Metrics

The PromExporter plugin exposes registered collectors at `/metrics`. The IMetrics adapter (`DrogonMetrics`) registers counter and gauge collectors lazily on first use, so they are exported without configuration. It does not convert `[METRIC]` log lines into Prometheus series.

### 1.1 Metric List

The bounded cache counter has a fixed label whitelist. The four official configurations pre-register it, and it is updated independently of the INFO log level:

| Metric | Type | Labels | Description |
|----------|------|--------------|------|
| `fulla_cache_total` | Counter | `repo`, `outcome` | Cache lookup outcomes; `repo` is `token`, `client`, or `owner_status`; `outcome` is `hit`, `miss`, or `error`. At most nine series; no user, client ID or token labels. |

Custom configurations must add this collector to the existing `drogon::plugin::PromExporter` configuration:

```json
{"path":"/metrics","collectors":[{"name":"fulla_cache_total","help":"Cache lookup outcomes","type":"counter","labels":["repo","outcome"]}]}
```

Preserve any other configured collectors. A missing or incompatible collector leaves authentication operational but does not export this counter. Non-whitelisted label values and invalid increments are rejected without creating series. The Gauge API never registers or mutates `fulla_cache_total`: `setGauge` with that name is a no-op in every collector state (missing, counter, or gauge), so a misconfigured deployment cannot create a gauge series for the reserved family.

Other IMetrics counters and gauges are registered lazily and need no configuration:

| Metric | Type | Labels | Description |
|----------|------|--------------|------|
| `oauth2_requests_total` | Counter | `endpoint`, `status` | Total OAuth2 requests |
| `oauth2_login_failures_total` | Counter | `reason` | Login failures |
| `oauth2_introspect_requests_total` | Counter | `client_id` | Total token introspection requests |
| `oauth2_introspect_errors_total` | Counter | `client_id`, `error` | Introspection errors |
| `oauth2_revocation_requests_total` | Counter | `client_id` | Total token revocation requests |
| `oauth2_revocation_errors_total` | Counter | `client_id`, `error` | Revocation errors |
| `oauth2_active_tokens` | Gauge | — | Current estimate of active (unexpired) tokens |
| `fulla_coro_migrated_routes_enabled` | Gauge | — | Coroutine runtime switch state (`1` = migrated dual-mode routes run coroutines, `0` = rolled back to callbacks) |

Generic Counter/Gauge samples reuse a collector only when the complete, case-sensitive label-name set matches its registered schema. Registration order may differ from caller order: values are matched by name and emitted in the registered order. Equal-size different keys or duplicate registered names are rejected without creating tuples or changing existing values; the INFO metric-log path remains independent. This does not change the dedicated cache/latency family rules, label-value policies or business count points.

### 1.2 Bounded Latency Histogram

`DrogonMetrics::observeHistogram` exports `oauth2_latency_seconds` natively when PromExporter is available. Samples are **seconds**, with exactly three labels:

| Label | Allowed values |
|-------|----------------|
| `operation` | `authorize`, `login`, `token`, `introspect`, `revoke` |
| `storage` | `memory`, `postgres`, `redis`, `unknown` |
| `status_class` | `2xx`, `3xx`, `4xx`, `5xx`, `na` |

Finite bucket boundaries are `0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10` seconds. Each tuple exports cumulative `_bucket` samples (including `le="+Inf"`), `_sum` and `_count`, without a rolling window. An observation on a boundary enters that bucket and every larger bucket; zero is valid. There are at most 100 tuples and 1500 exported sample series. Negative/non-finite values, missing/extra labels and values outside the dictionary are rejected before creating series. `unknown` must be passed explicitly; arbitrary values are not mapped to it. Automatic controller timing maps HTTP response codes to `2xx`/`3xx`/`4xx`/`5xx` (or `5xx` for a null response); legacy 3-argument `Metrics::observeLatency` and `OperationTimer` calls emit `status_class="na"`.

The adapter registers and caches its collector lazily on first valid observation (checking reserved suffix conflicts once on registration, with zero exception overhead on steady-state observations), using the existing event loop with no additional threads or rotation timers. Do not pre-register this histogram or its `_bucket`, `_sum` or `_count` names in PromExporter configuration: an external base collector cannot prove the fixed bucket/window policy, and a suffix collector would duplicate emitted names. Detected conflicts suppress observations without overwriting collectors or affecting authentication. Counter/Gauge calls cannot register or mutate these four reserved names. Third-party code must also avoid direct runtime registration of these names; the registry provides no transaction across different names.

The following controller actions automatically attempt one observation when their response callback is first invoked:

| Operation | HTTP action |
|-----------|-------------|
| `authorize` | `GET /oauth2/authorize` |
| `login` | `POST /oauth2/login` |
| `token` | `POST /oauth2/token` |
| `introspect` | `POST /oauth2/introspect` |
| `revoke` | `POST /oauth2/revoke` |

Elapsed time uses a steady clock, from the controller-entry observer to the first response callback. It includes validation failures, asynchronous authentication, rate-limit responses and redirects. It excludes framework rejection before controller entry, network send completion and client round-trip time. A request that never calls its response callback produces no sample. A redirect or MFA challenge completes that HTTP request; it does not represent completion of the user's multi-request sign-in flow. `/login` display, consent, PAR submission, userinfo and other actions are outside this timing scope. `storage` identifies the configured backend, rather than an individual Redis/Postgres operation.

Callback copies share one observation attempt. Repeated callback invocations still forward the original response callback, while adding no further sample. Metrics failures leave the response path operational.

Explicit port observations, legacy `Metrics::observeLatency` calls and `OperationTimer` also share this bounded native histogram. A valid explicit call adds one observation; a scoped timer adds one on destruction. Invalid labels or values do not change native samples, while the original legacy INFO log remains available. Legacy request/login/gauge methods remain log-only; the four legacy client-counter methods also emit the bounded aggregates described below. No production callers of the legacy latency API were found in this repository; external consumers may still use it. Manual calls/timers and automatic controller timing are independent observations: choose one entry point for the same measurement scope to avoid double-counting. This change does not correct the active-token gauge's measurement semantics.

> Adapter metrics emit `[METRIC]` INFO logs independently of native export. The legacy latency entry point retains its single `oauth2_latency_seconds operation=... storage=... val=...` log attempt, including for inputs outside the native dictionary. It uses the shared native helper directly to avoid a second adapter log. Legacy definitions remain in `libs/drogon/include/fulla/drogon/observability/Metrics.h`.

### 1.3 Sample Dashboard Panels (Grafana)

Recommended panels (latency series appear lazily after observations from the actions above):

- **QPS & Error Rate**: `rate(oauth2_requests_total[1m])` vs `rate(oauth2_login_failures_total[1m])`
- **P99 Latency**: `histogram_quantile(0.99, sum by (le, operation, storage, status_class) (rate(oauth2_latency_seconds_bucket[1m])))`
- **Business**: Active tokens trend.

A ready-to-import Grafana dashboard covering QPS, latency percentiles, cache hit rate, and auth errors is shipped at `deploy/observability/grafana-dashboard.json`.

Do not import the same observations again from `[METRIC]` logs into these native families; that would double-count them. Native export works with INFO disabled. PromExporter caches HTTP scrape responses for five seconds, so a scrape can briefly lag the collector snapshot.

### 1.4 Bounded Client Aggregates and Migration

Two additional Counter families provide views without a client-identity label:

| Metric | Labels | Allowed values | Maximum series |
|--------|--------|----------------|----------------|
| `oauth2_client_requests_total` | `operation` | `introspect`, `revoke` | 2 |
| `oauth2_client_errors_total` | `operation`, `error` | same operations; `invalid_client`, `unauthorized_client`, `other` | 6 |

The adapter derives one aggregate increment from each valid emission of the four existing introspection/revocation Counter families. It preserves the original raw families, labels, logs and business count points. Request source labels must be exactly `client_id`; error sources require exactly `client_id` and `error`. Finite nonnegative increments, including zero and fractions, keep their original values. Other error strings map to `other`; client identity never enters the new series. These are existing emission events, not all HTTP completions: validation early exits without an existing counter stay uncounted, and the request family is not a complete denominator for an HTTP error ratio.

The four legacy client-counter static methods emit only these aggregate native observations and retain their original per-client INFO logs. They do not add raw native samples. Do not combine old and new families in a total or import those logs into the native families again. Compare aggregate and raw sums only for controlled, same-source events with valid inputs, no extra static emitters and successful export on both paths. External static events and independent best-effort export failures can explain differences; they are not automatically lost or duplicate increments.

For example, use `rate(oauth2_client_requests_total{operation="introspect"}[5m])` for the existing introspection-request event rate, and `sum by (operation) (rate(oauth2_client_errors_total[5m]))` for recorded client errors. To validate a migration, sum each corresponding raw family across `client_id` over the same instances and time window; fold unknown raw error values into `other`. Per-client filters have no equivalent in the new aggregate view.

The eight-series limit applies per process only to these two new aggregate families (Prometheus still multiplies series by `job`/`instance` labels across replicas). Do not pre-register or write the aggregate names directly: generic Counter/Gauge writes cannot bypass the fixed policy, and type/schema conflicts suppress aggregate observations without replacing collectors or stopping the original export/log path. Conversely, if a pre-registered raw collector has a mismatched label schema rejected by generic schema checks, the bounded aggregate path still updates independently on a best-effort basis.

#### Explicit Client Metric Export Mode (`legacy` vs `bounded`)

By default (`legacy`), `OAuth2Plugin` continues emitting the four legacy `client_id` raw families alongside the bounded aggregates so existing consumers are not broken. To stop raw `client_id` native writes on a deployment after migrating dashboards and alerts, explicitly set `plugins[OAuth2Plugin].config.metrics.client_counter_export` to `"bounded"` (see [Configuration Guide §17](configuration-guide.md#17-client-metric-export-mode)):

| Mode | Four legacy raw `client_id` families (Counter & Gauge) | Bounded aggregates (`oauth2_client_*`) | `[METRIC]` INFO logs |
|------|--------------------------------------------------------|----------------------------------------|----------------------|
| Omitted / `"legacy"` | Emitted as before | Emitted | Emitted |
| `"bounded"` | Suppressed for this adapter instance (no lookup/creation/update) | Emitted | Emitted |

**Consumer switch & rollback runbook**:

1. **Inventory**: Audit all Prometheus scrape jobs, Grafana panels, alerts, recording rules, PromExporter `collectors` pre-registrations, and custom SDK `DrogonMetrics` instances referencing the four raw names (`oauth2_introspect_requests_total`, `oauth2_introspect_errors_total`, `oauth2_revocation_requests_total`, `oauth2_revocation_errors_total`). Any consumer requiring per-client filtering must remain on `legacy` until an explicit allowlist design is adopted.
2. **Parallel validation (`legacy`)**: Run new dashboards on `oauth2_client_requests_total{operation=...}` and `oauth2_client_errors_total{operation=...,error=...}` alongside raw panels over the same instances and reset window (folding unknown raw errors into `other`, excluding static-only emitters).
3. **Canary switch (`bounded`)**: Set `"client_counter_export": "bounded"` on a fresh canary process/pod, remove any raw collector pre-registration, and restart (mode is immutable per adapter instance; switching does not delete collectors already registered in a running process). Verify directly against `/metrics` that the two aggregate families increment and none of the four raw families appear (`TYPE` or sample).
4. **Mixed-deployment & history window**: During rolling restarts, legacy replicas still export raw series and Prometheus TSDB retains historical raw series until staleness/range windows elapse. Isolate verification by `instance`/`revision` label. Note that `client_counter_export` scopes the configured `DrogonMetrics` instance, not a process-wide firewall against external direct registry writers or default `Legacy` SDK instances.
5. **Rollback**: Keep prior alert/dashboard revisions; revert `client_counter_export` to `"legacy"` (or omit it), restart, confirm raw and aggregate counters both increment on a controlled probe, then switch consumers back. Use `rate()`/`increase()` to handle counter resets across restarts.

## 2. Structured Logging

The system uses context-aware structured logging that Splunk/ELK can easily collect and analyze.

### 2.1 Audit Logs & Tamper-Evident Hash Chain

Audit events are persisted asynchronously to PostgreSQL `audit_logs` (94 registered event constants in `AuditActions.h`) and also emitted as `[AUDIT]` console lines when no DB client is attached. Every row carries per-replica hash-chain metadata (`chain_stream_id`, `chain_sequence`, `chain_prev_hash`, `chain_event_hash`) computed via length-prefixed SHA-256.

- **Export & offline verification**: `GET /api/admin/logs/export` supports `format=csv` (default, formula-injection hardened) and `format=jsonl` (NDJSON rows with hash-chain columns directly verifiable by `scripts/ops/verify-audit-chain.py`).
- **Signed checkpoints**: configure `custom_config.audit.checkpoint_signing_key_file` (RSA PEM) to periodically sign and persist RS256 head anchors into `audit_chain_checkpoints`, enabling tail-truncation detection offline.

Key security event highlights:

- `AUTH_LEGACY_HASH_REJECTED` — login denied because the stored password
  hash is legacy-format and `auth.allow_legacy_hash=false` (#103). WARN
  with the internal user id; migrate the account via password reset or a
  temporary window reopen (docs/operate/configuration-guide.md §10).
- `SOCIAL_LOGIN_TOKEN_ISSUED` — a social login endpoint (GitHub/Google/WeChat)
  issued a first-party token pair (#70). Details carry provider/client/scope/internal id.
- `webauthn_clone_detected` — an assertion presented a non-increasing signCount
  (#142): rejected as a possible cloned authenticator; the credential should be
  de-registered and re-registered.
- `mfa_backup_code_used` — a failed TOTP attempt was rescued by an MFA backup
  code (v1.5.0); the token response carries `backup_codes_remaining`.
- `webauthn_credential_deleted` — a passkey removed via
  `DELETE /api/me/webauthn/credentials/{credentialId}` (v1.5.0; the delete
  predicate binds ownership, so foreign and unknown ids answer the same 404).
- `jwk_rotated` / `jwk_revoked`, `webhook_*`, `upstream_provider_*`, `par_submitted` / `par_rejected`, `mfa_disabled`, `user_roles_assigned`, `session_revoked` — full operational and security trail coverage (v1.9.0).
- `email_template_deleted` — a template override removed via
  `DELETE /api/admin/email-templates/{key}/{locale}` (#578: the built-in
  default applies again after the delete).

Retention and the export row cap are configurable — see [Configuration Guide §13](configuration-guide.md).

### 2.2 Structured JSON Logging & OpenTelemetry Tracing

- **JSON logs (`FULLA_LOG_FORMAT=json`)**: emits single-line JSON entries preserving original Trantor severity levels (`TRACE`/`DEBUG`/`INFO`/`WARN`/`ERROR`/`FATAL`) with automatic redaction of passwords, tokens, secrets, and `Authorization` headers.
- **Request correlation & W3C Trace Context**: every HTTP request resolves `X-Request-Id` and parses/propagates W3C `traceparent` headers.
- **OTLP HTTP tracing (`FULLA_OTEL_ENABLED=true`)**: exports HTTP spans with low-cardinality normalized route names to `FULLA_OTEL_ENDPOINT` (e.g. Tempo/Jaeger/OTel Collector) with configurable `custom_config.observability.tracing.sample_ratio` and zero hot-path mutex contention.

## 3. Configuration and Integration

### 3.1 Enabling Metrics

By default the metrics exporter listens on the `/metrics` endpoint (the exporter must be enabled in the Drogon configuration file).

### 3.2 Log Levels

The system uses six log levels throughout, mapping one-to-one to Drogon/Trantor's built-in levels (trace < debug < info < warn < error < fatal):

| Level | Meaning | Typical scenarios |
|------|------|----------|
| `trace` | Finest-grained tracing | Function inputs/outputs, loop iterations, line-by-line execution traces — for deep debugging and pinpointing |
| `debug` | Debug information | Variable values, branch decisions, internal state changes — for troubleshooting during development |
| `info` | Routine information | Service start/stop, key flow milestones, user logins, task completion and other normal business events |
| `warn` | Warnings | Recoverable anomalies, degraded handling, configuration falling back to defaults, resources nearing thresholds — the system still runs normally |
| `error` | Errors | Feature failures, request errors, database connection failures — affect a single operation but the service remains available overall |
| `fatal` | Fatal errors | Severe faults that crash the service or prevent it from running; requires immediate alerting and human intervention |

**Conventions**:

- Production enables `info` and above by default; `trace`/`debug` are enabled dynamically on demand.
- Higher levels log less; `fatal` should be extremely rare.
- `apps/server/config/config.prod.json` defaults to `INFO`, `config.dev.json` defaults to `DEBUG`, and `config.json`/`config.ci.json` default to `DEBUG`.

**Dynamic adjustment**: edit the `app.log.log_level` field in the configuration file; allowed values are `TRACE`/`DEBUG`/`INFO`/`WARN`/`ERROR`/`FATAL` (case-insensitive):

```json
"app": {
    "log": {
        "log_level": "INFO"
    }
}
```

**Code conventions**:

- The domain layer (`libs/common`, `libs/oauth2`, `libs/identity`) **must not** use Drogon's `LOG_*` macros directly; it must go through the `fulla::common::ports::ILogger` port so that unit tests can capture and assert with `FakeLogger`.
- The adapter / infrastructure layer (`libs/drogon`, `libs/storage-*`, `apps/server`) may use `LOG_*` macros directly.
- Six-level mapping: `LogLevel::Trace`→`LOG_TRACE`, `Debug`→`LOG_DEBUG`, `Info`→`LOG_INFO`, `Warn`→`LOG_WARN`, `Error`→`LOG_ERROR`, `Fatal`→`LOG_FATAL`.

> For the test-output minimization strategy (ctest prints only failed cases and a summary by default), see [testing-guide.md](../contribute/testing-guide.md).

## 4. Coroutine Runtime Observability & Multi-Replica Rollback

During the gradual C++20 coroutine migration, migrated endpoints operate in dual-mode controlled by `custom_config.coroutines.migrated_routes_enabled` (default `true`). Operators can verify the active mode on every replica and perform an emergency rollback without rebuilding binaries.

### 4.1 Always-On Verification Signals

Both signals work in default production deployments (`FULLA_LOG_FORMAT=text`, OTLP disabled):

1. **Startup log summary**: emitted immediately after observability initialization (so `FULLA_LOG_FORMAT=json` formats it as valid JSON):

   ```text
   Coroutines runtime switch: migrated_routes_enabled=true effective_mode=coro dual_mode_count=4 dual_mode_entries=[...] coro_only_count=0 sunset_count=0 inventory_still_callback=76 (pending=75,value_refactored=1) inventory_total=80
   ```

   When rolled back, `migrated_routes_enabled=false effective_mode=callback` appears on every restarted replica.

2. **Prometheus Gauge (`/metrics`)**: `fulla_coro_migrated_routes_enabled` is exported automatically once `PromExporter` is running (`1` = coroutine path active, `0` = callback fallback active). Note that `PromExporter` caches scrape responses for up to 5 seconds.

### 4.2 Per-Request `async.mode` Tagging (Opt-In)

When structured JSON access logging (`FULLA_LOG_FORMAT=json`) or OTLP HTTP tracing (`FULLA_OTEL_ENABLED=true`) is enabled, requests dispatched through the coroutine trampoline are tagged with `async.mode="coro"` and all other requests report `async.mode="callback"`:

- **JSON access logs**: emitted as `"async.mode":"coro"` or `"async.mode":"callback"` in the structured HTTP access log line.
- **OTLP HTTP spans**: emitted as the `async.mode` span attribute (`coro` or `callback`) alongside `http.method`, `http.route`, and `http.status_code`.
- **Zero-overhead default**: when neither JSON logging nor OTLP tracing is enabled, per-request attribute insertion is skipped completely.

### 4.3 Multi-Replica Rollback Runbook

> **Important (numeric vs YAML boolean)**: Environment variable `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED` is parsed as an integer (`1` or `0`). Passing string `"true"` parses as `0` (`false`). Use numeric `1`/`0` for Docker Compose and bare-metal env files; use YAML boolean `true`/`false` for Helm `values.yaml`.

#### Kubernetes / Helm

The Helm chart maps `backend.coroutines.migratedRoutesEnabled` into the ConfigMap and triggers a rolling restart via `checksum/config`:

```bash
# 1. Roll back all replicas to legacy callback paths
helm upgrade <release> deploy/helm/fulla \
  --reuse-values \
  --set backend.coroutines.migratedRoutesEnabled=false

# 2. Wait for rolling update to complete (selector works whether <release> is "fulla" or custom)
kubectl rollout status deployment \
  -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend

# 3. Verify every pod startup log reports effective_mode=callback
kubectl logs -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend \
  --prefix=true --max-log-requests=20 --tail=50 | grep "Coroutines runtime switch"

# 4. Verify the Prometheus gauge reports 0 on each backend pod
for pod in $(kubectl get pods -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend -o name); do
  echo "=== $pod ==="
  kubectl exec "$pod" -- curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
done
```

To re-enable coroutines after the incident is resolved, re-run `helm upgrade` with `--set backend.coroutines.migratedRoutesEnabled=true`.

#### Docker Compose (Single-Node & Multi-Replica HA)

Always use `up -d --no-deps` (never `docker compose restart`, which does not reload updated environment variables). Port `5555` is internal to the Compose network, so probe `/metrics` via `docker compose exec`:

```bash
# 1. Set numeric 0 in your env file (or export in shell)
# FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=0

# 2. Recreate backend replicas with the updated environment
# Single-node production compose:
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker up -d --no-deps fulla-backend

# Multi-replica HA compose (ensure FULLA_HA_KEY_FILE is set in the shell or .env):
docker compose -f deploy/docker/docker-compose.ha.yml up -d --no-deps fulla-backend-1 fulla-backend-2

# 3. Verify startup logs and /metrics gauge inside each replica
# Single-node production compose:
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker logs --tail=50 fulla-backend | grep "Coroutines runtime switch"
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker exec -T fulla-backend curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled

# Multi-replica HA compose:
docker compose -f deploy/docker/docker-compose.ha.yml logs --tail=50 fulla-backend-1 fulla-backend-2 | grep "Coroutines runtime switch"
docker compose -f deploy/docker/docker-compose.ha.yml exec -T fulla-backend-1 curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
docker compose -f deploy/docker/docker-compose.ha.yml exec -T fulla-backend-2 curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
```

To restore coroutine execution, set `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=1` and repeat `up -d --no-deps`. See [Configuration Guide](configuration-guide.md) for general environment variable precedence.
