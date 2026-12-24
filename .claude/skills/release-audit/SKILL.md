---
name: release-audit
description: 发版前/里程碑收官全量9维审计标准SOP（业务范围/架构实现/数据架构/质量工程/安全扫描/可观测与审计/性能容量/部署升级/契约与文档），支持自动化聚合脚本+并行深度审查+分级放行门禁，产出结构化审计报告落盘 docs/internal/audits/
---

# 发版前 9 维全面审计标准 SOP（Release Audit）

> 适用场景：大版本（MAJOR/MINOR）发版前、Roadmap 里程碑正式收官后、架构级重构收口前，或发小版本（PATCH）前需要全局摸底与风险清零时。
> 定位边界：
> - `/preflight` = 推送前 3 分钟快门；
> - `/full-test` = 合并前测试套件全跑；
> - `/release-audit`（本 SOP）= **发版前全维度实现审计与质量/安全/运维/契约总检**，输出 Go/No-Go 结论与修复裁定清单，之后无缝交接给 `.claude/skills/release-engineering/SKILL.md` 执行正式发版。

---

## 一、执行总流程（6 阶段闭环）

```
Phase 0: 基线与范围定界（确定目标版本、对照基准 tag/roadmap、审计模式 full/layered）
   ↓
Phase 1: 自动化聚合门禁与 CI 证据采集（运行 tools/release-audit/run_audit_checks.py）
   ↓
Phase 2: 9 维并行深度审查（按 4–5 组只读子代理并行深挖，强制 file:line 证据）
   ↓
Phase 3: 缺陷去重、严重度定级（P0/P1/P2/P3）与 Go/No-Go 放行判定
   ↓
Phase 4: 落盘标准审计报告（docs/internal/audits/release-audit-<ver>-<date>.md）并更新索引
   ↓
Phase 5: 用户裁定门（确认本版本必修项 vs 转 GitHub tracking issue 项）→ 修复闭环 → 交接 release-engineering
```

**核心纪律**：
1. **代码事实优先于文档声称**：任何"已完成/已修复"结论必须核实到具体 `file:line` 或实际命令输出，禁止照抄旧状态文档或 CHANGELOG。
2. **禁止无证据定级**：每条发现必须包含：`ID`、`维度`、`严重度`、`位置（file:line）`、`事实与复现路径`、`影响面`、`修复建议`、`处置建议（本版修 / 转 issue / 豁免）`。
3. **非破坏性执行**：Phase 1–4 为纯只读审计，不修改业务代码、不修改基线文件、不推 tag；修复在 Phase 5 经用户裁定后启动。
4. **文档治理合规**：审计报告属于内部过程证据，按 `docs/documentation-governance.md` 落盘至 `docs/internal/audits/`（入库、不进站点；内容须可公开——不得含凭据或机器本地路径）；需要对外追溯的遗留项用英文套用 `.github/ISSUE_TEMPLATE/tracking.md` 建 GitHub issue。

---

## 二、9 大检查维度清单（逐维验收标准）

### 维度 1：业务及功能范围完整性（D1 - Business & Functional）
核对"承诺交付的业务能力"与"代码真实闭环"是否完全对齐：
- [ ] **Roadmap 工作包逐项对账**：对照当前收官的 Roadmap（如 `docs/internal/plans/iam-roadmap/iam-improvement-roadmap-2026-10.md`），确认每个工作包（P0–P3）均已落地并验收，无"部分占位/硬编码桩/仅后端无前端或仅前端无后端"的半成品。
- [ ] **核心协议与 RFC 完整度**：核对 OAuth 2.0/2.1（PKCE S256、PAR RFC 9126、Token Exchange RFC 8693、Resource Indicators RFC 8707、Device Flow RFC 8628、Revocation RFC 7009、Introspection RFC 7662）、OIDC Core 1.0（Discovery、JWKS、ID Token claims、userinfo scope 门控、`offline_access`、Back-channel Logout、RP-Initiated Logout）、DCR、SCIM 2.0、Upstream OIDC Federation、Webhooks。
- [ ] **双前端能力闭环**：对照 `apps/server/openapi.yaml` 与 `docs/internal/audits/frontend-gap-analysis-*.md`，检查 `frontends/user` 与 `frontends/admin` 是否覆盖核心用户/管理员旅程，有无死入口、陈旧 API 调用或未接线的配置项。
- [ ] **多租户/组织/RBAC 语义闭环**：检查组织上下文（`org_ctx`）、组织审批/consent request、所有权转移、自定义角色 scope 授权（双链路：ScopeDecisionEngine + IdentityService）是否存在逻辑缺口。
- [ ] **官方 Demo 与接入闭环**：检查 `examples/` 与快速开始流程是否能端到端跑通最新协议约束（如 PKCE 强制、audience 验证、redirect_uri 精确匹配）。

