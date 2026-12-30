# 实施计划二：Agent 作为 OAuth 客户端接入 fulla

- **日期**：2026-11-08　**状态**：草案（**已按 2026-11-12 评估重构**，见 [evaluation-existing-designs-and-gaps.md](../../designs/ai/evaluation-existing-designs-2026-11.md) §3A）
- **现状（2026-12-30 复核）**：**未开工**——Phase 0 / 1 / 3 至今没有任何交付（`openapi.yaml` 无 `/api/me/device*`，设备审批仍限管理员），也无 GitHub tracking issue；开工前按下方"跟踪 issue"一节建单。自 2026-11 以来：风险 B5（设备流轮询被失败限流误伤）已随 v1.9.0（#539）解决；本文引用的迁移号（V027 等）已漂移，下一个空号是 **`V058`**；`config.json` / `openapi.yaml` 行号为 2026-11 快照。
  - Phase 0/1/3 有效——Phase 1 **升格为官方 Wave 1（fulla-mcp stdio 模式）的前置依赖**并新增审计任务；
  - **Phase 2（DCR initial-token）已废弃**（MCP 2026-07-28 规范将 DCR 标 deprecated；官方路线为 [ai-productization-design-v2.md](../../designs/ai/ai-productization-design-v2.md) Wave 2b CIMD）；
  - 本计划现只覆盖官方 Wave 未做的空白：device 自助批准、SDK device 辅助、既有文档修正。
