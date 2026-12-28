# OAuth2 可观测性设计文档 (Observability)

本系统通过 IMetrics 适配器提供 Prometheus 指标，并提供带上下文的结构化指标日志，供监控与问题排查使用。

## 1. Prometheus Metrics

PromExporter 插件在 `/metrics` 暴露已注册的 collector。IMetrics 适配器（`DrogonMetrics`）在首次使用时懒注册 Counter 与 Gauge collector，无需配置即可导出；它不会将 `[METRIC]` 日志转换为 Prometheus 序列。

### 1.1 指标列表

有界缓存计数器采用固定标签白名单。四套官方配置预注册该计数器，递增不依赖 INFO 日志等级：

| 指标名称 | 类型 | 标签 (Labels) | 说明 |
|----------|------|--------------|------|
| `fulla_cache_total` | Counter | `repo`, `outcome` | 缓存查询结果；`repo` 仅为 `token`、`client`、`owner_status`，`outcome` 仅为 `hit`、`miss`、`error`。最多九条序列，不包含用户、客户端 ID 或令牌标签。 |

自定义配置须在现有 `drogon::plugin::PromExporter` 配置中加入该 collector：

```json
{"path":"/metrics","collectors":[{"name":"fulla_cache_total","help":"Cache lookup outcomes","type":"counter","labels":["repo","outcome"]}]}
```

保留其他已有 collector。缺少或不兼容的 collector 不影响认证运行，但不会导出该计数器。白名单之外的标签值与非法递增会被拒绝，不会创建序列。

其余 IMetrics Counter 与 Gauge 采用懒注册，无需配置：

| 指标名称 | 类型 | 标签 (Labels) | 说明 |
|----------|------|--------------|------|
| `oauth2_requests_total` | Counter | `endpoint`, `status` | OAuth2 请求总数 |
| `oauth2_login_failures_total` | Counter | `reason` | 登录失败次数 |
| `oauth2_introspect_requests_total` | Counter | `client_id` | Token Introspection 请求总数 |
| `oauth2_introspect_errors_total` | Counter | `client_id`, `error` | Introspection 错误次数 |
| `oauth2_revocation_requests_total` | Counter | `client_id` | Token Revocation 请求总数 |
| `oauth2_revocation_errors_total` | Counter | `client_id`, `error` | Revocation 错误次数 |
| `oauth2_active_tokens` | Gauge | — | 当前活跃（未过期）Token 估算值 |
| `fulla_coro_migrated_routes_enabled` | Gauge | — | 协程运行态开关状态（`1` = 已迁移双模式路由走协程，`0` = 回滚至回调） |

通用 Counter/Gauge 样本只有在完整标签名集合与已注册 schema 一致时才会复用 collector，标签名区分大小写。注册顺序可以不同于调用方顺序：按名称匹配值，并以注册顺序写入。同数量但不同 key，或重复的注册标签名，都会被拒绝，不创建标签组合也不修改已有值；INFO 指标日志路径仍独立运行。这不会改变专用 cache/latency 指标族规则、标签值策略或业务计数点。

### 1.2 有界延迟 Histogram

PromExporter 可用时，`DrogonMetrics::observeHistogram` 原生导出 `oauth2_latency_seconds`。样本单位为**秒**，标签恰好为以下三项：

| 标签 | 允许值 |
|------|--------|
| `operation` | `authorize`、`login`、`token`、`introspect`、`revoke` |
| `storage` | `memory`、`postgres`、`redis`、`unknown` |
| `status_class` | `2xx`、`3xx`、`4xx`、`5xx`、`na` |

有限分桶边界为 `0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10` 秒。每个标签组合导出累计 `_bucket`（含 `le="+Inf"`）、`_sum` 和 `_count`，不使用滚动窗口。恰好位于边界的样本计入该桶及所有更大的桶；允许零值。最多 100 个标签组合、1500 条导出样本序列。负数、非有限值、缺失或多余标签及字典外取值会在创建序列之前被拒绝。`unknown` 必须显式传入，不会将任意值自动映射为它。Controller 自动计时将 HTTP 响应状态码映射为 `2xx`/`3xx`/`4xx`/`5xx`（空响应记 `5xx`）；旧 3 参 `Metrics::observeLatency` 与 `OperationTimer` 调用固定传入 `status_class="na"`。