### 维度 2：架构设计及实现范围完整性（D2 - Architecture & Implementation）
核对系统结构是否守住既定架构边界：
- [ ] **分层与依赖铁律**：`tools/arch-guard/arch_guard.py` 通过（Domain 层 `common/oauth2/identity` 严禁依赖 Drogon；`oauth2` 与 `identity` 互不依赖；端口下沉）。
- [ ] **异步编程与生命周期安全**：`double_move_guard.py` 与 `coro_guard.py` 通过；抽查近期热点改动是否严格遵守 `.claude/rules/db-operations.md` 与 `ADR-0017`（禁止 `CoroMapper`、每个 `Mapper` 构造独立 try-catch、catch 必须回调 `(*sharedCb)(error)`、Domain 服务禁用 `[this]` 必须 `shared_from_this()`、锁外回调/不持锁跨挂起避免死锁/TSan）。
- [ ] **多存储后端语义一致性**：核对 `storage-postgres`、`storage-redis`、`storage-memory` 实现同一端口接口时是否存在行为分叉（如 TTL 语义、并发原子性、resource binding、session 吊销、fail-closed 边界）。
- [ ] **多副本 HA 无状态化**：核对 `ha.enabled=true` 启动门禁是否彻底拦截进程内状态（限流器、WebAuthn/consent challenge、session、refresh token、JWK 轮换一致性、加密密钥环一致性）。
- [ ] **ADR 与代码漂移检查**：抽检 `docs/adr/ADR-*.md` 中的关键决策（如错误码双通道、PBKDF2 310K、RBAC enforcement、C++20 协程规范 ADR-0017 与仍禁 `CoroMapper`、薄 SDK 许可）与代码实现及 `TECH_SPECS.md` 是否一致。

### 维度 3：数据架构分析（D3 - Data Architecture）
核对数据模型、迁移、查询性能、缓存一致性与数据保护：
- [ ] **Schema 与迁移健康度**：`migration_check.py` 通过；审查最新一批迁移（如 `V045–V055`）的幂等性、约束完整性（外键/唯一索引/CHECK/NOT NULL）、是否误改已冻结历史迁移、是否破坏滚动升级兼容。
- [ ] **ORM 模型规范**：确认 `libs/storage-postgres/*/models/` 保持 `drogon_ctl` 自动生成来源，无手改漂移，且与最新迁移 schema 一致。
- [ ] **索引覆盖与热路径查询**：检查高频端点（`/oauth2/token`、`/oauth2/introspect`、`/oauth2/userinfo`、`/oauth2/authorize`、SCIM/Admin 分页列表）对应的查询是否走索引、无 N+1、无无界 `SELECT`（缺 LIMIT/分页）、无违规 JOIN。
- [ ] **缓存架构与一致性**：检查 `CachedOAuth2Storage` / Redis 缓存键命名空间（`fulla:cache:`）、schema 版本演进（v2/v3）、写后延迟双删/吊销失效穿透路径、以及 Redis 故障时的降级/fail-closed 行为。
- [ ] **数据生命周期与治理**：检查过期 token/code/session/webhook 投递记录/audit_logs 分区清理策略、软删除过滤是否在所有查询路径生效（防软删绕过）。
- [ ] **PII 加密与备份恢复**：检查字段级加密（AES-256-GCM MFA secret 等）、HMAC-SHA256 邮箱盲索引（键轮换与空键降级语义）、`scripts/ops/backup-postgres.sh` / `restore-postgres.sh` 与 `docs/operate/ha-backup-restore.md` 一致性。

