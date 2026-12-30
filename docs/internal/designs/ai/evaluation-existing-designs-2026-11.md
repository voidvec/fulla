# 评估：项目既有 agent 接入设计 × 本会话三计划 — 冲突仲裁与改进项

- **日期**：2026-11-12
- **现状（2026-12-30 复核）**：**冻结的评估记录**。12 项修订已全部接纳进 [ai-productization-design-v2.md](ai-productization-design-v2.md)（证据见 [amendments-2026-11.md](amendments-2026-11.md)）；被本评估否决的 `plan-mcp-server-layer-superseded.md`（进程内 C++ MCP 路由）与被收编的三份 2026-09 旧方案（00 / 01 / 02）已于 2026-12-30 随文档退役删除，本文是那场仲裁仅存的记录。§3B 的 R1–R15 安全自评是 Wave 1 / 2b 开工前的合规输入，行号为 2026-11-12 快照。
- **方法**：全仓侦察（既有设计发掘）+ 三路并行代理评估（产品能力 / 业界对齐 / 安全，均基于代码与规范事实）+ 本会话仲裁。
- **结论一句话**：项目存在一套**更权威的官方 agent 化设计**（v1.5.0-ai-productization-design.md，全部未实施）；本会话三份计划与它**三处方向性冲突、两处真互补**；同时评估发现了官方设计自身的若干缺口（SSRF 技术不可行项、限流误伤、quickstart 前端依赖缺失、CIMD 版本落后、Wave 3 范围偏窄）。

## 1. 既有设计发掘（本会话计划之外的）

| # | 设计 | 位置 | 状态 |
|---|---|---|---|
| 1 | **v1.5.0 AI 产品化设计**（Wave 0 llms.txt / Wave 2a RFC 9207+8707+mcp scope / Wave 1 fulla-mcp TS sidecar / Wave 2b CIMD / Wave 3 委托链） | [v1.5.0-ai-productization-design.md](v1.5.0-ai-productization-design.md)（现已被 v2 取代） | Wave 0 ✅（llms.txt 已上线）；**2a/1/2b 全部未实施** |
| 2 | **v1.5.0 纪元路线图状态追踪**（原文假设 V037/V038 可用；**2026-11-29 复核：迁移链已到 V046，下一空号 V047**） | 状态追踪文档已于 2026-12-30 退役删除，现行状态见 `docs/internal/status/project-status.md` | 停更于 09-27；v1.6.0 已发（10-30）但**未含 AI Waves** |
| 3 | **官方自动化接入指南**（device flow + client_credentials + "为什么没有 PAT"） | `docs/guides/automation.md` | 已发布；**verification_uri 例示 `/oauth2/device` 与代码现实（admin console）不符** |
| 4 | **v1.4.0 开放平台**（门户"我的应用"自助注册 + 配额 + 属主治理） | `apps/server/src/openplatform/ApplicationController.h`、`frontends/user/src/pages/account/ApplicationsPage.vue`、config.json:245 | 已落地（enabled=true） |
| 5 | **用户 device 批准页曾存在后被删**（页面调了不存在的端点，approve 是 admin-gated） | `frontends/user/src/router/index.ts:78-81` 注释留档 | 已删——自助批准是真实缺口 |
| 6 | PAT 否决决策（v1.4.0） | automation.md §3 + v1.4.0 设计文档 | 有效裁定 |

## 2. 冲突仲裁（本会话三计划 × 官方 Wave）

