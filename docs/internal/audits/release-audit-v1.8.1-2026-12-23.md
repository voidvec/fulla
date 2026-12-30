# fulla 发版前 9 维全面审计报告（IAM Roadmap 收官 / 目标拟定 v1.8.1 → 建议评估 v1.9.0）

- **审计日期**: 2026-12-23
- **拟定目标版本**: `v1.8.1`（当前 SSoT: `1.8.0`，基线 tag: `v1.8.0`，累计提交: `+26`；**经核查存在 SemVer 升级裁定项，详见 §5.1**）
- **Git HEAD**: `329d77b2` (`master`)
- **代码规模快照**: 55 个迁移（最新 `V055__compliance_encryption_audit_chain.sql`）、39 个 Controller、129 paths / 177 OpenAPI operations、16 份 ADR、169 个 C++ 测试文件、23 Admin + 23 User Playwright E2E spec、74 个 `drogon_ctl` ORM 模型文件
- **审计模式**: 分层执行（24 项本地自动化门禁全跑 + 4 路并行 9 维代码深度审查 + GitHub CI/Issue 动态证据核验 + 主代理逐行源码复核 P0/P1）
- **初检放行结论**: **NO-GO**
- **2026-12-23 复核闭环状态**: **CONDITIONAL GO（目标版本已裁定为 `v1.9.0`）** — 本轮全部 P0 代码/契约/部署缺陷（F-01..F-03、F-04 CI 修复）及核心 P1（F-05..F-15、F-19、F-20）已在本地修复并分 4 笔提交落地（`a95d7bd7`、`dc0d250a`、`082fedd9`、`3af76796`，另 SOP 资产独立提交 `30e855d2`）；24 项本地自动化门禁 **23 PASS / 0 FAIL / 1 WARN（advisory）**，C++ 编译与单测 + 双前端单测/构建/体积门全绿；全部延后长尾 P1/P2 已登记英文 GitHub Tracking Issues（`#560`–`#564`）。放行前仅剩动态验证收尾：推送后确认 CI/Interop/Sanitizers(TSan) 全绿 + 按 §11.0 完成 `v1.9.0` 五场景 ABBA 压测门禁 + 执行 `release-engineering` 版本六点同步与发版。
- **2026-12-30 复核**: **本报告已闭环，冻结为发版审计 SOP 的参考实例。** 文件名里的 `v1.8.1` 是拟定目标的历史痕迹——从未存在该 tag，§5.1 把目标改判为 `v1.9.0`；`v1.9.0` 已于 2026-12-23 发布，`#560`–`#564` 全部关闭。唯一仍在的遗留：`conan.lock` 的 `libcurl/8.6.0` 未升级（§6 "唯一透明留项"），v1.10.0 的 Drogon 1.9.14 升级刷新了 lock 但 libcurl 版本未变，仍需跨平台统一刷新。

---

## 1. 执行摘要与 9 维评分卡

IAM Roadmap（P0–P3 共 31 个工作包）主体工程实现扎实：P0–P2 及 P3-1..P3-7 全部后端闭环落地，GitHub 上 IAM Roadmap 议题已清零（当前 68 个开放 issue 中 64 个属于下一阶段的 Drogon/协程/架构重构/AI 路线图，仅 4 个存量非路线图跟踪单：`#425`/`#359`/`#340`/`#303`）。历史高危安全项（2026-12-03 复核中的 P0 `R1` 提权链与 `N1` Webhook 堆破坏，以及 `N2`–`N5`）均已代码实证闭环。

但本次全检在**生产缓存热路径、独立 Redis 后端、版本与发版流水线、审计哈希链、上游 OIDC SSRF 防护、合规密钥 fail-open、以及部署/文档同步**上发现了多项实质性缺陷，**当前不可直接切 tag 发版**。

| 维度 | 状态 | P0 | P1 | P2 | P3 | 一句话结论 |
|---|---|---:|---:|---:|---:|---|
| **D1 业务及功能范围完整性** | 黄 | 0 | 2 | 2 | 2 | P0–P3 后端 30/31 闭环、P3-8 审计链缺端到端闭环；Admin 客户端页因 `#541` 分页发生 >50 静默截断；多项 P2/P3 能力仍 API-only |
| **D2 架构设计及实现范围完整性** | 红 | 2 | 4 | 3 | 1 | `RedisCachedClientRepository` 生产热路径存在格式化串/命令注入（P0）；`RedisClientRepository` 空密钥绕过（P0）；`mappedClaimNames_` 跨线程竞争、60+ 嵌套 `Mapper` 缺 try-catch、HA 残留无界进程缓存 |
| **D3 数据架构分析** | 黄 | 0 | 4 | 5 | 0 | 55 迁移幂等合规，但 V055 审计链缺索引且时间格式冲突、`V016` 归档函数因表结构漂移永久报错、SCIM 全表无 LIMIT、盲索引漏写 4 处 |
| **D4 质量与工程分析** | 黄 | 0 | 2 | 3 | 1 | `master` 最新 `CI`（macOS cancelled）与 `interop`（`multi-replica-e2e` PG 竞态）失败、TSan 未在最新 HEAD 绿灯；`tools/` 留存 `OAuth2Plugin/` 死脚本、`cleanup-docker.sh` 根目录必败 |
| **D5 安全扫描** | 黄 | 0 | 2 | 9 | 3 | 历史 P0（R1/N1）与 Token Exchange/Webhook SSRF/GDPR 导出表现优秀；但上游 OIDC 出站无 SSRF/超时防护、合规加密密钥写错静默 fail-open 明文落库 |
| **D6 可观测性与审计** | 黄 | 0 | 1 | 4 | 3 | 有界指标与 OTLP 队列设计优良；但审计链存在非 ASCII UTF-8/时间格式/异步丢写 3 重断链缺陷，JSON 日志硬编码 `"level":"INFO"` 吞掉错误级别，7 类安全操作缺审计事件 |
| **D7 性能与容量基线** | 红 | 1 | 1 | 1 | 1 | `#539` 触及 S3 `/oauth2/introspect` 热路径但缺发版前五场景 ABBA 门禁数据与报告；开启 JSON/OTel 时 `RequestId` 全局锁争用 |
| **D8 部署、运维与升级路径** | 红 | 1 | 3 | 2 | 1 | `#537` 30 变量接线已清零；但 `dockerignore-sync` 红灯、SemVer 与 `[Unreleased]` 冲突且 `release.yml` 会静默丢弃 Docker 改名停机升级警告 |
| **D9 契约、生态与文档一致性** | 黄 | 0 | 4 | 3 | 2 | OpenAPI/三端 SDK/中英文档结构门禁绿灯；但 `llms-full.txt` 过期（CI 必挂）、`openapi.json` 停留在 v1.7.0 缺 7 个接口、TS SDK Quickstart 代码编译/运行双错、README 商业口径与 D1 冲突 |
| **合计（去重前分维计数）** | **NO-GO** | **4** | **23** | **32** | **15** | **去重后核心 P0 共 4 项、核心 P1 共 16 项（见 §3 总表）** |

> 注：跨维度重叠发现（如审计哈希链同时涉及 D1/D3/D6，合规密钥 fail-open 涉及 D3/D5，Redis 注入涉及 D2/D5）已在 §3 去重合并，避免重复计票。

---

## 2. 自动化门禁与 CI 动态证据汇总

### 2.1 本地自动化聚合门禁（`tools/release-audit/run_audit_checks.py`）