### 维度 4：质量与工程分析（D4 - Quality & Engineering）
核对代码工程化质量、测试可信度与技术债：
- [ ] **静态与构建门禁**：`drogon_macro_bool_check.py`、`naming_validator.sh`、`check-ui-sync.mjs`、`check-frontend-size.mjs`、`api-test-coverage-check.py`；核验 CI 三平台（Linux/Windows/macOS）`FULLA_WERROR=ON` 构建状态。
- [ ] **测试金字塔与覆盖率**：检查单测、集成测试、前端 Vitest 属性测试、Playwright E2E（Admin/User）、三库互操作测试（`interop.yml`）、Feature Matrix（`feature-matrix.yml`）与 Coverage Ratchet（`coverage.yml` / `tools/coverage/ratchet-baseline.json`）现状。
- [ ] **内存与并发消毒（Sanitizers）**：核验 `sanitizer.yml`（ASan / UBSan / TSan）最新 CI 状态与抑制清单（`tools/sanitizers/tsan.supp`）是否合理。
- [ ] **CI 同步点完整性**：核对错误码 8 处同步（`ErrorCatalog.cc` ↔ 文档 ↔ 双前端）、端点 5 处同步（Controller ↔ OpenAPI ↔ Golden manifest ↔ SDK）。
- [ ] **工程卫生与技术债盘点**：检查仓库内遗留失效工具脚本（如指向旧目录 `OAuth2Plugin/` 的脚本）、死代码/高复杂度巨型函数、`TODO/FIXME/HACK` 热点、未关闭 GitHub Issue 清单及优先级。

### 维度 5：安全扫描（D5 - Security）
核对系统安全态势、历史审计闭环与供应链卫生：
- [ ] **自动化安全门禁**：`tools/security/dependency_eol_check.py`（`conan.lock` 依赖底线）、`scripts/security-check.sh`（敏感文件/硬编码密钥/`.gitignore`）；检查前端/SDK 依赖（`frontends/*/package-lock.json`、`clients/*`）是否存在已知高危 CVE 或 Dependabot 告警。
- [ ] **认证授权与协议安全深审**：对照 `.claude/agents/security-reviewer.md` 与 `.claude/agents/compliance-checker.md` 重点核查：
  - 授权码一次性原子消费、PKCE 强制与降级防护、`redirect_uri` 精确匹配、state/nonce 防 CSRF；
  - Client 认证（`client_secret` 常量时间比较、`private_key_jwt` 防重放 `jti` 校验与 `aud/iss/sub/exp` 严格检查）；
  - Refresh Token 轮换与重用家族吊销、Audience（RFC 8707）默认 fail-closed、Token Exchange 防提权与 `act` 单跳约束；
  - 提权与越权边界（Admin API 双门控 role+scope、委派管理员 scope 越权、CSV 批量导入角色校验、SCIM 权限边界、多租户 org 隔离）。
- [ ] **密码学与密钥管理**：密码哈希（PBKDF2-SHA256 310K、legacy SHA-256 默认拒绝）、CSPRNG 使用、JWK 自动轮换与 Vault AppRole 凭据保护、AES-GCM nonce 唯一性、HMAC 签名常量时间比较（Webhook/盲索引）。
- [ ] **输入验证、注入与 SSRF/XSS/CSRF**：raw SQL 仅限 6 种豁免、SSRF 防护（Upstream OIDC discovery / Webhook 外发 / JWKS URI 是否拦私网/回环/元数据 IP 与重定向绕过）、CSP 与模板转义、Cookie 安全属性（HttpOnly/Secure/SameSite）。
- [ ] **历史审计遗留复核**：回查 `docs/internal/audits/security-audit-2026-09.md` 与 `docs/internal/audits/code-risk-review-2026-11.md` 中标记为"待处理/开放"的高危条目（如 TOTP 明文加密、webhook 内存安全、提权链等）是否已全部真修复。