适配器在首次有效观测时懒注册并缓存自己的 collector（仅首次注册检查保留后缀冲突，热路径零异常开销），使用现有事件循环，不新增线程或轮转定时器。不要在 PromExporter 配置中预注册该 Histogram 或其 `_bucket`、`_sum`、`_count` 名称：外部 base collector 无法证明符合固定分桶和窗口策略，suffix collector 则会产生重名样本。检测到冲突时跳过观测，不覆盖 collector，不影响认证。Counter/Gauge 调用不能注册或修改这四个保留名称。第三方代码同样不能绕过适配器在运行时直接注册这些名称；registry 不提供跨名称事务。

以下 Controller action 在首次调用响应回调时自动尝试发出一条观测：

| 操作 | HTTP action |
|------|-------------|
| `authorize` | `GET /oauth2/authorize` |
| `login` | `POST /oauth2/login` |
| `token` | `POST /oauth2/token` |
| `introspect` | `POST /oauth2/introspect` |
| `revoke` | `POST /oauth2/revoke` |

耗时使用 steady clock，从 Controller 入口观测包装器开始，到首次响应回调为止。包含参数验证失败、异步认证、限流响应和重定向；不含进入 Controller 前的框架拒绝、网络发送完成或客户端往返耗时。始终未调用响应回调的请求不产生样本。重定向或 MFA challenge 表示该 HTTP 请求完成，不代表用户跨多个请求的登录流程已经完成。`/login` 展示页、consent、PAR 提交、userinfo 及其他 action 不在计时范围。`storage` 表示配置的后端，而非单次 Redis/Postgres 子操作。

回调副本共享一次观测尝试。重复调用仍会转发原响应回调，但不再新增样本；指标失败不影响响应路径。

显式端口观测、旧 `Metrics::observeLatency` 调用和 `OperationTimer` 同样共享上述有界原生 Histogram。每次有效显式调用增加一个观测样本；单个作用域计时器在析构时增加一个样本。无效标签或数值不会改变原生样本，原有 legacy INFO 日志仍保留。旧 request/login/gauge 方法仍仅记录日志；四个旧客户端 counter 方法还会发射下述有界聚合指标。本仓库未发现旧延迟 API 的生产调用者，外部消费者仍可能使用它。手动调用/计时器和自动计时是独立观测：同一测量范围应选择一种入口，避免重复计数。本次变更未修正活跃 Token gauge 的测量语义。

> 适配器指标独立于原生导出发射 `[METRIC]` INFO 日志。旧延迟入口保留单条 `oauth2_latency_seconds operation=... storage=... val=...` 日志尝试，包括不符合原生字典的输入。它直接使用共享原生 helper，避免再产生一条 adapter 日志。旧入口定义仍位于 `libs/drogon/include/fulla/drogon/observability/Metrics.h`。

### 1.3 监控面板示例 (Grafana)

推荐面板（上述 action 发出观测后才会懒创建对应的延迟序列）：

- **QPS & Error Rate**: `rate(oauth2_requests_total[1m])` vs `rate(oauth2_login_failures_total[1m])`
- **P99 Latency**: `histogram_quantile(0.99, sum by (le, operation, storage, status_class) (rate(oauth2_latency_seconds_bucket[1m])))`
- **Business**: Active Tokens trend.

不要再把 `[METRIC]` 日志中的同一观测导入这些原生指标族，否则会重复计数。关闭 INFO 后原生导出仍可用。PromExporter 的 HTTP scrape 响应缓存五秒，因此 scrape 可能短暂落后于 collector 快照。

### 1.4 客户端有界聚合与迁移

新增两类不含客户端身份标签的 Counter：

| 指标 | 标签 | 允许值 | 最大序列数 |
|------|------|--------|------------|
| `oauth2_client_requests_total` | `operation` | `introspect`、`revoke` | 2 |
| `oauth2_client_errors_total` | `operation`、`error` | 相同 operation；`invalid_client`、`unauthorized_client`、`other` | 6 |

