# AI Productization Design v2 — Auth for Agents & Admin AI UX

> **版本**：v2.0（2026-12-21 重写）
> **代码基线**：`v1.8.0`（2026-12-19 发布；数据库迁移链已至 `V055`，下一可用空号 **`V056`**）
> **状态（2026-12-30 复核）**：**现行权威设计**（GitHub [#443](https://github.com/voidvec/fulla/issues/443) 及 #434 / #436 / #437 以本文为 "Authoritative Design"）。Wave 0 / 2a / 3（核心）已交付；Wave 1（[#440](https://github.com/voidvec/fulla/issues/440)）与 Wave 2b（[#441](https://github.com/voidvec/fulla/issues/441)）未开工；AI-H1 已于 2026-12-21 裁定（#438 已关）——"无嵌入式 AI"放宽为 Wave 4 = Admin Console 优先的 AI 助手，尚无工作包 issue。**迁移锚点已漂移**：迁移链现为 `V057`，本文正文预留的 `V056` / `V057` 槽位已被 v1.9.0 的 `V056__audit_chain_index_and_data_hygiene` 与 v1.10.0 的 `V057__fix_archive_expired_tokens_columns` 占用，下一可用空号 **`V058`**，实施时全部顺延。工作项状态以 GitHub 为准，本文只管定义。
> **替代文档**：`v1.5.0-ai-productization-design.md` 与 `amendments-2026-11.md`（同目录；B1–B12 全部吸收进本文及 IAM 前置任务，原 `archive/` 子目录已随 2026-12-30 的文档退役展平）。
> **项目看板**：[AI Productization Roadmap (Project #3)](https://github.com/users/voidvec/projects/3)（独立于 [IAM Roadmap (Project #2)](https://github.com/users/voidvec/projects/2)）。

---

## 0. 战略定位与波次总览

Fulla 的 AI 产品化围绕三条主线展开：
1. **Infra for Agents（核心护城河）**：让 Fulla 成为自托管生态中干净、GA 级的 **MCP-compliant Authorization Server**（RFC 9207 + RFC 8707 + RFC 8693 + CIMD draft-03），并用官方只读 MCP Server（`fulla-mcp`）跑通 dogfooding 闭环。
2. **AI-native DX**：通过 `llms.txt` / `llms-full.txt` 让 coding agent 零摩擦理解与集成 Fulla。
3. **Admin-first AI UX（2026-12-21 新裁定，原 #438 放开限制）**：在 Wave 1 + Wave 2b 落地后，以 **Admin Console 优先** 的方式提供带文档与只读诊断能力的 AI 助手，解决管理员在 OIDC 配置、排障、审计分析中的高频痛点，而不是做一个无上下文的通用聊天框。

### 波次状态与优先级

| 波次 | 目标 | 优先级 / 状态 | 追踪 |
|---|---|---|---|
| **Wave 0 — AI-native DX** | `llms.txt` / `llms-full.txt` + README 双语 AI 段 + 新鲜度 CI 门 | ✅ 已交付（2026-09-20，PR #224） | `website/static/` |
| **Wave 2a — MCP AS 协议前半段** | RFC 9207 `iss` + RFC 8707 端到端资源绑定（`R2`/`V052`）+ `offline_access` 策略（`R3`/`V053`）+ refresh scope narrowing | ✅ 已交付（v1.7.0 / v1.8.0） | #408 / #421 |
| **Wave 3 — 委托链（core）** | RFC 8693 Token Exchange + single-hop `act` 委托声明（`V054`） | ✅ core 已交付（v1.8.0）；B8 扩容（identity-chaining / ID-JAG / DPoP）作战略跟进 | #442 / #411 |
| **Wave 1 — 官方 `fulla-mcp`** | 9 个只读运维工具的官方 TypeScript MCP Server（stdio + 远程 HTTP + RFC 8693 换票） | ⬜ **Priority 1** | #440（#432–#435） |
| **Wave 2b — CIMD** | `client-id-metadata-document` draft-03 + 12 表 `client_id` 宽化（`V056+`）+ mcp scope seeds + 教程 | ⬜ **Priority 1** | #441（#436–#437） |
| **Wave 4 — Admin AI 助手** | Admin Console 优先，具备 Fulla 文档上下文 + 只读诊断能力 + 真流式评估 | 🗓 **Priority 2**（排在 Wave 1 + Wave 2b 之后） | #443 |

---

## 1. 架构分层：IAM 基础能力 vs AI 专属能力

凡是具备独立安全/产品价值的 IAM 核心后端或前端能力，均拆入 **IAM Roadmap（Project #2）** 作为前置或并行任务，AI 轨道只做消费与编排：

| IAM 前置能力（来源） | 归属 | 为什么属于 IAM 本身 | 解除哪个 AI 阻塞 |
|---|---|---|---|
| **Token 端点限流修正（B4 + B5）** | IAM Roadmap (#539) | `/oauth2/introspect` 返回 `200 active:false` 清空失败桶是 RFC 7662 通用安全隐患；`device_code` 轮询 `authorization_pending`/`slow_down` 触发 429 是设备流通用缺陷 | Wave 1 (`#434`) |
| **开放平台自助应用表单补齐（B6）** | IAM Roadmap (#540) | `ApplicationsPage.vue` 缺少 `grant_types` 多选与 `GET /api/me/applications/scopes` 导致所有自助应用都无法通过 UI 选配 `device_code` 与 self-service scopes | Wave 1 (`#435`/`#440`) |
| **Admin 审计过滤增强 & Clients 分页（B10）** | IAM Roadmap (#541) | `/api/admin/logs` 缺 `target_type/target_id/org_id/from/to` 过滤且 JSON 缺字段；`/api/admin/clients` 无分页且三重 fan-out，是核心管理面扩展性债 | Wave 1 (`#433`/`#440`) |
| **高权限 Scope Consent 强化（B12）** | IAM Roadmap (#542) | 任意 `requires_admin_role=true` 的 scope 在 consent 页都应有显著风险警告/二次确认，防管理员钓鱼授权 | Wave 2b (`#437`) |

---

## 2. Wave 1 — 官方 `fulla-mcp`（Priority 1，#440）

### 2.1 技术选型与安全边界
- **形态**：独立 TypeScript 工作区 `mcp/`（Node 20、`@modelcontextprotocol/sdk`、`zod`、`vitest`），低权限 CI（`_mcp.yml`，`contents: read`），发布 npm `fulla-mcp` + 非 root GHCR 镜像。
- **只读双防线**：9 个只读工具由单一表驱动注册表生成，外加硬编码 `(GET, path)` 白名单守卫；两者必须同时放行才能发出请求。
- **输出侧最小权限**：MCP 层不透传原始 Admin JSON；`list_users` 默认不返回 `email`（需显式 `include_email: true`）；`get_audit_logs` 默认掩码 IP 末段。
- **工具面（9 工具）**：`list_clients`、`get_client`、`list_users`、`get_user`、`get_audit_logs`、`get_dashboard_stats`、`list_scopes`、`list_scope_resources`、`get_health`。

### 2.2 认证与鉴权架构（v2 核心重构）

> **V-6 已结案（2026-12-21）**：经核验 `ClientAdminController` / `UserAdminController` / `TokenAdminController` 均挂载 `AuthorizationFilter`（`AuthorizationFilter.cc:204-288`），已完整支持 Bearer token + RFC 8707 `enforce_audience` + `ResourceScopeRegistry` scope + RBAC 校验。
>
> **v1.8.0 冲突修正**：v1.8.0 默认开启 `oauth2.enforce_audience = true`。若远程 `fulla-mcp` 收到 `aud = https://mcp.example.com` 的入站 token 后直接透传给 `/api/admin/*`，`AuthorizationFilter` 会按 RFC 8707 规则正确拒绝（401 `Token audience mismatch`）。

因此 v2 正式确立双模式鉴权闭环：

1. **stdio 模式（本机 CLI / coding agent）**：
   - 使用 OAuth **Device Flow**（MFA / WebAuthn / consent 原样透传；`0600` 本地 token 缓存；支持 refresh 与 `slow_down`）。
   - 前置依赖：IAM **B5**（`authorization_pending` / `slow_down` 从 token 失败限流桶豁免）。
2. **远程 HTTP 模式（MCP Resource Server）**：
   - 自发布 **RFC 9728 Protected Resource Metadata**（`/.well-known/oauth-protected-resource`），未认证返回 `401` + `WWW-Authenticate` 指向 PRM（**B1**）。
   - 每次请求调用 Fulla `/oauth2/introspect` 校验：`active == true`、`iss` 匹配、`scope` 包含 `mcp:admin:read`、且 **`aud` 严格等于配置的 MCP Resource URI**（`FULLA_MCP_REQUIRE_AUDIENCE=true` 默认强制，**B7** 门禁已随 v1.7.0/v1.8.0 满足）。
   - **出站调用 `/api/admin/*`（替代旧“透传 Bearer”方案）**：通过 v1.8.0 已交付的 **RFC 8693 Token Exchange**（`urn:ietf:params:oauth:grant-type:token-exchange`，`V054`），在 MCP Server 边界用入站用户 token 换发目标 audience 为 Fulla Admin API（`issuer`）的短期只读 access token，自动携带 **`act` 委托声明**（保留真实管理员 `sub` + `fulla-mcp` 的 `act` 归因，彻底消除跨 RS audience 冲突，也无需 `client_credentials` 代调）。
   - 前置依赖：IAM **B4**（introspect 独立“成功也计数”限流桶），同时 sidecar 侧对 `active:false` 做短 TTL 负缓存。
3. **Secret 与 Issuer 纪律（B11）**：
   - introspection / token-exchange client secret 仅通过环境变量注入，镜像与示例配置零 secret；
   - sidecar 启动时主动拉取 Fulla `/.well-known/openid-configuration` 校验 `issuer`，不匹配即 fail-fast；`REQUIRE_AUDIENCE=true` 不得被镜像默认值覆盖。

### 2.3 Quickstart 与分发（B6 + B9）
- **主分发渠道**：`npx fulla-mcp` + 门户三步向导（依赖 IAM **B6** 补齐 `grant_types` 多选与 `/api/me/applications/scopes`）。
- **次渠道（B9）**：官方 MCP Registry 与 GitHub MCP Registry 上架保留，但降级为锦上添花。

---

## 3. Wave 2b — CIMD 与 MCP-compliant AS 闭环（Priority 1，#441）

### 3.1 规范锚定（B2）
- 锚定 **`draft-ietf-oauth-client-id-metadata-document-03`（2026-11-02）**（实施前先补一份 `-02 → -03` 语义 diff 核对单）：
  - 元数据大小上限 **5 KiB**（原 -02 为 64 KiB）
  - `redirect_uris` 精确字符串匹配（RFC 9700），显式支持 loopback 随机端口例外
  - Client Identifier URL 规范化、禁止 `/` 路径、`token_endpoint_auth_method` 支持数组、logo 预取校验
  - 仅接受 HTTP 200、**禁止跟随 30x 重定向**（写负向测试）
  - 区分瞬时与终态拉取失败；错误/畸形文档**禁止缓存**；缓存遵循 `Cache-Control` 并设上下界

### 3.2 SSRF 阻断级加固（B3）
- 否决旧方案“先 DNS 解析校验、再 `drogon::HttpClient` 拉取”的两步法（存在 DNS rebinding TOCTOU）。
- 强制实现路径：
  1. 使用 **c-ares 解析并校验所有返回地址**，随后 **钉住已校验 IP 建连**（TLS SNI 与 HTTP `Host` 头分离处理）；
  2. IPv6 拒绝清单逐段枚举并写单测（ULA `fc00::/7`、link-local `fe80::/10`、IPv4-mapped `::ffff:0:0/96`、NAT64 `64:ff9b::/96` 等）；
  3. 30x 重定向一律拒绝并写负向测试；
  4. **从 lite 版起即带 per-IP fetch 限流**；
  5. `FULLA_CIMD_ENABLED` 默认 `false`、`FULLA_CIMD_ALLOW_PRIVATE_NETWORKS` 默认 `false`。

### 3.3 数据库迁移（`V056+`，修正为 12 表宽化清单）

> 截至 v1.8.0，最新迁移为 `V055__compliance_encryption_audit_chain.sql`。本波次迁移从 **`V056`** 起（合并前再核 `apps/server/migrations/` 实际空号）。

1. **MCP Scope 种子迁移（`V056`）**：
   - 幂等写入 `mcp:admin:read`（`requires_admin_role=true, self_service=true`）与 `mcp:admin:write`（`requires_admin_role=true, self_service=false`），含双语描述；
   - 配合 IAM **B12** 的 consent 页高权限警告。
2. **`client_id` 宽化与 `registration_origin` 迁移（`V057`）**：
   - 将所有仍为 `VARCHAR(50)` 的 `client_id` / `mfa_pending_client_id` 列宽化至 `VARCHAR(255)`，使用表驱动幂等 `DO $$` 块防止遗漏。
   - **实测 12 表完整清单**（补齐旧设计遗漏的 `V036`、`V038`；`V049`/`V051`/`V054` 已是 `VARCHAR(255)`，`V045` 为 `VARCHAR(256)`）：
     1. `oauth2_clients.client_id`（V002）
     2. `oauth2_codes.client_id`（V002）
     3. `oauth2_access_tokens.client_id`（V002）
     4. `oauth2_refresh_tokens.client_id`（V002）
     5. `oauth2_client_scopes.client_id`（V006）
     6. `oauth2_user_consents.client_id`（V006）
     7. `oauth2_device_codes.client_id`（V014）
     8. `oauth2_access_tokens_archive.client_id`（V016）
     9. `users.mfa_pending_client_id`（V022）
     10. `oauth2_client_owners.client_id`（V035）
     11. `organization_consents.client_id`（**V036，旧设计遗漏**）
     12. `organization_consent_requests.client_id`（**V038，旧设计遗漏**）
   - `oauth2_clients` 增加 `registration_origin VARCHAR(20) NOT NULL DEFAULT 'admin'`（`admin` / `self_service` / `dcr` / `cimd`）。
   - 落库沿用 PUBLIC client 哨兵占位约定 + 负向测试确保哨兵串在 `authorization_code` / `device_code` / `introspect` 等所有路径不可当凭据通过。
   - CIMD 客户端强制每次 consent 并完整展示 `client_id` URL 及“未预注册应用”徽标。

### 3.4 生态教程
- 发布公开教程 **"Protect your MCP server with fulla"**（覆盖 RFC 9207 + RFC 8707 + RFC 8693 + CIMD + PRM），新环境盲跑可复现。

---

## 4. Wave 3 后续 — 委托链生态跟进（B8，战略储备）

v1.8.0 已交付 RFC 8693 Token Exchange + single-hop `act`（`#442` / `#411`）。按 **B8** 扩展后续关注面（按生态/客户信号触发，暂不开包）：
- **OAuth Identity Chaining Across Domains**：待 RFC 正式编号后跟进多跳委托。
- **ID-JAG / Enterprise-Managed Authorization（`draft-ietf-oauth-identity-assertion-authz-grant`）**：JWT bearer grant 路径接受 `oauth-id-jag+jwt`，对齐 MCP 企业级委托主战场。
- **DPoP（RFC 9449）**：MCP roadmap 高优项，与 IAM P3-9 联动观察。

---

## 5. Wave 4 — Admin Console 优先 AI 助手（Priority 2，排在 Wave 1 + Wave 2b 之后）

> 2026-12-21 裁定（#438）：正式放开“不做内置 AI”限制，推翻旧 `plans/ai-productization-roadmap/ai-frontend-assistant.md` 中“仅做 user 门户无状态通用聊天框 + 伪流式”的弱定位，重新定义为 **Admin-first 诊断与文档助手**。

### 核心设计方向（待 Wave 1 + Wave 2b 完成后细化开包）
1. **受众优先**：首发面向 **Admin Console（`frontends/admin`）**，组件按可复用方式设计，后续按需扩展至 `frontends/user`。
2. **上下文与工具驱动（解决真实痛点）**：
   - **文档上下文**：内置 Fulla `llms.txt` / 运维与协议排障知识索引，解答 OIDC/PKCE/SCIM/Webhook/HA 配置问题；
   - **只读诊断工具**：复用 Wave 1（`fulla-mcp`）同一套只读工具契约与输出白名单（查客户端配置、查最近失败审计日志、查健康/指标、查作用域与委托策略），严格只读、不执行写操作，所有调用计入管理员审计日志。
3. **传输与成本安全**：
   - 独立配置开关（默认 `false`）、服务端 env 注入 OpenAI-compatible API key（绝不入库）、独立 exact scope 闸门 + 独立成功计数限流桶；
   - 启动前做 **真 SSE 流式（token-by-token）** 方案 spike（评估独立轻量 sidecar 代理 vs C++ 增量流式），避免旧方案“等 30 秒全量返回再打字机”的割裂体验。

---

## 6. 硬性约束与验收底线

1. **性能不退化**：涉及 C++ 变更的发版前必跑五场景基准测试 ≥ 90%。
2. **契约零破坏**：CI 全绿（OpenAPI `oasdiff`、SDK regen、错误码 8 处同步、端点 5 处同步、`initorder` 快照、`llms.txt` 新鲜度门）。
3. **只读优先与审计归因**：所有 agent/AI 诊断路径默认只读，敏感字段默认脱敏，关键操作必落审计日志。

---

## 7. 决策日志

- **2026-09-12 / 09-18**：v1.0 设计成稿，确立四轨（B 主攻 / A 配套 / D 立即 / C 不做）。
- **2026-09-20**：Wave 0（`llms.txt`）交付（PR #224）。
- **2026-11-12**：三路评审产出 B1–B12 修订提案。
- **2026-12-04 / 12-19**：v1.7.0 与 v1.8.0 发布，提前/同步交付 Wave 2a（RFC 9207 / 8707 `R2`+`R3`）与 Wave 3 core（RFC 8693 + `act`），`enforce_audience=true` 成为默认行为，迁移链推进至 `V055`。
- **2026-12-21（v2.0 重构）**：
  1. 拆分独立看板 **[AI Productization Roadmap (Project #3)](https://github.com/users/voidvec/projects/3)** 并关联 `voidvec/fulla`；
  2. 归档 `v1.5.0-ai-productization-design.md` 与 `amendments-2026-11.md`，重写本文为 v2 权威基线；
  3. 全部接纳 B1–B12，并将通用 IAM 基础能力（B4+B5 限流、B6 门户应用表单、B10 审计过滤与客户端分页、B12 高权限 consent 警告）拆入 **IAM Roadmap（Project #2）**；
  4. 结案 `V-6`，Wave 1 远程模式由“透传 Bearer”重构为 **RFC 8693 Token Exchange（带 `act` 归因）** 以兼容 v1.8.0 `enforce_audience=true`；
  5. CIMD 迁移修正为 **12 表宽化**（补入 `V036`/`V038`），迁移号对齐 `V056+`；
  6. 放开 #438 限制，Wave 4 重定义为 **Admin Console 优先（文档 + 只读诊断能力）**，排在 Wave 1 + Wave 2b 之后。