执行命令：`python tools/release-audit/run_audit_checks.py --target-version v1.8.1 --format text`  
汇总结果：**PASS=20 / FAIL=2 / WARN=2 / SKIP=0（Total 24）**

| 维度 | Check ID | 级别 | 状态 | 耗时 | 结论摘要 |
|---|---|---|---:|---:|---|
| D2-Architecture | `arch-guard` | Required | **PASS** | 1.1s | Domain 分层依赖规则全部满足 |
| D2-Architecture | `double-move-guard` | Required | **PASS** | 1.5s | 0 处兄弟 lambda double-move |
| D3-Data | `migration-check` | Required | **PASS** | 0.1s | 55 迁移（V001..V055）基线与幂等性校验通过 |
| D3-Data | `orm-provenance` | Advisory | **PASS** | 0.0s | 74 个 ORM 模型文件均保留 `drogon_ctl` 来源头 |
| D4-Quality | `api-test-parity` | Advisory | **WARN** | 0.0s | `.ps1` 与 `.sh` 端点脚本存在 PUT URL 差异（含脚本自身解析 bug） |
| D4-Quality | `drogon-macro-bool` | Required | **PASS** | 0.4s | 185 测试文件无不安全布尔宏操作数 |
| D4-Quality | `frontend-size` | Advisory | **WARN** | 0.0s | user 481.0/504.5 KB 通过；admin 未本地 `npm run build` 无 `dist/` |
| D4-Quality | `test-naming` | Required | **PASS** | 0.1s | 全部测试命名符合规范 |
| D4-Quality | `ui-sync` | Required | **PASS** | 0.1s | 双前端共享组件与错误码字典字节一致 |
| D5-Security | `dependency-eol` | Required | **PASS** | 0.1s | `conan.lock` 19 个锁定依赖通过 EOL 底线 |
| D5-Security | `secret-hygiene` | Required | **PASS** | 2.1s | 0 错误，2 警告（测试字母表字面量误报 + 缺 `config.example.json`） |
| D6-Observability | `audit-chain-verifier` | Required | **PASS** | 0.1s | `verify-audit-chain.py` 语法通过 |
| D6-Observability | `audit-event-guard` | Required | **PASS** | 1.9s | `AuditActions.h` 注册表与全部发射点一致 |
| D8-Deployment | `dockerignore-sync` | Required | **FAIL** | 0.2s | **真缺陷**：`.dockerignore` 与 `deploy/docker/.dockerignore` 漂移（后者缺 `node_modules/`、`docs/`、`website/`、`clients/`、`benchmarks/`、`blog/` 等） |
| D8-Deployment | `env-wiring` | Required | **PASS** | 0.8s | 全部后端 `FULLA_*` 环境变量接线完整（#537 已清零） |
| D8-Deployment | `manage-parity` | Required | **PASS** | 1.8s | `manage.sh` / `manage.ps1` 命令一致 |
| D8-Deployment | `proxy-route-parity` | Required | **PASS** | 0.2s | 反代路由前缀对齐 |
| D9-Contracts | `api-diff` | Required | **PASS** | 0.3s | 299 公共头文件与 v1.8.0 基线一致 |
| D9-Contracts | `doc-links` | Required | **PASS** | 14.8s | 447 条跟踪 Markdown 相对链接全部有效 |
| D9-Contracts | `llms-txt-freshness` | Required | **FAIL** | 0.1s | **真缺陷**：`website/static/llms-full.txt` 过期（已无损恢复，需重跑 `node scripts/gen-llms-txt.mjs`） |
| D9-Contracts | `sdk-drift` | Required | **PASS** | 12.6s | Python（438 文件）/ Go / TS（16 文件）SDK 与 `openapi.yaml` 一致 |
| D9-Contracts | `spec-governance` | Required | **PASS** | 1.0s | `routes=181 docs=179 yaml=177`，`info.version=1.8.0 == cmake` |
| D9-Contracts | `version-carriers` | Required | **PASS** | 0.0s | 9 处版本清单均对齐 `1.8.0` |
| D9-Contracts | `zh-mirror-consistency` | Required | **PASS** | 0.1s | 58 EN / 58 zh-CN 文档结构一致，0 警告 |

### 2.2 GitHub Actions `master` 动态验证现状（2026-12-23 实测）

| Workflow | 最新运行 Commit | 状态 | 说明与根因 |
|---|---|---|---|
| **CI** (`ci.yml`) | `329d77b2` (HEAD) | **FAIL (cancelled)** | Static Checks ✅ / Frontend ✅ / Windows ✅ / Linux ✅ / **macOS cancelled** → SDK Smoke skipped |
| **interop** (`interop.yml`) | `329d77b2` (HEAD) | **FAIL** | `rp-interop` ✅ / `upstream-oidc-e2e` ✅ / **`multi-replica-e2e` 失败**（`.github/workflows/interop.yml:287-292` 的 `pg_isready` 命中 initdb 临时 Unix Socket 后在重启窗口报 `/run/postgresql:5432 - no response`，且缺 Redis 等待循环） |
| **Security** (`security.yml`) | `329d77b2` (HEAD) | **PASS** | `dependency-eol` ✅ / `secret-hygiene` ✅ |
| **Coverage** (`coverage.yml`) | `bd151fc5` (HEAD-1) | **PASS** | 仅覆盖 `libs/`（不含 `apps/server/src`） |
| **Optional Feature Matrix** | `bd151fc5` (HEAD-1) | **PASS** | 全部裁剪组合通过 |
| **Sanitizers** (`sanitizer.yml`) | `bd151fc5` / `450ac1f4` | **未在最新 HEAD 绿灯** | `450ac1f4` TSan 失败（由 `#558` 修复）；`bd151fc5` 运行被 `#559` 取消，**尚未验证 `#558` 合入后的 ASan+UBSan+TSan 全绿** |
| **Clients SDK** (`clients-sdk.yml`) | `238a8b37` | **PASS** | `#540` 后未触发重跑，但本地 `regen_clients.py --check` 通过 |
| **Website** (`website.yml`) | `0655e917` | **PASS（但当前 HEAD 已过期）** | `website/static/llms-full.txt` 在后续变更中漂移 |

---

## 3. 去重后核心发现总表（P0 & P1 全量清单）

> 以下所有 **P0（4 项）** 及核心 **P1（16 项）** 均经主代理直接核实原始代码行，零误报。P2/P3 完整明细见 §4。

### P0 — 发版阻断项（必须本版解决）