适配器从已有四类 introspection/revocation Counter 的每次有效发射派生一个聚合增量，保留原 raw family、标签、日志和业务计数位置。请求源标签必须恰为 `client_id`；错误源必须恰为 `client_id` 和 `error`。有限非负增量（包括零和小数）保留原值；其他错误文本折叠为 `other`，客户端身份不进入新序列。这里统计已有发射事件，不覆盖全部 HTTP 完成：原本没有 counter 的验证早退仍不计数，request family 不是计算 HTTP 错误率的完整分母。

四个旧客户端 counter 静态方法仅增加这些聚合原生观测，并保留原有逐客户端 INFO 日志，不新增 raw 原生样本。不要将新旧 family 相加求总数，也不要再次把日志导入原生 family。仅在受控同源事件、输入有效、没有额外 static 发射者且两路导出成功时，才对比聚合与 raw 求和结果。外部 static 事件和独立的 best-effort 导出失败可以造成差异，不能直接判为丢计或重复计数。

例如，`rate(oauth2_client_requests_total{operation="introspect"}[5m])` 表示已有 introspection 请求事件速率；`sum by (operation) (rate(oauth2_client_errors_total[5m]))` 表示已记录的客户端错误。迁移验证时，应在相同实例和时间窗内，将对应旧 family 跨 `client_id` 求和，并把未知旧 error 值折叠到 `other`。新聚合视图无法等价替代逐客户端过滤条件。

八条序列上限仅针对单进程内的这两类新聚合指标（跨副本仍需乘以 Prometheus 的 `job`/`instance` 标签）。不要直接预注册或写入新聚合名称：通用 Counter/Gauge 不能绕过固定策略；类型/schema 冲突会跳过聚合观测，不覆盖 collector，也不阻断原导出与日志路径。反之，若某部署预注册了标签 schema 不匹配的旧 raw collector 被通用 schema 检查拒绝，有界聚合路径仍会独立按 best-effort 正常更新。

#### 显式客户端指标导出模式（`legacy` 与 `bounded`）