| 冲突 | 本会话计划 | 官方设计 | **裁定** |
|---|---|---|---|
| MCP server 形态 | 计划三：进程内 C++ JSON-RPC（AD-1 否决 sidecar） | Wave 1：TS sidecar（官方 SDK、零 C++、npm/GHCR、registry 上架） | **计划三主体废弃，被 Wave 1 取代**。官方理由链完整（TS 官方 SDK 承担协议合规；MCP 规范 stdio carve-out + Slack/Notion/Entra 手动建档先例双背书；安全评估 R14 不允许双 MCP server 并存）。计划三的评审资产（9728 MUST 遗漏、8707 排序机械门等）转为 Wave 1 的改进输入 |
| 第三方零接触注册 | 计划二 Phase 2：RFC 7591 initial-token DCR | Wave 2b：CIMD（URL client_id）；B1 裁定"不走裸 DCR" | **Phase 2 废弃**。硬事实：MCP 2026-07-28 规范已把 DCR 标 **deprecated**，注册优先级 = 预注册 → CIMD → DCR → 手输；Claude Desktop/Code、VS Code 已支持 CIMD。Phase 2 的 filter 链设计在技术上也有硬伤（前置 filter 放行跳不过后置 AuthorizationFilter，安全评估 R13③） |
| RFC 8707 时机 | 计划三 AD-5：推迟到"多 RS 出现" | Wave 2a：首发即做，REQUIRE_AUDIENCE=true day one | **官方胜**。8707 在 MCP 规范是 client MUST + RS MUST 校验，且官方裁定"独立安全价值不依赖 MCP 存在"；计划三"唯一 RS 风险受限"论据被安全评估 R5 否定（过渡态无机械门） |
| device 自助批准 | 计划二 Phase 1：`/api/me/device/*` + 门户 `/device` 页 | 官方 Wave 1 stdio 模式**隐含依赖**它但未列任务（批准现落 admin console） | **互补，Phase 1 升格为 Wave 1 前置依赖 + PAT 立场成立的前提**（安全评估 R10：PAT 否决叙事承诺的"device flow 等价物"现在被 admin-gate 卡死）。Phase 1 需补审计写（R13②：device approve 现状零审计） |
| 前端 AI 助手 | 计划一：全新空白区 | 官方无此设计 | **保留**，两处修订：R11 合入时即注册 exact scope（不留 catch-all）；R12 PII 出境检查单 + 支持自托管 LLM base_url |
| 接入指南 | 计划二 P0-2：新建 agent-onboarding.md | automation.md 已是官方指南 | **改写为修订 automation.md**（修 verification_uri 失实 + 补 PAT 叙事），避免双指南漂移 |

## 3. 改进项清单

### A. 本会话三计划的修订（动作）

1. **计划三标记"已被官方 Wave 1 取代"**，正文保留作备选记录与差异分析；其评审资产（9728 验收遗漏、8707 排序门、route_manifest/治理门口径）转入 Wave 1 增量表。
2. **计划二重构**：Phase 2（DCR）删除，替换为"对齐 Wave 2b CIMD + 锚 draft-03"；Phase 1 升格为 Wave 1 前置依赖并补审计任务；Phase 0 的 P0-2 改为修订 automation.md（含 verification_uri 失实修正 + PAT 叙事）；§7 out-of-scope 表更新（8707 已进 Wave 2a 首发清单；8693 触发条件"identity-chaining 出 RFC"已在 RFC Editor 队列 Final Approval Pending，需预备启动判断）。
3. **计划一微调**：AD-2 改为"合入即注册 exact scope 条目"（安全评估 R11，catch-all profile 会让所有登录用户可触发 LLM 成本）；风险表补 PII 出境检查项。

### B. 对官方 Wave 设计的增量输入（本评估新发现，官方设计书未覆盖）

| # | 增量 | 依据 |
|---|---|---|
| B1 | **Wave 2a 验收补 RFC 9728**：sidecar 侧 `/.well-known/oauth-protected-resource` 是 MCP 规范 MUST，官方 §6.3 提了"PRM 自发布"但未列验收项；同时补 `authorization_response_iss_parameter_supported=true` 元数据声明（规范已预告 9207 SHOULD→MUST） | 业界评估 §1 |
| B2 | **Wave 2b 锚 draft-03（2026-11-02）而非 draft-02**：-03 含 URL 规范化、loopback 例外、AS 限流授权、auth_method 数组、瞬时/终态失败区分——全是 AS 实现侧变更 | 业界评估 §1/§2 |
| B3 | **CIMD-lite SSRF 技术不可行项**：drogon HttpClient 无"解析后钉 IP"API → "先校验再 fetch"必然二次解析 = DNS rebinding TOCTOU；须 c-ares 解析钉 IP 建连 + IPv6 边界逐段枚举 + 30x 负向测试 + **lite 即带 per-IP fetch 限流**（限流被官方排在 hardened，未认证攻击者可借 authorize 驱动 fulla 出站扫描） | 安全评估 R7（阻断级） |
| B4 | **内省成功路径无限流 + 垃圾 token 200 清桶**：RateLimiter 仅计失败且成功清桶，无效 token 内省返回 200 active:false 计"成功"——sidecar 每请求内省模型上线前必须补独立成功计数桶 | 安全评估 R2（阻断级）+ 产品评估缺口 1 |
| B5 | **device 轮询 pending/slow_down 计入失败桶**：约 3 个并发 device 流（>30 次 pending/60s 同 (ip,client_id)）即 429 误伤——Wave 1 stdio 模式可用性的直接威胁，须豁免 pending/slow_down 或单独分桶 | 产品评估缺口 1 |
| B6 | **Wave 1 quickstart 的前端依赖不存在**：§6.1 说"门户三步勾 device_code+refresh_token+mcp:admin:read"，但 ApplicationsPage 表单**无 grant_types 选择**（CONFIDENTIAL 默认只有 client_credentials，ApplicationService.cc:1029-1030）、scope 是自由文本且无 self_service 发现端点——需补前端 grant_types 多选 + `GET /api/me/applications/scopes` | 产品评估缺口 3 |
| B7 | **8707 排序机械门**："Wave 2a 先于任何 MCP RS 合并"目前只是排期文字，应升为发布 checklist 机械项 | 安全评估 R5/R6 |
| B8 | **Wave 3 扩容**：identity-chaining -17 已在 RFC Editor 队列（触发条件数周~数月内可能达成）；MCP 自己的委托主战场是 ID-JAG/EMA（stable 扩展 + Okta/Ping/Auth0/Keycloak 矩阵快速填充）——Wave 3 应加 ID-JAG 接受（JWT bearer grant）与 DPoP watch 项 | 业界评估 §5 |
| B9 | **registry 预期管理**：官方 MCP Registry 仍 preview（v0.1，未 GA）、GitHub MCP Registry 人工审核且要求先上官方 registry——双上架列为锦上添花而非分发主渠道，quickstart 以 npx + 门户为主 | 业界评估 §3 |
| B10 | **审计/分页补齐支撑 9 工具**：`/api/admin/logs` 无 target_id/client_id/org_id/时间窗过滤（JSON 还丢 user_agent/request_id/org_id）；`GET /api/admin/clients` 无分页全表 + 三重 fan-out——工具 #1/#5 的质量直接受限 | 产品评估缺口 2 |
| B11 | **sidecar secret 纪律与 issuer 单源**：introspection secret 只经 env 注入（镜像/示例零 secret）+ 启动时拉取 fulla discovery 自校验 issuer 不匹配 fail-fast（双份 issuer 真相源漂移会全线 403 或逼运营关校验） | 安全评估 R3/R4 |
| B12 | **V037 consent 强化**：`mcp:admin:read` 置 self_service=true 后，任意用户可注册索取 admin 数据的应用，防线只剩 admin consent——consent 页对 requires_admin_role scope 需显著警告/二次确认 | 安全评估 R15 |