| ID | 维度 | 标题 | 精确位置 | 影响面 | 建议处置 |
|---|---|---|---|---|---|
| **F-01** | D2/D5 | **生产 Redis 客户端缓存热路径格式化串 / 命令注入漏洞** | `libs/storage-redis/src/RedisCachedClientRepository.cc:282-283`、`libs/storage-redis/src/RedisClientRepository.cc:63,123,142,149,154,211` | 未认证攻击者在 `/oauth2/authorize` 或 `/oauth2/token` 传入含 `%s`/`%n` 或空格的 `client_id`，在启用 Redis 缓存的生产部署中直接传入 hiredis `redisvFormatCommand` 导致栈读崩溃（远程 DoS）或 Redis 参数注入 | **本版必修**（全部改为参数化 `"GET %s", key.c_str()` 等） |
| **F-02** | D2/D5 | **独立 Redis 存储后端机密客户端空密钥认证绕过** | `libs/storage-redis/src/RedisClientRepository.cc:140-151`（联动 `ConfigManager.cc:687` HA 门禁未拦截 `storage_type="redis"`） | `storage_type="redis"` 模式下，空 `clientSecret` 仅执行 `EXISTS` 不校验 `client_type == PUBLIC`，任何机密客户端免密通过认证；且 `getClient()` 缺失全部 v1.7/v1.8 安全字段 | **本版必修**（修复 `validateClient` 校验 `client_type=="PUBLIC"`，并在 HA 门禁收紧为 `storageType != "postgres"`） |
| **F-03** | D8/D9 | **SemVer 冲突 + `CHANGELOG` 漏记 8 个提交 + `release.yml` 静默丢弃 Docker 停机升级警告** | `CHANGELOG.md:12-26`、`.github/workflows/release.yml:480-500`、`docs/contribute/versioning-and-release.md:70-94,149,250` | `v1.8.0..HEAD` 含 3 个 `feat:`（`#540` 新端点+三端 SDK 新 API、`#541`、`#542`）+ Helm 键废弃 + Docker 改名停机窗口；当前 `CHANGELOG` 将停机警告放于 `### Changed` 下导致 `release.yml` 拼接出空 Breaking 段，运维按常规滚动升级会直接切断线上 DB | **本版必修**（裁定版本号 + 重编 CHANGELOG 将停机警告置顶 `### ⚠️ Breaking` + 补齐全部提交） |
| **F-04** | D7/D4 | **缺失当前候选版五场景 ABBA 压测门禁 & `master` CI/Interop/TSan 未全绿** | `docs/contribute/versioning-and-release.md:265-280`、`TokenEndpointController.cc:583-695`（`#539`）、`.github/workflows/interop.yml:287-292` | `#539` 修改了 S3 `/oauth2/introspect` 热路径，按 §11.0 需补齐五场景压测证据（或显式评估）；同时 `master` 当前 `interop` 因 `multi-replica-e2e` PG initdb 竞态红灯、TSan 在 `#558` 后未跑完绿灯 | **本版必修**（修 `interop.yml:287-292` 就绪探针、确认 CI/TSan 全绿、按 §11.0 完成或裁定压测门禁） |

### P1 — 高危项（强烈建议本版修复，或经用户显式批准延后）

| ID | 维度 | 标题 | 精确位置 | 影响面 | 建议处置 |
|---|---|---|---|---|---|
| **F-05** | D6/D3/D1 | **审计哈希链（V055 C3）端到端验链失效（UTF-8 / 时间戳精度 / 异步断链 / 零 checkpoint & 导出缺列）** | `libs/drogon/src/observability/AuditLogger.cc:123-167,196-203`、`scripts/ops/verify-audit-chain.py:40-82,152-185`、`libs/drogon/src/admin/AuditService.cc:80-102,541-560`、`V055:20-35` | `details` 含非 ASCII（中文）或微秒级 PG 导出时间戳即验链必败；单次异步写失败永久断链；`audit_chain_checkpoints` 运行时零写入；管理 API/CSV 不导出 `chain_*` 且缺索引 | **建议本版修核心验链一致性**（`emitUTF8=true` + 时间戳对齐 + 补索引）；checkpoint 定时任务与 JSONL 导出可评估本版或转单 |
| **F-06** | D5/D3 | **合规加密/盲索引密钥格式非法时静默 fail-open 明文落库 + 4 处写入漏写盲索引** | `apps/server/src/bootstrap/IdentityAssembly.cc:1036-1055`、`MfaController.cc:516-528`、`PostgresSocialAccountRepository.cc:203`、`GitHubController.cc:540`、`PostgresIdentityRepository.cc:856`、`AdminBootstrapper.cc:244,252` | 运维配置 `FULLA_DATA_ENCRYPTION_KEYS` 拼错时服务端仅打 ERROR 并照常启动，新用户 TOTP 密钥静默明文落库且老用户登录失败；4 条建号/改邮箱路径漏写 `email_blind_index` | **建议本版修复**（非空非法密钥启动 fail-closed 退出；补齐 4 处盲索引写入；移除/修正 `MfaController` 裸 secret 分支） |
| **F-07** | D5 | **上游 OIDC 出站 HTTP 存在 SSRF、无超时挂死与 `npos+3` URL 越界（历史 N7）** | `apps/server/src/bootstrap/IdentityAssembly.cc:1419-1476`、`OidcUpstreamAuthService.cc:182-185` | 恶意/被入侵上游 discovery 可指向 `169.254.169.254`/内网服务窃取 `client_secret` 或挂死事件循环；无响应大小上限 | **建议本版修复**（复用 Webhook 已验证的 libcurl + `isPublicAddress` + `CURLOPT_RESOLVE` + 10s 超时 + 响应上限） |
| **F-08** | D2 | **`OAuth2Plugin::mappedClaimNames_` 无锁跨线程读写竞争（UB/崩溃）** | `libs/drogon/src/plugin/OAuth2Plugin.cc:1767-1776`、`OAuth2Plugin.h:616,715` | 管理员改 claim mapping 期间并发请求 Discovery 导致 `std::vector` 并发读写 UAF | **建议本版修复**（改 `atomic` `shared_ptr<const vector>` 或加锁按值返回） |
| **F-09** | D2 | **多副本 HA 残留无界进程内负缓存 DoS（`ownerStatusCache_`）与 GDPR 限流内存增长** | `libs/drogon/src/plugin/OAuth2Plugin.cc:1790-1920`、`UserSelfServiceController.cc:2075-2098` | 传入随机 `client_id` 持续填满无容量上限的 `ownerStatusCache_` 负缓存；跨副本挂起应用存在 60s 放行窗口 | **建议本版修复**（不缓存 `NoRow` 或设固定容量上限 + 定期清理） |
| **F-10** | D1 | **Admin 客户端列表页未适配 `#541` 分页，>50 客户端静默截断** | `frontends/admin/src/pages/applications/ApplicationsPage.vue:148-158` vs `ClientManagementService.cc:176-199` | 超过 50 个应用时控制台完全不可见后续客户端且无任何提示 | **建议本版修复**（补齐分页参数与翻页控件） |
| **F-11** | D8/D9 | **两项本地自动化必选门禁红灯：`.dockerignore` 漂移 & `llms-full.txt` 过期** | `.dockerignore` vs `deploy/docker/.dockerignore`、`website/static/llms-full.txt` | Docker 独立上下文构建会打包 `node_modules/`/`docs/`/`website/`；`website.yml` 在下次文档/发版 tag 时会因 `llms-full.txt` 漂移失败 | **本版必修**（同步 `.dockerignore` + 运行 `node scripts/gen-llms-txt.mjs`） |
| **F-12** | D9 | **`apps/server/docs/api/openapi.json` 停留在 v1.7.0（缺失 4 paths / 7 ops）** | `apps/server/docs/api/openapi.json` vs `apps/server/openapi.yaml` | Swagger UI / 静态 JSON 消费者看不到 `delegation-policies`、`/api/me/export`、`/api/me/applications/scopes` | **建议本版修复**（重新导出 `openapi.json`） |
| **F-13** | D9 | **`clients/ts/README.md` Quickstart 编译/运行双错 + npm 404 链接** | `clients/ts/README.md:3,37` vs `clients/ts/src/auth.ts:347-350` | 外部用户复制首页代码立即 `tsc` 报错且运行时 `codeVerifier` 为 `undefined` | **建议本版修复**（改 `{ state, codeVerifier: pkce.verifier }` + 完整 GitHub URL） |
| **F-14** | D9 | **`README.md` / `README.zh-CN.md` 商业口径仍将目录同步（SCIM）列为付费订阅，与决策 D1 冲突** | `README.md:504-505`、`README.zh-CN.md:475` vs `website/src/pages/commercial.js:22-40` | 对外开源承诺与商业页面自相矛盾 | **建议本版修复** |
| **F-15** | D6 | **JSON 结构化日志硬编码 `"level":"INFO"` 吞掉所有 ERROR/WARN 级别 + 明文引导密码绕过脱敏** | `apps/server/src/bootstrap/ObservabilitySetup.cc:107-119`、`StructuredLogger.cc:130-157`、`AdminBootstrapper.cc:271` | 开启 `FULLA_LOG_FORMAT=json` 后基于 `level=="ERROR"` 的告警全部失灵，且 `password: <pw>` 明文落入集中日志 | **建议本版修复**（解析 trantor 真实日志级别 + 扩展 `password:` 等脱敏规则） |
| **F-16** | D7 | **开启 OTLP 追踪或 JSON 日志时，每请求竞争全局 `RequestId` 互斥锁与 `obsState().mutex`** | `libs/drogon/src/error/RequestId.cc:48-95`、`apps/server/src/bootstrap/ObservabilitySetup.cc:151-158,200-205` | 默认关闭时无影响，但开启可观测特性后高并发多 IO 线程串行竞争单把全局锁 | **建议本版或下版修复**（`tracer` 改为启动后无锁读，`RequestId` 去全局锁） |
| **F-17** | D2 | **60+ 处 `Mapper<...>(db)` 构造（含核心存储层嵌套回调）缺独立 `try/catch` + 2 处异步裸 `[this]` 捕获** | `PostgresTokenRepository.cc:1065-1185`、`PostgresMfaRepository.cc:163-257`、`PostgresIdentityRepository.cc:387-657`、`ITokenRepository.h:176`、`CachedClaimMappingsProvider.h:28,58` 等 | DB 瞬断/异常时逃逸至事件循环触发 `SIGABRT`；`CachedClaimMappingsProvider` 析构竞态 UAF | **建议本版优先修核心存储层 + 2 处 `[this]`**，其余转 tracking issue 并纳入 `arch-guard`（与 AR-5 联动） |
| **F-18** | D3 | **`V016` `archive_expired_tokens(30)` 因 V036/V054 表结构漂移每周期永久报错 + SCIM `listUsers`/`listGroups` 无 `LIMIT` 全表加载** | `V016:22-48`、`PostgresTokenRepository.cc:1226-1271`、`PostgresScimRepository.cc:458-485,955-982` | 每次清理任务必然触发 PG 报错（被吞 WARN）；大租户一次 SCIM 列表查询即全表扫描+高内存峰值 | **可评估本版修或转单**（`archive_expired_tokens` 易修复；SCIM 查询下推可结合 `#425` 一并推进） |
| **F-19** | D8 | **生产 Compose 健康探针仅查 `/health`、Redis 缺 healthcheck、多处硬编码 `v1.8.1` 与过时 `#537` 声明、缺 Compose 回滚手册** | `deploy/docker/docker-compose.prod.yml:109-110,142,209-214,279-287`、`docs/operate/deployment.md:671,734,915-972` 等 | DB 断联时单机 Compose 仍报 healthy；文档服务名错写 `backend`；运维手册仍称 30 变量未接线 | **建议本版修复**（配合版本确定同步更新） |
| **F-20** | D4 | **`scripts/cleanup-docker.sh` 根目录执行必败 + `tools/` 多份指向已删除 `OAuth2Plugin/` 的死脚本** | `scripts/cleanup-docker.sh:45-46,64`、`tools/check-include-mirror.sh:12`、`tools/check-orm-exempt.{sh,ps1}`、`tools/refactor-baseline/capture.sh:281` | 标准根目录用法直接报错失败 | **建议本版修复 `cleanup-docker.sh`**，旧重构脚本清理或归档 |