默认模式（`legacy`）下，`OAuth2Plugin` 在导出有界聚合的同时保留四类原有 `client_id` raw 指标，以兼容存量消费者。在完成看板与告警迁移后，可在 `plugins[OAuth2Plugin].config.metrics.client_counter_export` 中显式配置 `"bounded"` 以停止本实例的 raw `client_id` 原生写入（详见[配置指南 §17](configuration-guide.md#17-客户端指标导出模式)）：

| 模式 | 原四类 raw `client_id` 指标（Counter 与 Gauge） | 有界聚合指标（`oauth2_client_*`） | `[METRIC]` INFO 日志 |
|------|------------------------------------------------|-----------------------------------|----------------------|
| 省略 / `"legacy"` | 保持原导出路径 | 独立导出 | 保持 |
| `"bounded"` | 对当前适配器实例抑制（不查找/不创建/不更新） | 独立导出 | 保持 |

**消费者切换与回退操作手册**：

1. **清点依赖**：盘点全部引用原四类名称（`oauth2_introspect_requests_total`、`oauth2_introspect_errors_total`、`oauth2_revocation_requests_total`、`oauth2_revocation_errors_total`）的 Prometheus 抓取任务、Grafana 面板、告警、recording rules、PromExporter 预注册配置及自定义 SDK `DrogonMetrics` 实例。仍需逐 `client_id` 过滤的消费者请暂保持 `legacy`。
2. **并行对照（`legacy`）**：在 `legacy` 模式下先上线基于 `oauth2_client_requests_total{operation=...}` 与 `oauth2_client_errors_total{operation=...,error=...}` 的新面板，对齐同一实例集合、时间窗与 counter reset 边界核对（将未知旧 error 折叠为 `other`，并排除额外 static 发射者）。
3. **灰度切换（`bounded`）**：在新进程/金丝雀 Pod 中显式配置 `"client_counter_export": "bounded"`，移除 raw collector 预注册并重启（模式在单个适配器实例构造期固定且不可热重载，不会删除运行中进程已注册的旧 collector）。直接抓取目标 `/metrics` 确认新聚合精确增长且四类 raw 无 `TYPE` 或样本。
4. **混部与历史窗口**：滚动发布期间旧 `legacy` 副本仍会导出 raw，Prometheus TSDB 亦保留切换前历史窗口数据，须按 `instance`/`revision` 标签隔离验收。该配置约束当前配置的 `DrogonMetrics` 实例，并非针对外部直接写 registry 或默认 `Legacy` SDK 实例的全进程防火墙。
5. **回退**：保留旧版看板与告警；将 `client_counter_export` 改回 `"legacy"`（或删除该键）并重启，用受控事件确认 raw 与聚合均恢复增长后再切回消费者。跨重启请始终使用 `rate()`/`increase()` 处理 counter 归零。

## 2. Structured Logging (结构化日志)

系统采用上下文感知的结构化日志，便于 Splunk/ELK 收集分析。

### 2.1 Audit Logs & 防篡改审计哈希链

审计事件异步持久化至 PostgreSQL `audit_logs` 表（`AuditActions.h` 注册 94 个封闭事件常量），未挂载 DB 客户端时降级输出 `[AUDIT]` 控制台日志。每条记录携带按副本分流的防篡改哈希链元数据（`chain_stream_id`、`chain_sequence`、`chain_prev_hash`、`chain_event_hash`），通过定长分帧 SHA-256 计算。

- **导出与离线验真**：`GET /api/admin/logs/export` 支持 `format=csv`（默认，带公式注入加固）与 `format=jsonl`（携带哈希链字段的 NDJSON，可直接由 `scripts/ops/verify-audit-chain.py` 离线校验）。
- **签名检查点**：配置 `custom_config.audit.checkpoint_signing_key_file`（RSA PEM）后，服务定期使用 RS256 对当前流头签名并持久化到 `audit_chain_checkpoints`，用于离线检测尾部截断。

关键安全事件摘要：

- `AUTH_LEGACY_HASH_REJECTED`——存储的密码哈希为旧格式且 `auth.allow_legacy_hash=false`
  时拒绝登录（#103）。以 WARN 级别记录并附内部用户 id；可通过密码重置或临时重开兼容窗口
  迁移该账号（docs/operate/configuration-guide.md §10）。
- `SOCIAL_LOGIN_TOKEN_ISSUED`——社交登录端点（GitHub/Google/微信）签发了一对第一方 token
  （#70）。详情携带 provider/client/scope/内部 id。
- `webauthn_clone_detected`——某次断言（assertion）出示的 signCount 未递增（#142）：按疑似
  克隆的认证器拒绝；应注销该凭据后重新注册。
- `mfa_backup_code_used`——一次失败的 TOTP 尝试由 MFA 备用码挽回（v1.5.0）；token 响应携带
  `backup_codes_remaining`。
- `webauthn_credential_deleted`——经 `DELETE /api/me/webauthn/credentials/{credentialId}`
  删除了一个 passkey（v1.5.0；删除谓词绑定归属，因此他人的 id 与不存在的 id 返回同样的 404）。
- `jwk_rotated` / `jwk_revoked`、`webhook_*`、`upstream_provider_*`、`par_submitted` / `par_rejected`、`mfa_disabled`、`user_roles_assigned`、`session_revoked`——v1.9.0 补齐的运维与安全审计覆盖。
- `email_template_deleted`——经 `DELETE /api/admin/email-templates/{key}/{locale}` 删除了一条模板覆盖（#578：删除后恢复为内建默认模板）。

保留策略与导出行数上限可配置——见[配置指南 §13](configuration-guide.md)；开箱即用的 Grafana 面板位于 `deploy/observability/grafana-dashboard.json`。

### 2.2 结构化 JSON 日志与 OpenTelemetry 追踪

- **JSON 日志（`FULLA_LOG_FORMAT=json`）**：输出单行 JSON，完整保留原始 Trantor 日志级别（`TRACE`/`DEBUG`/`INFO`/`WARN`/`ERROR`/`FATAL`），自动对密码、令牌、密钥与 `Authorization` 请求头脱敏。
- **请求关联与 W3C Trace Context**：所有 HTTP 请求解析并传播 `X-Request-Id` 与 W3C `traceparent` 头。
- **OTLP HTTP 追踪（`FULLA_OTEL_ENABLED=true`）**：导出低基数归一化路由的 HTTP Span 到 `FULLA_OTEL_ENDPOINT`（如 Tempo/Jaeger/OTel Collector），支持 `custom_config.observability.tracing.sample_ratio` 采样率且热路径零锁竞争。

## 3. 配置与集成

### 3.1 开启 Metrics

默认情况下，Metrics Exporter 监听 `/metrics` 端点（需在 Drogon 配置文件中开启 Exporter）。

### 3.2 日志级别

系统统一使用六级日志，等级与 Drogon/Trantor 的内置级别一一对应（trace < debug < info < warn < error < fatal）：

| 等级 | 含义 | 典型场景 |
|------|------|----------|
| `trace` | 最细粒度追踪 | 函数入参 / 出参、循环迭代、逐行执行轨迹，用于深度调试定位 |
| `debug` | 调试信息 | 变量值、分支走向、内部状态变化，开发阶段排查问题用 |
| `info` | 常规信息 | 服务启动 / 停止、关键流程节点、用户登录、任务完成等正常业务事件 |
| `warn` | 警告 | 可恢复的异常、降级处理、配置使用默认值、资源接近阈值等，系统仍能正常运行 |
| `error` | 错误 | 功能失败、请求异常、数据库连接失败等，影响单次操作但服务整体可用 |
| `fatal` | 致命错误 | 导致服务崩溃、无法继续运行的严重故障，需立即告警并人工介入 |

**约定**：

- 生产环境默认开启 `info` 及以上级别；`trace`/`debug` 按需动态开启。
- 等级越高输出越少，`fatal` 应极少出现。
- `apps/server/config/config.prod.json` 默认为 `INFO`，`config.dev.json` 默认为 `DEBUG`，`config.json`/`config.ci.json` 默认为 `DEBUG`。

**动态调整**：修改配置文件 `app.log.log_level` 字段即可，可选值为 `TRACE`/`DEBUG`/`INFO`/`WARN`/`ERROR`/`FATAL`（不区分大小写）：

```json
"app": {
    "log": {
        "log_level": "INFO"
    }
}
```

**代码约定**：

- Domain 层（`libs/common`、`libs/oauth2`、`libs/identity`）**不得**直接使用 Drogon 的 `LOG_*` 宏，必须经 `fulla::common::ports::ILogger` 端口，以便单元测试可用 `FakeLogger` 捕获并断言。
- Adapter / 基础设施层（`libs/drogon`、`libs/storage-*`、`apps/server`）可直接使用 `LOG_*` 宏。
- 六级对应关系：`LogLevel::Trace`→`LOG_TRACE`、`Debug`→`LOG_DEBUG`、`Info`→`LOG_INFO`、`Warn`→`LOG_WARN`、`Error`→`LOG_ERROR`、`Fatal`→`LOG_FATAL`。

> 关于测试输出的最小化策略（ctest 默认仅打印失败用例与汇总），见 [testing-guide.md](../contribute/testing-guide.md)。

## 4. 协程运行态可观测性与多副本回滚

在 C++20 协程渐进迁移期间，已迁移端点以双模式运行，由 `custom_config.coroutines.migrated_routes_enabled`（默认 `true`）控制。运维人员无需重新编译即可在每个副本上核验实际生效模式并执行紧急回滚。

### 4.1 默认常开核验信号

以下两项信号在默认生产配置（`FULLA_LOG_FORMAT=text`、未开启 OTLP）下即生效：

1. **启动汇总日志**：在可观测性初始化完成后输出（因此 `FULLA_LOG_FORMAT=json` 时也会被格式化为合法 JSON）：

   ```text
   Coroutines runtime switch: migrated_routes_enabled=true effective_mode=coro dual_mode_count=4 dual_mode_entries=[...] coro_only_count=0 sunset_count=0 inventory_still_callback=76 (pending=75,value_refactored=1) inventory_total=80
   ```

   回滚重启后，每个副本都会输出 `migrated_routes_enabled=false effective_mode=callback`。

2. **Prometheus Gauge（`/metrics`）**：`PromExporter` 运行后自动导出 `fulla_coro_migrated_routes_enabled`（`1` 表示协程路径生效，`0` 表示已回滚至回调路径）。注意 `PromExporter` 对 scrape 响应有最多 5 秒缓存。

### 4.2 逐请求 `async.mode` 标注（按需开启）

当开启结构化 JSON 访问日志（`FULLA_LOG_FORMAT=json`）或 OTLP HTTP 追踪（`FULLA_OTEL_ENABLED=true`）时，经协程 trampoline 派发的请求会标注 `async.mode="coro"`，其余请求标注 `async.mode="callback"`：

- **JSON 访问日志**：在结构化 HTTP 访问日志行中附带 `"async.mode":"coro"` 或 `"async.mode":"callback"`。
- **OTLP HTTP Span**：与 `http.method`、`http.route`、`http.status_code` 一同写入 `async.mode` Span 属性（`coro` 或 `callback`）。
- **默认零开销**：未开启 JSON 日志与 OTLP 追踪时，完全跳过逐请求属性写入，热路径零堆分配。

### 4.3 多副本回滚操作手册

> **注意（数字与 YAML 布尔值差异）**：环境变量 `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED` 按整数解析（`1` 或 `0`）。传入字符串 `"true"` 会被解析为 `0`（`false`）。Docker Compose 与裸机环境文件请务必使用数字 `1`/`0`；Helm `values.yaml` 使用 YAML 布尔值 `true`/`false`。

#### Kubernetes / Helm

Helm Chart 将 `backend.coroutines.migratedRoutesEnabled` 渲染进 ConfigMap，并通过 `checksum/config` 自动触发滚动重启：

```bash
# 1. 将全部副本回滚至传统回调路径
helm upgrade <release> deploy/helm/fulla \
  --reuse-values \
  --set backend.coroutines.migratedRoutesEnabled=false

# 2. 等待滚动更新完成（使用标签选择器，无论 <release> 是否为 fulla 均适用）
kubectl rollout status deployment \
  -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend

# 3. 核验每个 Pod 启动日志均为 effective_mode=callback
kubectl logs -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend \
  --prefix=true --max-log-requests=20 --tail=50 | grep "Coroutines runtime switch"

# 4. 逐 Pod 核验 /metrics 中 Prometheus Gauge 为 0
for pod in $(kubectl get pods -l app.kubernetes.io/instance=<release>,app.kubernetes.io/component=backend -o name); do
  echo "=== $pod ==="
  kubectl exec "$pod" -- curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
done
```

故障排除后，使用 `--set backend.coroutines.migratedRoutesEnabled=true` 重新执行 `helm upgrade` 即可恢复协程路径。

#### Docker Compose（单节点与多副本 HA）

务必使用 `up -d --no-deps`（不要使用 `docker compose restart`，后者不会重新加载修改后的环境变量）。端口 `5555` 仅在 Compose 内部网络监听，请通过 `docker compose exec` 探查 `/metrics`：

```bash
# 1. 在环境文件中设置为数字 0（或在 shell 中导出）
# FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=0

# 2. 重建后端副本使新环境变量生效
# 单节点生产 Compose：
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker up -d --no-deps fulla-backend

# 多副本 HA Compose（请确保 shell 或 .env 已设置 FULLA_HA_KEY_FILE）：
docker compose -f deploy/docker/docker-compose.ha.yml up -d --no-deps fulla-backend-1 fulla-backend-2

# 3. 在各副本容器内核验启动日志与 /metrics Gauge
# 单节点生产 Compose：
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker logs --tail=50 fulla-backend | grep "Coroutines runtime switch"
docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker exec -T fulla-backend curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled

# 多副本 HA Compose：
docker compose -f deploy/docker/docker-compose.ha.yml logs --tail=50 fulla-backend-1 fulla-backend-2 | grep "Coroutines runtime switch"
docker compose -f deploy/docker/docker-compose.ha.yml exec -T fulla-backend-1 curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
docker compose -f deploy/docker/docker-compose.ha.yml exec -T fulla-backend-2 curl -fsS http://127.0.0.1:5555/metrics | grep fulla_coro_migrated_routes_enabled
```

恢复协程执行时，将 `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=1` 并重复执行 `up -d --no-deps`。环境变量覆盖优先级见[配置指南](configuration-guide.md)。