### C. 产品自身能力建设缺口（与 agent 无关也该修的，按阻塞度）

1. **运行时限流双缺口**（B4/B5 合并）：无 per-client/per-sub 成功限流 + 失败桶误伤合法轮询；且 RateLimiter 是进程内存单例，多实例不同步。
2. **审计与分页**（B10）：审计缺 client/target/org/时间窗维度；clients 全表返回线性劣化。
3. **SDK device 轮询 helper**（Python/Go/TS 三家）+ introspection 带缓存的 RS helper（sidecar 之外任何自建 RS 也需要）。
4. **可观测性**：业务指标只有 `LOG_INFO "[METRIC]"` 日志行，PromExporter `/metrics` 无业务计数（introspect/token per-client 量不可见）——agent 运营盲飞；DrogonMetrics 适配器接口已在，改写入 PromExporter 即可。
5. **org 治理深度**：无 revoke-by-org、require_mfa 只拦 org 上下文借用（roadmap I11 自认）、E2 策略包未做——企业 agent client 挂 org 后只有配额和 suspend 可管。

### D. 上线阻断门（安全评估裁定，实施任何 Wave/计划前）

1. CIMD-lite 的 SSRF 四件套（钉 IP/IPv6 枚举/30x 负向测试/lite 即带限流）——B3。
2. 8707 排序机械门 + 单一 MCP server 裁决——B7 + 冲突仲裁第 1 条。
3. introspect 成功计数桶——B4。
4. 计划二 Phase 1 补 device approve 审计写——R13②。
5. 计划一 exact scope——R11。

## 4. 建议下一步

1. ~~三份计划按 §3A 修订~~ **已执行（2026-11-12）**：计划二重构（Phase 2 废弃/Phase 1 升格+审计/P0-2 改写）、计划一修订（exact scope `ai:chat` + PII 风险）、计划三存档注记。
2. §3B 的 12 项增量已整理为 [wave-amendments-proposal.md](amendments-2026-11.md)（含接受状态跟踪表），待审阅后并入 v1.5.0-ai-productization-design.md 并在其 §13 决策日志记一笔。
3. 若排期 AI Waves：顺序建议 Wave 2a（含 B1/B4/B5/B11）→ 计划二 Phase 1（device 自助批准，Wave 1 前置）→ Wave 1（含 B6/B12）→ Wave 2b（含 B2/B3，锚 -03）。

## 5. 评估来源

- 三路评估代理全文（产品能力矩阵 8 面 / 业界对齐 6 主题 / 安全风险登记 R1-R15）已随本会话留存；关键外部来源：MCP 2026-07-28 规范与 roadmap、CIMD draft-03 datatracker、identity-chaining datatracker、Keycloak MCP 指南、官方/GitHub MCP Registry、Okta/Ping/Auth0 agent 产品线。