---

## 4. 分维度详细审查记录（D1–D9）

### 4.1 D1 — 业务及功能范围完整性
- **IAM Roadmap P0–P3 闭环核对（31 个工作包）**：
  - **P0（9/9 闭环）**：P0-1 统一 `public_sub`、P0-2 UserInfo scope 门控、P0-3 恢复码登录（大小写不敏感+审计）、P0-4 audience、P0-5 元数据对账测试、P0-6 `authorize-context`、P0-7 WebAuthn 删除 & `post_logout_redirect_uris`、P0-8 ADR-0014、P0-9 三库互操作冒烟全部代码实证闭环。
  - **P1（8/8 后端闭环）**：品牌化消费链、邮件模板系统、自定义属性+claims 映射（User UI 缺编辑页）、组织管理补全、TS SDK + Next.js Demo、审计 CSV 导出+分区自动 DROP、DCR 文档+UI、RBAC enforcement 双链路落地。
  - **P2（6/6 后端闭环）**：P2-1 OIDC-in 通用联邦+Keycloak 26 E2E+Admin UI、P2-2 Webhook 事件外发（API-only）、P2-3 `ISessionStore`+Active Sessions UI、P2-4 进程内存态清零+双副本非粘性 E2E、P2-5 Consent-request 邮件/CSV 批量导入/邀请制注册（Admin 缺 CSV/邀请 UI）、P2-6 SCIM 2.0 开源落地。
  - **P3（7/8 闭环，P3-8 部分缺口）**：P3-1 RFC 8707 + `offline_access`、P3-2 PAR、P3-3 `private_key_jwt`、P3-4 Token Exchange、P3-5 HA 收口、P3-6 JWK 热轮换 + Vault KV v2、P3-7 OTel/JSON/直方图均已落地；P3-8 的 GDPR `/api/me/export` 完整，但审计链缺 checkpoint 调用与导出字段（F-05），且 PII 加密仅覆盖 `mfa_secret` + `email_blind_index`（`users.email` 仍明文，路线图原文称 `email/phone at-rest` 需对齐文档口径）。
- **其他 D1 P2/P3 发现**：
  - **[D1-P2-1]** 多项 P2/P3 能力为 API-only（Admin 缺 Webhooks、Delegation Policies、Registration Invitations、CSV 批量导入、客户端详情页 v1.8 字段 `allowed_resources`/`offline_access_policy`/`require_par`/`private_key_jwt`+`jwks`/`token-exchange`/`post_logout_redirect_uris`、日志 `#541` 新过滤器、`GET /api/admin/scopes/resources`；User 缺 `/api/me/export` 按钮与 `custom-attributes` 编辑页）。其中"User 有邀请码注册框但 Admin 无法发邀请码"存在体验断点。
  - **[D1-P2-2]** P3-8 PII 加密范围需在文档明确说明当前覆盖边界（`mfa_secret` AES-256-GCM + `email_blind_index` HMAC-SHA256）。
  - **[D1-P3-1]** `examples/nextjs-demo/README.md:60` 误写 `GET /api/callback`（实为 `GET /callback`），`src/lib/fulla.ts:59-66` 注释称用 SDK 实际用裸 `fetch`。
  - **[D1-P3-2]** 2026-11 前端差距调研 Phase 3 工程债（UF-09 裸 `axios` 双轨、AF-06 `EmailTemplatesPage` 无 memory 降级文案与专属 E2E）仍未清。