- **上游调研**：[`research-agent-integration.md`](../../audits/agent-integration-research-2026-11.md) §2（fulla 接入面矩阵、MCP 对齐、差距优先级）
- **关联**：工具侧 "2b"（fulla 自任 MCP server）由官方 Wave 1（[#440](https://github.com/voidvec/fulla/issues/440)）承接；原 `plan-mcp-server-layer` 已被 2026-11-12 评估否决并随文档退役删除
- **适用规则**：`.claude/rules/db-operations.md`（Phase 1 涉及 oauth2_device_codes 访问）、`.claude/rules/sync-points.md`、`.claude/rules/dev-workflow.md`、`.claude/rules/frontend-contract.md`（Phase 1 有 user 前端页面）
- **跟踪 issue**：开工前按根 AGENTS.md 规范用英文 tracking 模板建 issue（Problem/Evidence/Suggested fix/Acceptance criteria/Out of scope）

## 1. 目标 / 非目标

**目标**：把"agent 接入 fulla"从"能凑合用"提升为一等能力。2026-11-12 评估重构后，本计划**只覆盖官方 Wave（v1.5.0-ai-productization-design.md）未做的空白**：

- **Phase 0（零代码）**：运营启用 first-party agent——修文档 bug、修订既有接入指南（**不新建文件**——`docs/guides/automation.md` 已是官方指南）。
- **Phase 1**：device flow 用户自助批准（对齐 RFC 8628 §3.3：批准者 = 登录用户本人）——**官方 Wave 1（fulla-mcp stdio 模式）与 PAT 否决立场的共同前置依赖**：stdio 模式用 device flow，但批准现落 admin console（`frontends/user/src/router/index.ts:78-81` 留档曾删过用户批准页）；automation.md 的 PAT 叙事承诺的"device flow 等价物"被 admin-gate 卡死。
- ~~Phase 2：RFC 7591 initial-token DCR~~——**已废弃**，见 §5 废弃记录。
- **Phase 3**：三家 SDK 补 device flow 辅助函数（官方 TS sidecar 自带 device 流程，但 Python/Go SDK 用户与第三方工具仍需要）。

**非目标（明确排除，理由见 §7）**：RFC 8693 token exchange / CIBA、DPoP/mTLS、JWT access token；RFC 8707 **不再是本计划非目标**——它已进官方 Wave 2a 首发清单（原"等真实多 RS 生态再评估"的裁定被 2026-11-12 评估推翻）。

## 2. 现状基线（调研结论摘要）

- 4 种 grant 可用；PKCE S256-only；access token opaque；refresh 轮换+家族吊销；token 端点限流 30 失败/60s。
- `POST /oauth2/device_authorization` + `/oauth2/token` 轮询完整（user_code 8 位 / device_code 600s / interval 5s / slow_down +5s）。
- **缺口 A**：`/oauth2/device/approve` 挂 AuthorizationFilter + rbac `/oauth2/register`、`/oauth2/device/approve: ["admin"]`（`config.json:221-223`）——批准者是 admin，非用户本人；`verification_uri` 默认指 admin console `/admin/devices`。
- **缺口 B**：`POST /oauth2/register`（RFC 7591）admin-gated，无 initial_access_token——MCP 客户端无法自助注册。**（2026-11-12 裁定：此缺口由官方 Wave 2b CIMD 解决而非 DCR——MCP 规范已弃 DCR，本计划 §5 记录废弃。）**
- **缺口 C**：Python/Go/TS SDK 均无 device flow 辅助。
- **文档 bug**：`clients/ts/README.md` 的 `m2m.authedFetch('.../api/admin/tokens')` 示例与服务端行为矛盾（client_credentials token 调 `/api/admin/*` 被角色闸门 403）。

## 3. Phase 0 — 运营启用 + 文档（零代码，先行合入）

| 任务 | 内容 | 产物位置 |
|---|---|---|
| P0-1 | 修复 TS README m2m 示例：admin API 调用改为 user-scope 端点（如 `/oauth2/userinfo`）或删除该例，并加一句"client_credentials token 不能调 `/api/admin/*`"的显式警告 | `clients/ts/README.md` |
| P0-2 | **修订既有官方指南**（2026-11-12 改：不新建文件，避免双指南漂移）：①修 `verification_uri` 例示失实（文中写 `/oauth2/device`，代码默认是 admin console `/admin/devices`，`DeviceAuthController.cc:94-108`）；②补 PAT 立场叙事——"device flow + refresh 轮换 = 可治理的 PAT 等价物"，写明其当前依赖 admin 批准、Phase 1 落地后为用户自助；③三 flow 选型表与 SDK quickstart 链接查漏补缺 | `docs/guides/automation.md`（Layer 1，英文 + zh 树双写 + llms.txt 再生成） |
| P0-3 | CHANGELOG 提及指南修订 | `CHANGELOG.md` |

## 4. Phase 1 — device flow 用户自助批准

### 4.1 后端

**P1-1 扩展现有 DeviceCodeService（评审修正：不是"从 controller 抽存储"）**

- 现状：admin 的 `DeviceAuthController.cc:371-372` 用 `req->getParameter` 读参（form-urlencoded），但**存储访问早已委托 `DeviceCodeService`**（`findByUserCode` + `markApproved`，DeviceAuthController.cc 约 399 起）。
- 任务：在 `DeviceCodeService` 上新增 **`markDenied` 写路径**（**全库现状无任何 `status='denied'` 写入点**——轮询侧读取分支已就绪：`TokenEndpointController.cc:1688-1692` denied → `access_denied`，评审发现此实施盲点）+ 批准/拒绝主体参数化（admin 端点传表单 user_id，新用户端点传 token 主体 sub），两端点共用同一 service。
- **批准者存储（评审裁定）**：复用现有 `user_id` 列存批准者（V014 表**无 `approved_by` 列**；方案 a = 零迁移，避免触发"新增 DB 迁移"同步义务。若坚持语义分离需 V027 迁移 + `migration_check.py --update-baseline` + 幂等——v1 不做）。
- **DB 访问铁律**（db-operations.md）：`Mapper<Oauth2DeviceCodes>(db)` 每次构造独立 try-catch（包括异步回调内层）；catch 必须 `(*sharedCb)(errorResult)` 回调失败，禁止仅 LOG_ERROR 后 return；禁 JOIN，按 user_code 单查。原子性口径分述（评审修正）：device **consume** 是 `UPDATE...RETURNING` 豁免的现行先例（`TokenEndpointController.cc:1740`）；**approve 现状是 findOne+update 两步非原子**——新代码若做原子升级按该豁免第 2 项口径写，不是"对齐现有 approve"。
- `user_code` VARCHAR(8)（frontend-contract.md 实测坑）——入参校验 8 字符 + 去歧义字符集白名单。

**P1-2 新端点 ×2（挂 `/api/me/` 前缀 + OAuth2AuthFilter，对照 `UserSelfServiceController.h` 写法）**

| 端点 | 方法/体 | 语义 |
|---|---|---|
| `/api/me/device/pending` | GET `?user_code=` | 返回该 user_code 的待批准请求摘要：client_name、scopes、created_at、expires_in（不含 device_code）。查无/已批准/已过期 → 404 语义错误码 |
| `/api/me/device/approve` | POST JSON `{user_code, approve: bool}` | 批准者 = **token 主体**（OAuth2AuthFilter 注入的 sub），**不接受 body 传 user_id**（与 admin 端点口径区分；双主体形态坑——透传 token 的公开 sub，不做换算，见 frontend-contract.md） |

**为何挂 `/api/me`**：该前缀 = Bearer + catch-all `profile` scope 闸门（`apps/server/src/main.cc:321` registerPrefix；用户门户 token 天然满足），不进 RBAC 角色闸门（调研 S5 评审补正版）→ **零 rbac_rules / 5 份 config 改动**；集成测试 token 必须含 `profile` scope。admin 端点 `/oauth2/device/approve` 原样保留（rbac 规则不动）。

**P1-3 错误码**：优先复用（`VALIDATION_RESOURCE_NOT_FOUND`、`VALIDATION_MISSING_REQUIRED_FIELD`、device 已有的 `expired_token` 语义等）；确需新增（如 `DEVICE_ALREADY_DECIDED`）则按 sync-points.md **错误码 8 处同步**（含 **user+admin 双端四文件** messages 镜像义务——crossAppConsistency CI 门，同计划一 T4）。

**P1-4 端点同步 5 处 + 2 条件**（sync-points.md 原文，评审重列）：①controller METHOD_LIST；②`OpenApiGenerator::addEndpoint`（initApiDocs）；③openapi.yaml tags 块（+ schema）；④`kFingerprint` 冻结串更新；⑤golden `route_manifest.txt` 再生成；条件：⑥test-{oauth2,admin}-endpoints 脚本（受影响时）；⑦openapi.yaml 改动 → `regen_clients.py` + openapi.json 同步。rbac_rules 不动；ResourceScopeRegistry 不新增（沿用 `/api/me` catch-all）。

**P1-5 verification_uri 默认值迁移**：`custom_config.device_authorization.verification_uri` 默认从 admin console `{admin_console.url}/admin/devices` 改为 **user 门户 `{frontend.url}/device`**（语义对齐 RFC 8628：用户本人在门户批准）。admin console 的 `/admin/devices` 手动批准页保留（管理员兜底通道）。**评审核实：5 份 config 现无一显式覆盖该项（覆盖集为空，config.prod.json:254 设有 admin_console.url）——改默认值 = 所有环境立即切换，必须与 P1-7 的 `/device` 页面同 PR / 同发布切流**，否则 device flow 用户被指到 404。默认值变更进 CHANGELOG 显著提示。

**P1-6 审计（2026-11-12 评估新增——现状 device approve 全链路零审计）**：`DeviceCodeService` 的批准/拒绝写路径必须落 audit_logs（action=`device_approved`/`device_denied`，actor=操作主体 sub——用户端点为 token 主体、admin 端点为 admin sub；target=client_id；outcome）。依据：评估 R13②（现状 `DeviceAuthController`/`DeviceCodeService` 无任何 logFromRequest 调用，admin 兜底批准时"哪个 admin 批的"不可查）。

**P1-6b 测试**：service 层单测（pending/expired/**denied 新写路径**/已批准幂等拒绝/并发批准竞态/**审计断言**）；两新端点集成测试（未带 token 401、**token 含 `profile` scope**、正常批准后 `/oauth2/token` 轮询拿到 token、denied → `access_denied`、过期 → `expired_token`）；本地跑 `./manage.ps1 test-backend` / `./manage.sh test-backend`（dev-workflow 规则）；复用 device grant 现有集成测试基建。

### 4.2 user 前端

**P1-7 新页面 `/device`（auth 路由，`src/pages/device/DeviceApprovalPage.vue`）**

- 路由 `/device`，注册 auth layout；`verification_uri_complete` 携带 `?user_code=XXXX` 预填。
- 流程：挂载 → `getAccessToken()` 为空先 `tryRestoreSession()`（F10 范式）→ 调 pending 接口展示 client_name/scopes/剩余有效时间 → 批准/拒绝按钮 → 结果页（含"返回门户"）。
- 错误态：user_code 无效/过期/已处理（i18n 文案）；未登录由 router guard 导登录后回跳。
- i18n：`device` 命名空间进 `i18n/en.ts`+`zh-CN.ts` 双写；新错误码文案进 `services/messages/`。
- 样式：语义 token + App.vue 暗色块（同计划一 AD-7 路线，单 app 无双副本义务——该页面 user 独有）。
- e2e：`mock-api.ts` 补两个新端点路由 + 新 spec（预填→展示→批准成功 / 过期错误态 / zh 变体）。

### 4.3 Phase 1 验收

1. CLI agent 走 device flow：`POST /oauth2/device_authorization` → 终端展示 URL → 用户在**手机/浏览器登录 user 门户**完成批准 → agent 轮询拿到 access/refresh token。
2. 非 admin 用户可批准自己的设备请求；无 token 调两新端点 401。
3. admin 通道回归不受影响（现有 device e2e 全绿）。
4. sync-points 5/8 清单核对通过（若动了错误码）。

## 5. Phase 2 — ~~RFC 7591 initial-token 受保护注册~~（已废弃，2026-11-12）

**废弃裁定**（详见 [evaluation-existing-designs-and-gaps.md](../../designs/ai/evaluation-existing-designs-2026-11.md) §2 仲裁表）：

1. **规范方向**：MCP 2026-07-28 授权规范已将 RFC 7591 DCR 标 **deprecated**（"retained for backwards compatibility"），客户端注册优先级 = 预注册 → **CIMD** → DCR → 手输；Claude Desktop/Code、VS Code、Codex 已支持 CIMD，Cursor 支持 mcp.json 静态凭据。
2. **官方路线已有更优解**：[v1.5.0-ai-productization-design.md](../../designs/ai/v1.5.0-ai-productization-design.md) Wave 2b（CIMD：URL 型 client_id + 七条校验 + SSRF 防护 + 强制每次 consent）承载同一需求（第三方零接触接入），且 B1 裁定"quickstart 走 v1.4.0 开放平台门户，不走裸 DCR"。
3. **技术障碍**：安全评估 R13③ 发现 initial-token 模式下 Drogon 过滤器链的"前置放行"无法跳过后置 AuthorizationFilter（initial token 会被当 access token 校验 401），实施压力会导向弱化共享 filter——本就不是一个干净方案。

**保留资产**：原设计的 P2-2 filter 链分析、防滥用（限流/审计）与注册产物约束思路，对未来任何注册类增强仍有参考价值，历史版本见本文档 git 前身（docs-local 未入库，正文已删）。第三方接入需求一律指向 Wave 2b（含 [wave-amendments-proposal.md](../../designs/ai/amendments-2026-11.md) B2/B3 两项修正：锚 CIMD draft-03、SSRF 钉 IP 方案）。

## 6. Phase 3 — SDK device flow 辅助（Python / Go / TS）

每家两个入口 + 回调/异常语义：

- `beginDeviceAuthorization(clientId, scope)` → `{device_code, user_code, verification_uri, verification_uri_complete, expires_in, interval}`；
- `pollForToken(...)` → 按 `interval` 轮询，`authorization_pending` 继续、`slow_down` 把间隔 +5s、`expired_token`/`access_denied` 抛类型化错误；支持取消（Python asyncio CancelledError / Go context / TS AbortSignal）。
- 三家均加单测（mock HTTP，含 slow_down 递增与过期分支）；README 各补 device flow 章节。
- 位置（评审修正全路径）：Python `clients/python/src/fulla/device.py`、Go `clients/go/auth/device.go`、TS `clients/ts/src/device.ts`（对齐现有 `oauth.py`/`authcode.go`/`auth.ts` 的分层与命名）。

## 7. 明确不做（Out of scope，附理由）

| 项 | 理由 |
|---|---|
| RFC 8707 resource indicators | ~~等真实多 RS 生态再评估~~ → **2026-11-12 更新：已进官方 Wave 2a 首发清单**（REQUIRE_AUDIENCE=true day one），本计划不再单列，也不再有反对立场 |
| RFC 8693 / CIBA | 无"agent 代表用户"委托链的现实需求方；官方 Wave 3 跟踪（identity-chaining -17 已在 RFC Editor 队列 Final Approval Pending，触发在即——启动判断归官方设计，见提案 B8 的 Wave 3 扩容建议） |
| DPoP / mTLS | Bearer + TLS 传输层在当前威胁模型下够用；DPoP 列官方 Wave 3 watch（MCP roadmap 首项） |
| JWT access token | ADR-0004 已裁定 opaque（仅 id_token 为 JWT），不重开 |

## 8. 顺序与工作量（粗估）

Phase 0：0.5 人日（纯文档）。Phase 1：后端 2-3 人日 + 前端 1.5-2 人日（**官方 Wave 1 的前置**，建议排在 Wave 2a 之后、Wave 1 之前）。Phase 3：每家 SDK 0.5-1 人日（可与 Phase 1 并行）。每 Phase 独立 PR + 独立验收。

## 9. 风险表

| 风险 | 缓解 |
|---|---|
| 用户自助批准扩大攻击面（诱导批准钓鱼） | pending 页明示 client_name + scopes + 剩余时间；user_code 8 位去歧义字符集；批准走 token 主体不可伪造 + 审计落 actor（P1-6）；运营文档提示"仅批准自己发起的请求" |
| verification_uri 默认值变更影响**全部**环境（5 份 config 零显式覆盖，覆盖集为空——评审核实） | 与 P1-7 `/device` 页面同 PR/同发布切流；CHANGELOG 显著提示；admin 通道保留兜底 |
| device 轮询被失败限流误伤（评估 B5：pending/slow_down 计入失败桶，~3 并发流即 429） | **修复依赖官方 Wave 2a 窗口**（豁免 pending/slow_down 计数）——Phase 1 验收前确认该修复已合，或在本计划 Phase 1 PR 内顺手带上（TokenEndpointController 单点） |
| approve 竞态（用户与 admin 同时操作） | UPDATE 原子消费（对齐现有 consume 的原子模式），后写者得 `DEVICE_ALREADY_DECIDED` 类错误 |

## 10. 总验收

1. CLI agent 走 device flow 全程免 admin 介入：`POST /oauth2/device_authorization` → 用户在自己登录态的门户页批准/拒绝 → agent 轮询拿 token；`audit_logs` 可查每次批准/拒绝的 actor。
2. 浏览器类 / M2M agent 按 `docs/guides/automation.md`（Phase 0 修订后）在 ≤30 分钟内完成接入（对齐 nextjs-demo 的体验标准）。
3. 全程 CI 绿：sync-points 5+2 / 8 清单、5 份 config 一致性、db-operations 规约（Phase 1 评审重点）、前后端既有 e2e 无回归。

## 11. 评审记录（2026-11-08）

两路评审（事实核查 + 规则合规/可行性）完成，本文档已按结论修订：
- **P1-1 重写**：存储访问早已在 `DeviceCodeService`（非 controller 直操作）；新增 `markDenied` 是全新写路径（全库无 denied 写入点）；批准者复用 `user_id` 列零迁移（V014 无 `approved_by`）；approve 现状非原子（仅 consume 是 UPDATE...RETURNING 先例）。
- **P1-2/P1-6 补正**：`/api/me` 实为 Bearer + catch-all `profile` scope 闸门（`main.cc:321`），集成测试 token 须含 `profile` scope。
- **P1-5 补正**：5 份 config 零显式覆盖 verification_uri——默认值切换影响全部环境，必须与 P1-7 同发布。
- **P2-2 优化**：整替过滤器改为 filter 链（`DynamicRegistrationFilter, AuthorizationFilter`），closed 模式零回归面；rbac 条目保留不动。
- **P1-4 重列**：端点同步按规则原文 5+2 清单；P1-3 补双端四文件镜像义务；§6 SDK 路径写全；P1-6 补 manage 入口。

## 12. 重构记录（2026-11-12，依据 evaluation-existing-designs-and-gaps.md §3A）

- **Phase 2 废弃**（§5）：MCP 规范弃 DCR + 官方 Wave 2b CIMD 已有完整设计 + filter 链技术障碍（R13③）。
- **Phase 1 升格**：定位为官方 Wave 1（stdio 模式）与 PAT 立场的共同前置依赖；新增 P1-6 审计任务（现状零审计，R13②）；风险表补 device 轮询限流误伤依赖项（B5）。
- **P0-2 改写**：从"新建 agent-onboarding.md"改为"修订 automation.md"（避免双指南漂移 + 修 verification_uri 失实）。
- **§7 表更新**：8707 从"不做"改为"官方 Wave 2a 已排"（原裁定被推翻）；8693/DPoP 归位官方 Wave 3 跟踪。
- 目录迁移：本文随 AI 文档集中管理迁入 `docs-local/designs/ai/`（原 `agent-integration/`，2026-11-29 重组后为 `docs-local/plans/`；2026-12-30 起入库于 `docs/internal/plans/ai-productization-roadmap/`）。