### 维度 6：可观测性与审计（D6 - Observability & Audit）
核对生产可观测性、审计防篡改与排障就绪度：
- [ ] **审计事件契约与全覆盖**：`audit_event_guard.py` 通过；核对 `AuditActions.h` 注册表是否覆盖所有安全敏感操作（登录/登出/失败锁定/MFA/恢复码/密码重置/Token 吊销/客户端与密钥变更/角色与权限变更/组织与成员变更/Upstream/Webhook/SCIM/GDPR 导出/邀请注册）。
- [ ] **审计防篡改链（Hash Chain）**：核对分流（`FULLA_AUDIT_CHAIN_STREAM_ID`）哈希链写入原子性、并发序号竞态防护、`scripts/ops/verify-audit-chain.py` 离线校验工具可用性及文档口径。
- [ ] **Metrics（Prometheus 原生指标）**：核对延迟直方图（bounded histograms）、认证/Token/缓存失效/限流/Webhook 投递/DB 连接池关键指标完整度，确认无高基数标签爆炸风险（如将 `user_id`/`client_id` 无界打入 label）。
- [ ] **OTel Tracing 与结构化日志**：核对 OTLP/HTTP 异步导出背压与关闭时（off）零热路径开销；核对 JSON 结构化日志字段规范与**敏感信息脱敏**（绝不打印密码、`client_secret`、access/refresh/id token、authorization code、MFA secret、加密密钥）。
- [ ] **健康探针与排障文档**：核对 `/health`、`/ready`（DB/Redis 依赖探测口径是否清晰，避免滚动升级时假健康）、Grafana/Prometheus 配置与 `docs/operate/observability.md` 一致性。

### 维度 7：性能与容量基线（D7 - Performance & Capacity）
对齐 `docs/contribute/versioning-and-release.md §11.0` 阻断门：
- [ ] **五场景 ABBA 压测门槛（≥90%）**：核查相对上一正式 tag 的五场景（discovery / client_credentials / introspect / refresh / userinfo）压测证据是否已就绪；对于 PATCH 版本评估是否触及热路径（若触及认证/Token/存储/中间件热路径，必须重跑 ABBA 对比）。
- [ ] **热路径静态审查**：审查请求热路径（Filter、TokenService、Observability、ConfigManager、Cache 读取）是否存在新增全局锁竞争、重复 JSON 深拷贝、同步 DNS/网络 IO 或不必要 DB 往返。
- [ ] **容量与内存留存特征**：检查 `benchmarks/capacity/` 工具与 `docs/benchmark/capacity-evidence.md` 口径一致性，以及大对象/缓存/会话内存上限配置是否合理。

### 维度 8：部署、运维与升级路径（D8 - Deployment, Ops & Upgrade Path）
核对生产交付物与升级平滑度：
- [ ] **部署配置一致性门禁**：`check_env_wiring.py`、`check_proxy_route_parity.py`、`manage-parity-check.sh`、`check-dockerignore-sync.sh` 全绿；检查 `check_env_wiring.py` 中豁免项（waivers）是否合理且均有跟踪说明。
- [ ] **Docker Compose & Helm 生产可用性**：检查 `deploy/docker/docker-compose.{dev,prod,ha}.yml`、`deploy/helm/fulla/`（HPA/PDB/Migration Job Secret 最小权限/Key 格式校验/默认凭据拦截/镜像 tag）、`deploy/env/*.example` 是否开箱即用。
- [ ] **升级路径与破坏性变更核验**：逐条审阅 `CHANGELOG.md [Unreleased]` 中的运维/部署变更（如容器/网络/卷名变更、环境变量弃用、默认行为收紧），确认停机窗口/迁移步骤/回滚方案清晰且与版本号 SemVer 策略匹配（是否属于 PATCH 可承接范围，或需升级 MINOR）。
- [ ] **运维 Runbook 核实**：抽检 `docs/operate/deployment.md`、`docker-deployment.md`、`deployment-windows-docker-desktop.md`、`ha-backup-restore.md`、`verification-checklist.md` 中引用的文件名、seed 脚本、client ID、容器名与命令是否全部真实存在。