### 4.2 D2 — 架构设计及实现范围完整性
- **已核验通过**：全仓生产代码 0 处 `CoroMapper`；`arch_guard.py` & `double_move_guard.py` 通过；`#558` 已修复 `storage-memory` 全部锁内回调；`PostgresWebhookRepository` 使用 `FOR UPDATE SKIP LOCKED` 保障多副本防重复投递；`RedisCachedClientRepository`/`RedisCachedTokenRepository`（`cacheSchema=3`）完整序列化 v1.8 字段并采用 `DelayedDoubleDelete` + Lua 防回填。
- **核心发现**：F-01（P0 Redis 缓存格式串/注入）、F-02（P0 独立 Redis 空密钥绕过 + HA 门禁未拦 `storage_type="redis"`）、F-08（P1 `mappedClaimNames_` 竞争）、F-09（P1 `ownerStatusCache_` 无界负缓存 DoS）、F-17（P1 60+ `Mapper` 缺 try-catch + 2 处裸 `[this]`）。
- **其他 D2 P2/P3 发现**：
  - **[D2-P2-1]** 持锁调用回调：`DiscoveryController.cc:91-92`、`ParAuthTxStore.h:52-56`、`MemorySocialLinkStateStore.h:30-51`。
  - **[D2-P2-2]** 多存储后端语义分歧：`MemoryGrantRepository::consumeAuthCode`（`:81-99`）未校验 `expiresAt`；`Memory/RedisTokenRepository::revokeAccessToken` 未级联吊销 paired RT/family；`RedisTokenRepository::revokeTokenFamily` 未吊销关联 AT 且 `atomicRevokeRefreshToken` 非原子；RT 自省 `token_type` Memory 返回 `"Bearer"` 而 Redis 返回 `"Refresh"`；`RedisConsentRepository.cc:71-85` `"SETEX %s %d %d"` 传入 64 位 `size_t` 属 UB（应 `%lld`）；`RedisCachedTokenRepository.cc:627-642` 与 `:272-287` 重复死代码。
  - **[D2-P2-3]** Raw SQL 豁免越界：`TokenEndpointController.cc:2270,2289` 单行 `UPDATE oauth2_device_codes` 无 `RETURNING`。
  - **[D2-P3-1]** `TECH_SPECS.md`（`:20,62,82-92`）与 `ADR-0004/0006/0009` 存在旧文件名/旧计数/旧 `[this]` 规则漂移。

### 4.3 D3 — 数据架构分析
- **已核验通过**：V045–V055 迁移全部幂等且兼容单事务；`AesGcmDataEncryptor`（12B CSPRNG nonce + 16B tag + 非空 AAD + `OPENSSL_cleanse`）与 `computeEmailBlindIndex` 密码原语实现严谨；`backup-postgres.sh` / `restore-postgres.sh` 具备 `umask 077`、空库保护与 SHA-256 校验。
- **核心发现**：F-05（P1 审计链时间戳/断链/缺索引/零 checkpoint）、F-06（P1 盲索引 4 处漏写 + 配置错静默降级）、F-18（P1 `V016` 归档函数永久报错 + SCIM 全表无 LIMIT）。
- **其他 D3 P2 发现**：
  - **[D3-P2-1]** `AuditService.cc:244,250,395` 仍绑定本地墙钟 `trantor::Date`（同文件其他处已改 `utcTimestampForDb`）；`:363` `totalUsers` 统计漏 `deleted_at IS NULL`。
  - **[D3-P2-2]** 多处 `users` 查询漏 `deleted_at IS NULL`：`PasswordResetService.cc:113,265`、`EmailVerificationService.cc:214,281,339,421`、`PostgresMfaRepository.cc:26,99,163,190,223,250`、`AuthService.cc:197`。
  - **[D3-P2-3]** 6 张短期过期表缺定期清理（`oauth2_device_codes`、`password_reset_tokens`、`email_verification_tokens`、`oauth2_pushed_authorization_requests`、`oauth2_client_assertion_jtis`、`*_invitations`）；且 `ParSharedStores.h:463` 在 `private_key_jwt` 热路径每次全表 DELETE 过期 JTI。
  - **[D3-P2-4]** SCIM 离职吊销（`PostgresScimRepository.cc:1474-1512`）物理 `deleteBy` 且遗漏旧 numeric sub；批量 SQL 吊销未失效 Redis Token 缓存（存在最长 60s 缓存残留窗口）。
  - **[D3-P2-5]** 缺 FK 索引（`V048` `created_by`、`V050` `scim_groups.org_id`、`V054` `org_id`）、缺 CHECK（`V048` `used_count <= max_uses`、`V054` jsonb array）、`V046` 缺 `(updated_at) WHERE status='delivering'` 部分索引、`V050` `description_zh` 填了英文、`backup-postgres.sh` SHA256SUMS 漏 `backup-manifest.json`。

### 4.4 D4 — 质量与工程分析
- **已核验通过**：`libs/` 与 `apps/server/` 0 处有效 `TODO/FIXME/HACK`；TSan 抑制仅 5 条第三方规则并带符号防撞脚本；静态门禁体系完善。
- **核心发现**：F-04（`master` CI/Interop/TSan 未全绿）、F-20（`cleanup-docker.sh` 与 `tools/` 失效 `OAuth2Plugin/` 脚本）。
- **其他 D4 P2/P3 发现**：
  - **[D4-P2-1]** 覆盖率与 CI 盲区：`measure_coverage.py:48` 仅扫 `libs/`，完全遗漏 `apps/server/src/` 近万行核心业务代码；`storage-postgres`(54.1%)/`drogon`(57.8%) 覆盖率偏低且 PR 仅 advisory；TSan 与 Interop 非 PR 门禁；`interop.yml` 使用未钉 SHA 的 `@v7` action；`ci.yml:140` `pip install` 未锁定版本。
  - **[D4-P2-2]** 巨型函数热点：`SessionController.cc`（3,797 行，单函数 >1,070 行）、`TokenEndpointController.cc`（3,566 行，`token()` 1,771 行）、`OrgMemberService.cc`（2,529 行）——已在下一阶段 `AR-4.1..4.4`（`#551–#554`）立项。
  - **[D4-P2-3]** `docs-local/status/project-status.md` 严重过时（主体停留在 2026-12-03 v1.6.0 视角）。
  - **[D4-P3-1]** `tools/api-test-coverage-check.py:58` 布尔运算符优先级 bug 且漏 `/scim`。

### 4.5 D5 — 安全扫描
- **历史审计复核结论**：`code-risk-review-2026-11.md` 中的两项 P0（`R1` 角色/CSV 提权链、`N1` Webhook libcurl 堆破坏）与 4 项 P1（`N2`–`N5`）**全部真闭环**；`security-audit-2026-09.md` 的 `P1-5`（TOTP 加密）已部分闭环但留有 F-06 fail-open 缺口；历史 P2 项 `N7`（上游 OIDC SSRF）在本轮升级为 P1（F-07）。
- **已核验高质量实现**：RFC 8693 Token Exchange（单跳 `act`、fail-closed 策略、4 向 scope 交集、TTL 封顶）、Webhook libcurl SSRF/IP 固定、Vault KV v2 TLS/响应上限、PBKDF2 310K & 拒 legacy SHA-256、GDPR `/api/me/export` 字段白名单、模板 HTML 转义与 CORS 白名单、SCIM 写入白名单。
- **核心发现**：F-01（P0 Redis 缓存格式串/注入）、F-02（P0 独立 Redis 空密钥绕过）、F-06（P1 合规密钥 fail-open）、F-07（P1 上游 OIDC SSRF/无超时）。
- **其他 D5 P2/P3 发现**：
  - **[D5-P2-1]** 联邦 OIDC RP 缺 `id_token` 验签/`nonce`/PKCE（N17），自动建号硬编码 `email_verified=true` 且空邮箱写 `''`（N21，`PostgresSocialAccountRepository.cc:202-206`）。
  - **[D5-P2-2]** TOTP 防重放仅进程内存（N9，`MfaService.cc:178-189`），MFA 限流键未读 `rate_limit_trust_forwarded_for` 且以 `public_sub` 作 `mfa_token`（N8，`MfaController.cc:794-795`）。
  - **[D5-P2-3]** `RedisFailureRateLimiter`（`:78-139`）故障静默 fail-open 且零日志/零本地降级（N13）。
  - **[D5-P2-4]** `ClientAssertionVerifier.cc:133-383` 缺 RSA≥2048 位长、JWS `crit` 头、JWK `alg`/`key_ops` 校验（N24）。
  - **[D5-P2-5]** `ScimFilter.cc` 无过滤串字节/AST 节点上限，SCIM 忽略 token `org_id` 约束。
  - **[D5-P2-6]** Backchannel Logout（`DrogonOAuthHttpClient.cc:48-150`）缺投递时 SSRF/IP 固定防护（N25）。
  - **[D5-P2-7]** 自助删号（`UserSelfServiceController.cc:1018-1022`）忘清 `email_blind_index`（违反 GDPR 擦除最小化）；MFA 关闭与删号仅需 Bearer Token 无步进复核（P1-13）。
  - **[D5-P2-8]** `POST /oauth2/par` 无限流门且返回 `invalid_redirect_uri`（N16）；`/oauth2/userinfo` 未注册 POST 且 `OAuth2AuthFilter.cc:61` `getParameter` 允许 URL query 传 token（N11）。
  - **[D5-P2-9]** `conanfile.py:63` `libcurl/8.6.0` 版本偏旧（2024-02），建议升级至最新 8.x 维护版。
  - **[D5-P3-1..3]** `TokenAudienceCheck.h:81-85` 对非 URI 的不透明 `aud` fail-open；`PasswordHasher.cc:60` 未检 `RAND_bytes` 返回值；`DataEncryptor.cc:245` 异常提前返回未 cleanse 已解码前缀；`login.csp` 内联 `<style>` 与 `style-src 'self'` 冲突；`SecurityHeaders.cc:78` 无条件信 `X-Forwarded-Proto`；`EmailService.cc:241` 固定 MIME boundary；`IGrantRepository::saveAuthCode` 无错误回调。

### 4.6 D6 — 可观测性与审计
- **已核验通过**：`audit_event_guard.py` 通过（80 常量）；有界 Prometheus 直方图/缓存指标实现严谨；OTLP/HTTP 异步队列有界（2048）、关闭排空有界（5s）、默认关闭零开销；`/health/live` 与 `/health/ready` 探针分离清晰。
- **核心发现**：F-05（P1 审计哈希链 UTF-8/时间精度/异步断链）、F-15（P1 JSON 日志硬编码 `INFO` 级别 + 引导密码漏脱敏）。
- **其他 D6 P2/P3 发现**：
  - **[D6-P2-1]** 7 类高敏安全操作缺审计事件：Webhook 订阅 CRUD/密钥轮换、Upstream OIDC Provider CRUD（N27）、MFA 关闭（`kMfaDisabled`）、管理员指派角色（`PUT /api/admin/users/{id}/roles`）、用户自助撤销会话（`DELETE /api/me/sessions/*`）、JWK 热轮换/紧急吊销、PAR 提交/拒绝。
  - **[D6-P2-2]** `config.prod.json` 未显式设置 `metrics.client_counter_export: "bounded"`，默认走含无界 `client_id` 的 `legacy` 导出模式。
  - **[D6-P2-4]** `docs/operate/observability.md` 严重脱节（漏 OTLP/JSON 日志/审计链/Grafana 面板，且 `[AUDIT]` 格式与 `RequestId` 描述过时）。
  - **[D6-P3-3]** `HealthController.cc:159,169,183-195` 的 Redis 超时 `timerId` 存在跨 IO 线程读写竞争；`TokenGrantResponse.cc:42` 仍固定 `oauth2_active_tokens = 1.0`。

### 4.7 D7 — 性能与容量基线
- **已核验通过**：v1.8.0 五场景 ABBA 原始数据已入仓（`benchmarks/results/gate180-*`）且全部 ≥96%；默认关闭 OTel/JSON 时热路径零锁；`TokenAudienceCheck.h` 无配置深拷贝；`RedisCachedTokenRepository` 单 Lua EVAL + IO 线程分片定时器。
- **核心发现**：F-04（P0 缺本次候选版五场景 ABBA 门禁数据与报告，且 `#539` 修改了 S3 热路径）、F-16（P1 开启 JSON/OTel 时每请求锁争用）。
- **其他 D7 P2/P3 发现**：
  - **[D7-P2-1]** 仍有 20+ 处 `drogon::app().getCustomConfig()` 按值深拷贝（`PortalUrl.h`、`AuthorizationEndpointController`、`SessionController`、`DeviceAuthController`、`WebAuthnController` 等）。
  - **[D7-P3-1]** `RedisCachedTokenRepository.cc:67,147` 缓存命中每请求构造 `CharReaderBuilder` + `istringstream`；S07 容量证据尚无正式发布基线（已知待跑）。

### 4.8 D8 — 部署、运维与升级路径
- **已核验通过**：`#537` 剩余 30 环境变量接线已 100% 清零（`check_env_wiring.py` 0 pending）；Helm 渲染期 fail-closed 校验合规密钥且迁移 Hook Secret 已最小化；`check_proxy_route_parity.py` 与 `manage-parity-check.sh` 绿灯。
- **核心发现**：F-03（P0 SemVer 冲突 + `release.yml` 静默丢弃 Docker 改名停机升级警告）、F-11（P1 `dockerignore-sync` 红灯）、F-19（P1 `docker-compose.prod.yml` `/health` 探针 & Redis 缺 healthcheck & 8+ 处硬编码 `v1.8.1` & 过时 `#537` 声明 & 缺 Compose 回滚手册）。
- **其他 D8 P2/P3 发现**：
  - **[D8-P2-1]** `docs/operate/verification-checklist.md:128-138` 要求在 `fulla-backend` 内跑 `ping`/`nslookup`（镜像未安装必失败），表清单仍停留在 V026/V038；`deployment-windows-docker-desktop.md:712,756` 漏路径前缀与 `migrate` 步骤。
  - **[D8-P2-2]** `docker-compose.debug.yml:32` Redis healthcheck 漏密码；`docker-compose.yml:93,135` 含死链 `docs/ops/deployment.md` 且开发 Prometheus 暴露 `0.0.0.0:9090`；`values.schema.json` 未覆盖 `#557` 新增 30+ 字段。
  - **[D8-P3-1]** `docker-deployment.md` 混杂中文注释、v1 `docker-compose` 命令并缺 `:latest` 风险提示；`ha-backup-restore.md:16` 连接数公式漏记 `maxSurge`。