### 维度 9：契约、生态与文档一致性（D9 - Contracts, Ecosystem & Docs）
核对对外契约、多语言 SDK、双语文档站与开源合规：
- [ ] **OpenAPI 与 SDK 同步门禁**：`check_spec_governance.py`、`regen_clients.py --check`、`api_diff.py`、版本载体一致性（`cmake/Version.cmake` vs 9 处清单）全绿；确认 `apps/server/docs/api/openapi.json` 无陈旧漂移。
- [ ] **四端 SDK 健康度**：检查 C++ SDK（`libs/*/include/fulla/**` + `sdk-smoke`）、Python（`clients/python`）、Go（`clients/go`）、TypeScript（`clients/ts`）的版本号、MIT 许可声明与最新 CI 冒烟状态。
- [ ] **双语文档站与 AI 文档**：`check-doc-links.sh`、`check-zh-mirror-consistency.mjs`、`llms.txt` 新鲜度检查全绿；抽检 `README.md`/`README.zh-CN.md`/`CHANGELOG.md`/`docs/intro.md` 与最新实现是否同步。
- [ ] **开源许可与版权合规**：核对 `LICENSE`（AGPL-3.0）、`LICENSING.md`、`THIRD-PARTY-NOTICES.md`、ADR-0015（SPDX 头）与 ADR-0016（Thin SDK MIT 边界）。

---

## 三、严重度分级与发版放行门禁（Go / No-Go）

### 严重度标准
| 级别 | 定义 | 典型示例 | 默认处置 |
|---|---|---|---|
| **P0 / Blocker** | 安全漏洞（可利用越权/注入/密钥泄露/绕过）、数据损坏或丢失、生产崩溃（UAF/死锁/未捕获异常 SIGABRT）、CI 必选门红灯、部署即不可用 | SQL 注入、Token 伪造、多副本状态失效导致鉴权绕过、迁移重放失败、Helm 渲染报错 | **阻断发版，必须本版修复并验证** |
| **P1 / High** | 协议/功能重要偏离、高概率回归风险、SemVer/升级路径误导、关键可观测/审计盲区、重要契约或文档错误导致用户照做失败 | RFC 边界违例、敏感操作缺审计事件、升级手册缺关键步骤、PATCH 包含破坏性运维变更未评估版本策略 | **建议本版修复；若延后必须由用户显式批准并在 Release Notes 披露** |
| **P2 / Medium** | 非核心边缘缺陷、工程技术债、陈旧辅助脚本、非热路径小优化、非阻断文档小漂移 | 失效 legacy 工具脚本、非核心模块测试补强、轻微文档滞后 | **登记 GitHub tracking issue（英文，套用 `.github/ISSUE_TEMPLATE/tracking.md`），排入下版本** |
| **P3 / Low / Info** | 建议性改进、代码整洁度、后续 Roadmap 观察项 | 命名微调、可维护性建议 | **记入报告供参考，不建单或合并进 Backlog** |

### 放行结论（Go / Conditional Go / No-Go）
- **GO**：0 个 P0，0 个未获批延后的 P1，所有必选自动化门禁 PASS，目标版本对应的动态验证（CI + 必要压测/E2E）全绿。
- **CONDITIONAL GO**：0 个 P0，存在少量已明确方案的 P1 或待补跑的动态验证项（明确列出放行前必做清单）。
- **NO-GO**：存在 ≥1 个 P0，或必选自动化门禁 FAIL，或版本号级别与实际变更语义存在冲突（如 PATCH 携带未裁定的破坏性变更）。

---

## 四、执行编排指南（Agent 实操）

### Step 1：运行自动化聚合脚本（Phase 1）
```bash
python tools/release-audit/run_audit_checks.py --target-version <vX.Y.Z> --include-ci --format markdown
```
- 先跑 `--selftest` 确认工具自身健康（如刚改动脚本）。
- 记录每个门禁的 PASS/FAIL/WARN/SKIP 及 CI 最近一次 `master` 运行矩阵（`CI` / `Security` / `Sanitizer` / `Interop` / `Coverage` / `Feature Matrix` / `Clients SDK` / `Website`）。

### Step 2：并行深度审查（Phase 2）
为防止单上下文过载且保证深度，启动 **4 路并行只读 `research` 子代理** 分工深挖（每路强制要求 `file:line` 证据与反误报复核）：
1. **Track A（业务范围 D1 + 契约与文档 D9）**：核对 Roadmap P0–P3 交付闭环、RFC 协议实现、双前端功能覆盖、四端 SDK 与双语文档/CHANGELOG 一致性。
2. **Track B（架构实现 D2 + 数据架构 D3）**：核对分层与异步 DB 规范（抽查新代码）、Postgres/Redis/Memory 三后端一致性、HA 无状态化、V045–V055 迁移与索引/缓存/PII 加密/备份恢复、ADR 漂移。
3. **Track C（安全扫描 D5 + 可观测与审计 D6）**：深审认证授权/密码学/SSRF/提权边界、历史审计遗留项复核、AuditActions 全链路覆盖、Hash Chain 原子性、Metrics/OTel/结构化日志脱敏、依赖安全。
4. **Track D（质量工程 D4 + 性能容量 D7 + 部署运维 D8）**：核对测试/覆盖率/Sanitizer 现状、热路径性能静态检查与五场景压测证据、Compose/Helm/环境变量接线与升级路径、`[Unreleased]` 版本 SemVer 合理性、遗留工具与技术债。