### 4.9 D9 — 契约、生态与文档一致性
- **已核验通过**：`check_spec_governance.py`、`regen_clients.py --check`、`api_diff.py`、`check-doc-links.sh`（447 链接）、`check-zh-mirror-consistency.mjs`（58/58）、`version-carriers`（9 清单）、ADR-0016 薄 SDK MIT 许可全部合规。
- **核心发现**：F-11（P1 `llms-full.txt` 过期）、F-12（P1 `openapi.json` 停留在 v1.7.0 缺 7 ops）、F-13（P1 TS SDK README 编译/运行双错）、F-14（P1 README 商业口径与 D1 冲突）。
- **其他 D9 P2/P3 发现**：
  - **[D9-P2-1]** `README.md` / `README.zh-CN.md` 能力矩阵停留在 v1.6 水平（漏 v1.7/v1.8 大批企业与高安全能力、漏 npm 徽章、包发布文案过时）。
  - **[D9-P2-2]** 5 份核心文档缺失 v1.8.0 (P3) 内容且含过期表述（`configuration-guide.md:345` 仍写 JwkManager 只读需重启；`observability.md`、`api-reference.md`、`oidc-guide.md`、`security-architecture.md` 需同步中英文更新）。
  - **[D9-P2-3]** `website/sidebars.js` 与 `docs/README.md` 漏挂 `ha-backup-restore.md` 与 `token-refresh-and-revocation.md`（官网侧边栏不可达）。
  - **[D9-P3-1..2]** Python/Go SDK README 仍写 `"78 operations"`（实际 177）；`README.zh-CN.md` 链接风格不统一；仓库根目录存在无关未跟踪文件 `用AI生成15秒产品宣传短视频.miora`。

---

## 5. 版本号裁定与发版交接清单

### 5.1 版本号策略裁定（需用户决策）
按 `docs/contribute/versioning-and-release.md §2 / §4 / §10`：
- `v1.8.0..HEAD` 已含 **3 个 `feat:`**（`#540` 新端点 + 三端 SDK 新 API、`#541`、`#542`）、30+ 新可选配置项、Helm 废弃键、以及需要停机窗口的 Docker 改名变更。
- **方案 A（政策合规，推荐）**：将本次发版定为 **`v1.9.0`（MINOR）**，并将下一阶段 Drogon 1.9.14 路线图版本顺延至 `v1.10.0`（同时更新全仓 8+ 处临时写死的 `v1.8.1` 引用）。
- **方案 B（坚持 `v1.8.1` PATCH）**：需在 `CHANGELOG.md` 与 Release Notes 中显式记录 SemVer 豁免说明，且**仍然必须**将 Docker 改名停机窗口移入 `### ⚠️ Breaking` 段，避免 `release.yml` 静默丢失升级警告。

### 5.2 推荐本版修复清单（供用户裁定）
- **第一梯队（P0 阻断，必须全修）**：
  1. **F-01**：修复 `RedisCachedClientRepository.cc:282` 与 `RedisClientRepository.cc` 全部未参数化 `execCommandAsync`（加单测覆盖含 `%s`/空格 `client_id`）。
  2. **F-02**：修复 `RedisClientRepository.cc:140-151` 空密钥绕过，并收紧 `ConfigManager.cc:687` HA 门禁为 `storageType != "postgres"`。
  3. **F-03**：按裁定版本号重编 `CHANGELOG.md`（Docker 停机升级警告置顶 `### ⚠️ Breaking`、Helm 弃用进 `### Deprecated`、补齐 8 个漏记提交）。
  4. **F-04**：修复 `.github/workflows/interop.yml:287-292` 的 Postgres/Redis 就绪等待循环，确保 `master` CI / Interop / Sanitizers(TSan) 全绿，并执行五场景 ABBA 压测门禁（或由用户确认范围）。
- **第二梯队（高价值安全/功能/门禁 P1，强烈建议本版顺手清零）**：
  5. **F-11**：同步 `.dockerignore` 与 `deploy/docker/.dockerignore`，重跑 `node scripts/gen-llms-txt.mjs`。
  6. **F-05（核心）**：修复 `AuditLogger.cc`（`emitUTF8=true` + 时间戳对齐）与 `verify-audit-chain.py` 跨语言验链一致性，加 C++→Python 回归测试。
  7. **F-06**：`IdentityAssembly.cc:1036-1055` 非空非法合规密钥改为启动 fail-closed 退出；补齐 4 处漏写 `email_blind_index` 与 `UserSelfServiceController.cc:1018` 删号清盲索引；修复 `MfaController.cc:516` 裸 secret 回退。
  8. **F-07**：将上游 OIDC 出站 HTTP（`IdentityAssembly.cc:1419-1476`）接入已有 libcurl SSRF + IP 固定 + 超时 + 大小上限传输层。
  9. **F-08 & F-09**：修复 `OAuth2Plugin::mappedClaimNames_` 数据竞争与 `ownerStatusCache_` 无界负缓存 DoS；修复 `CachedClaimMappingsProvider.h:58` 裸 `[this]`。
  10. **F-10**：修复 Admin `ApplicationsPage.vue:151` 客户端列表分页截断。
  11. **F-12 / F-13 / F-14 / F-15**：重导 `apps/server/docs/api/openapi.json`；修 `clients/ts/README.md:3,37`；修正双语 README 商业口径（删除付费项中的目录同步）；修复 `ObservabilitySetup.cc:107-119` JSON 日志真实级别映射与 `password:` 脱敏。
  12. **F-19 / F-20**：修复 `scripts/cleanup-docker.sh` 路径解析、修正 `deployment.md` 过时 `#537`/服务名并补 Compose 回滚步骤、同步版本号引用。

### 5.3 建议转 GitHub Tracking Issue 的延后项（P1 尾项 + P2 汇总）
1. **数据与存储层加固**：`F-17` 剩余 60+ `Mapper` try/catch（可与 `AR-5 #555` 合并推进）、`F-18` `V016` 归档函数修复与 SCIM SQL 下推（可并入 `#425`）、`D3-P2-1..5`（`AuditService` 剩余 UTC 绑定、软删除过滤、6 张过期表清理 + 移除 JTI 热路径 DELETE、批量吊销 Redis 缓存失效、索引/CHECK 补强）。
2. **安全纵深延后项**：`D5-P2-1..9`（上游 OIDC `id_token`/nonce/PKCE、TOTP 跨副本防重放与 MFA 限流 IP 解析、`RedisFailureRateLimiter` 本地降级、`private_key_jwt` RSA≥2048/`crit`/`alg`、Backchannel Logout SSRF、`POST /oauth2/par` 限流 & `userinfo` query token 拒绝、`libcurl` 升级）。
3. **可观测与审计补全**：`D6-P2-1..4`（7 类安全操作补审计事件、审计链 checkpoint 定时签发 + JSONL 导出、`config.prod.json` 默认切 `bounded` 指标、`observability.md` 与 `configuration-guide.md` 等 5 份 v1.8 文档补写）。
4. **前端 P2/P3 管理 UI 补齐**：`D1-P2-1`（Admin 客户端 v1.8 字段、邀请码管理、Webhooks、Delegation Policies、CSV 批量导入、User GDPR 导出按钮与自定义属性 UI）。
5. **工程与性能长尾**：`F-16`（JSON/OTel 模式下 `RequestId` 全局锁消除）、`D7-P2-1`（20+ 处 `getCustomConfig()` 深拷贝清理）、`D4-P2-1`（`apps/server/src` 纳入覆盖率度量）、清理 `tools/` 下旧 `OAuth2Plugin/` 死脚本、更新 `docs-local/status/project-status.md`。

### 5.4 发版前动态验证必做清单
1. [x] 本次选定修复合入 `master` 后，重跑 `python tools/release-audit/run_audit_checks.py --target-version v1.9.0 --format text` — **23 PASS / 0 FAIL / 1 advisory WARN (`api-test-parity`) / 0 SKIP**（含 `frontend-size` Admin & User 均在预算内）。
2. [ ] 推送 `master` 后，确认远端 `CI`（Linux/Windows/macOS + SDK Smoke）、`Security`、`interop`（含修复后的 `multi-replica-e2e`）、`Clients SDK`、`Website` 与 **`Sanitizers`（ASan + UBSan + TSan）** 全部绿灯。
3. [ ] 按 `docs/contribute/versioning-and-release.md §11.0` 完成 `v1.9.0` 五场景 ABBA 性能门禁（≥90%）并归档原始数据与报告。
4. [ ] 全部闭环后，交接 `.claude/skills/release-engineering/SKILL.md` 执行 `v1.9.0` 版本六点 + 载体同步、CHANGELOG 终稿、发版 PR 与打 tag。

---

## 6. 全量修复闭环记录（v1.9.0 候选版，HEAD `9d77673a`）

按用户裁定（**版本号定为 `v1.9.0`**，**全量清零 4 P0 + 14 核心 P1 + 5 个跟踪 Issue `#560`–`#564`**），已完成 11 个本地提交（均未执行 `git push`）：

| # | Commit | 覆盖范围 |
|---|---|---|
| 1 | `30e855d2` | 9 维度可重复发版前审计 SOP（`.claude/commands/release-audit.md`、`.claude/skills/release-audit/SKILL.md`、`tools/release-audit/run_audit_checks.py`） |
| 2 | `a95d7bd7` | F-01 / F-02 / F-06 / F-07（Redis 参数化查询、空密钥/HA/合规密钥 fail-closed、4 处盲索引与删号清理、MFA 密钥回退、上游 OIDC SSRF 传输） |
| 3 | `dc0d250a` | F-05 / F-08 / F-09 / F-15（审计哈希链 UTF-8/时间戳跨语言一致性、插件缓存并发与负缓存上限、JSON 日志级别与脱敏） |
| 4 | `082fedd9` | F-10（Admin 客户端列表分页修复） |
| 5 | `3af76796` | F-03 / F-04 / F-11 / F-12 / F-13 / F-14 / F-19 / F-20（`.dockerignore` 同步、Compose/Interop/Cleanup 修复、TS SDK README 与 v1.9.0 文档口径） |
| 6 | `86223a58` | **`Closes #564`**（64 分片 `RequestId` 锁 + 原子 OTLP tracer、消除 29 处 `getCustomConfig()` 拷贝、覆盖率纳入 `apps/server/src`、CI/Compose/Helm schema/运维核对清单更新） |
| 7 | `5e8347cc` | **`Closes #560`**（`V056` 迁移与基线认证、7 张过期表分批清理、移除 JTI 热路径 DELETE、批量吊销 Redis 负缓存失效、5 处 `deleted_at IS NULL`、Memory/Redis 后端一致性与备份 SHA-256 清单） |
| 8 | `84c17a63` | **`Closes #561`**（上游 OIDC `id_token` 验签 + PKCE S256 + `nonce`、HA Redis TOTP 防重放、`private_key_jwt` RSA≥2048/`crit`/`alg`/`key_ops`、`POST /oauth2/userinfo` + 拒绝 query token、`POST /oauth2/par` 限流与 `invalid_request`、Redis 限流本地降级、Backchannel Logout SSRF、`TokenAudienceCheck`/随机数/密钥清零、API 基线认证） |
| 9 | `8f170120` | **`Closes #562`**（新增 14 个审计事件 80→94、审计链失败切流 + 定时 RS256 checkpoint 落库 + `?format=jsonl` 导出、`HealthController` 定时器跨线程竞态修复、`config.prod.json` 默认切 `bounded`、双语核心文档与官网侧边栏 + `llms-full.txt` 同步） |
| 10 | `3f776370` | **`Closes #563`**（Admin 新增邀请码/Webhooks/Delegation Policies 3 个懒加载页、应用详情 v1.8 字段、用户 CSV 批量导入、审计日志多维筛选与 JSONL 导出、Scope 资源矩阵、内存模式提示；User SPA 新增自定义属性编辑与 GDPR 导出；中英文 i18n 100% 对齐） |
| 11 | `9d77673a` | 更新 `CHANGELOG.md` `[Unreleased]` 涵盖 `#560`–`#564`，并通过 `fulla-server.exe` 重导静态 `apps/server/docs/api/openapi.json`（131 路径，含 `POST /oauth2/userinfo`） |

### 验证汇总（全部通过）
- **C++ 构建（Windows MSVC Release）**：`fulla-server.exe`、`fulla-tests.exe` 及全部 4 个模块单测目标 0 错误编过。
- **C++ 单测（741/741 PASS）**：`fulla-common-test` 63/63、`fulla-oauth2-test` 253/253、`fulla-identity-test` 331/331、`fulla-drogon-test` 94/94。
- **C++ 集成/基线测试（`fulla-tests.exe`）**：OpenAPI 指纹/确定性/端点完整性、错误目录双表校验（286 + 60 断言）、HA 配置校验（33 断言）、RateLimiter 单测全部 PASS。
- **前端构建与单测**：
  - `frontends/admin`：`tsc && vite build` 通过，Vitest **19/19 PASS**，产物 `551.0 / 554.0 KB`（main `182.7 / 188.6 KB`）。
  - `frontends/user`：`tsc -p tsconfig.build.json && vite build` 通过，Vitest **76/76 PASS**，产物 `485.3 / 504.5 KB`（main `184.1 / 188.9 KB`）。
  - `scripts/check-ui-sync.mjs`：13/13 字节一致、112/112 错误码镜像、0 漂移。
- **24 项自动门禁（`run_audit_checks.py --target-version v1.9.0`）**：`PASS=23 / FAIL=0 / WARN=1 (advisory api-test-parity) / SKIP=0`。

### 唯一透明留项说明
- **`#561` 中 `conanfile.py` 的 `libcurl/8.6.0` 升级未在本次 Windows 本地修改**：当前 `tools/security/dependency_eol_check.py` 检查已为绿灯（19 个锁定依赖全部 OK），且 `conan.lock` 绑定了 Linux/macOS/Windows 三平台传递依赖与构建哈希；在单平台 Windows 上直接修改 `libcurl` 版本会破坏 Linux CI 的 `--lockfile=conan.lock` 解析。建议在后续跨平台 CI 环境中（例如随 `v1.10.0` Drogon 1.9.14 升级 PR）统一刷新三平台 `conan.lock`。

---

## 7. 发版收尾闭环（2026-12-24）
- **正式发布**：`Fulla v1.9.0` 已于 `2026-12-24T01:28:44Z` 正式发布为 `Latest`（PR `#565` 合入 `ff8c7e2b4a`，切版 commit `82cd9bde`）。
- **跟踪 Issue 闭环**：`#560`、`#561`、`#562`、`#563`、`#564` 已全部关闭；当前开放议题均为下一阶段架构重构路线图（`AR-1` `#547` – `AR-6` `#556`）。
- **本地工作区**：已切回并同步 `master` 至 `origin/master`（`ae3d2979`），已清理本地已合并分支 `release/v1.9.0-audit-fixes`。