### Step 3：汇总、去重与报告落盘（Phase 3–4）
- 交叉校验 4 路发现，去除误报（任何高危发现由主代理直接 `read_file` 复核原代码行！）。
- 按下方模板生成报告至 `docs/internal/audits/release-audit-<target-version>-<YYYY-MM-DD>.md`，并在 `docs/internal/audits/README.md` 登记一行索引。
- 向用户呈现精炼的执行摘要 + 分级裁定清单，**等待用户裁定后再启动修复与发版**。

---

## 五、标准化审计报告模板

报告落盘路径：`docs/internal/audits/release-audit-<target-version>-<YYYY-MM-DD>.md`

```markdown
# fulla 发版前全面审计报告（<target-version>）

- **审计日期**: YYYY-MM-DD
- **目标版本**: `<target-version>`（当前 SSoT: `<x.y.z>`，基线 tag: `<vPrev>`，累计提交: `+N`）
- **Git HEAD**: `<sha>` (`<branch>`)
- **审计模式**: 分层执行（本地自动化全门禁 + 9 维代码深度审查 + CI 动态证据核验）
- **综合放行结论**: **GO / CONDITIONAL GO / NO-GO**

## 1. 执行摘要与 9 维评分卡

| 维度 | 状态（绿/黄/红） | P0 | P1 | P2 | P3 | 一句话结论 |
|---|---:|---:|---:|---:|---:|---|
| D1 业务及功能范围完整性 | | | | | | |
| D2 架构设计及实现范围完整性 | | | | | | |
| D3 数据架构分析 | | | | | | |
| D4 质量与工程分析 | | | | | | |
| D5 安全扫描 | | | | | | |
| D6 可观测性与审计 | | | | | | |
| D7 性能与容量基线 | | | | | | |
| D8 部署、运维与升级路径 | | | | | | |
| D9 契约、生态与文档一致性 | | | | | | |

## 2. 自动化门禁与 CI 动态证据汇总
（直接粘贴 `run_audit_checks.py --format markdown` 结果 + CI 各 workflow 最新状态表 + 发版前待补跑的动态验证清单）

## 3. 发现总表（按严重度排序）
| ID | 级别 | 维度 | 标题 | 位置 | 建议处置 |
|---|---|---|---|---|---|
| F-01 | P0 | D5 | ... | `path:line` | 本版必修 |

## 4. 分维度详细审查记录（D1–D9）
（每维含：核查范围、已验证通过项、具体发现与 `file:line` 证据、修复建议）

## 5. 版本号裁定与发版交接清单
- **版本号建议**（对照 `docs/contribute/versioning-and-release.md §2–§3` 评估 PATCH vs MINOR）
- **本版修复建议清单（供用户裁定）**
- **建议转 GitHub Tracking Issue 清单**（套用 `.github/ISSUE_TEMPLATE/tracking.md`）
- **发版前必补动态项**（如五场景 ABBA 压测 / Docker E2E / CI 绿灯确认）
- **发版工程交接**：确认全部闭环后按 `.claude/skills/release-engineering/SKILL.md` 执行六点同步与发版。
```

---

## 六、关联技能与参考
- 发版工程实战：`.claude/skills/release-engineering/SKILL.md`
- 推送前快门：`.claude/commands/preflight.md`
- CI 同步点硬清单：`.claude/rules/sync-points.md` & `.claude/skills/ci-gate-sync/SKILL.md`
- 压测方法论：`.claude/skills/benchmark-methodology/SKILL.md`
- 全量测试：`.claude/skills/full-test/SKILL.md`
- 版本与发版政策：`docs/contribute/versioning-and-release.md`
- 跟踪 Issue 骨架：`.github/ISSUE_TEMPLATE/tracking.md`
