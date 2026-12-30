# fulla AI 产品化路线图（2026-09 → 滚动）

> 版本：v1.0（2026-12-04）
> 性质：维护者规划文档（2026-12-30 起随 `docs/internal/` 入库，不进站点），GitHub 侧镜像 = issue/label 体系（见 §11）。
> 上游：[ai-productization-design-v2.md](../../designs/ai/ai-productization-design-v2.md)（**现行权威设计**，2026-12-21；#443 以其为 "Authoritative Design"）、
> [ai-research-2026-09.md](../../audits/ai-research-2026-09.md)（调研 + 09-18 勘误）、[agent-integration-research-2026-11.md](../../audits/agent-integration-research-2026-11.md)、
> 2026-12-03 窗口期复查（两路检索，结论已并入 §9）。
> **状态（2026-12-30 复核）**：Wave 0 / 2a / 3（核心）已交付（v1.7.0 / v1.8.0）；**Wave 1、Wave 2b 未开工**，以 GitHub [#443](https://github.com/voidvec/fulla/issues/443) 及 tracker [#440](https://github.com/voidvec/fulla/issues/440) / [#441](https://github.com/voidvec/fulla/issues/441) 为准。相对本文 v1.0 基线已发生的变化：(1) 权威设计由 v1.5.0 设计换为 v2（AI-H2，#439 已关），原 `designs/ai/archive/` 四份旧方案已随 2026-12-30 的文档退役删除；(2) **AI-H1 已于 2026-12-21 裁定**（#438 已关）——"无嵌入式 AI"放宽为 **Wave 4 = Admin Console 优先的 AI 助手**，§0 "明确不做 C 轨"与 §7 H-1 待裁定的表述作废；(3) 迁移锚点：迁移链已到 `V057`，下一空号 **`V058`**（§4 的"从 V051 起排"与 §9 的 V051 已过时）；(4) §6 联动矩阵里的 8707 authorize 侧绑定、I14 / `offline_access` 已随 v1.8.0 交付，B4 / B5 限流问题已随 v1.9.0（#539）解决。
> 与 IAM 路线图的关系：本路线图是**独立赛道**，但两个工作包与 IAM 路线图共用（§6 联动矩阵）——
> 不重复建 issue，AI 侧 issue 指向 IAM 侧 tracker。

---

## 0. 总目标与硬约束

**总目标**：把 fulla 从"高性能 OIDC core + IAM"延伸为"agent 时代的自托管身份层"——agent 能发现它（D 轨 AI-native DX）、操作它（A 轨官方 MCP server）、并被它保护（B 轨 auth-for-agents = 战略主攻）。**明确不做 C 轨内嵌 AI**（2026-09-12 裁定，PostHog Clippy 反例）。

**硬约束**（继承 IAM 路线图全部三条 + AI 侧两条）：

1. 无性能回归——五场景基准 ≥ 90%。
2. 无契约破坏——公共头 SemVer、oasdiff、错误码×8/端点×5 同步零遗漏；**另有三个 2026-12 新发现的隐藏门**：`CategoryA_InitOrderSnapshotTest`（OpenAPI 参数快照，新端点参数必须同步）、`llms.txt` 新鲜度门（改 docs/ 必须再生 website/static 产物）、错误码 en+zh-CN **双 locale** 同步（crossApp 属性测试强制）。
3. 开源核心承诺不破。
4. **叙事纪律**：只讲 "infra for agents"，禁用 "AI-powered IdP" 措辞（HN 受众对 AI-washing 敏感）；MCP 工具面 read-only 起步（Supabase 事件教训）。
5. **规范锚定**：MCP spec 2026-07-28（已核实 2026-12-03 无更新版本；下一版 2027-03-30）；CIMD 锚定 **draft-03**（2026-11-02）——设计文档 v1.5.0 里按 -02 写的 CIMD 章节已过时（见 A2-1 门槛）。

## 1. 阶段总览

| 波次 | 内容 | 状态 | GitHub tracker |
|---|---|---|---|
| **Wave 0 — AI-native DX** | llms.txt / llms-full.txt / README AI 段 | ✅ 2026-09-20（PR #224）；CI 新鲜度门持续守护 | （无独立 tracker，产物在 website/static/） |
| **Wave 2a — MCP 合规 AS（协议半）** | RFC 9207 `iss` + RFC 8707 resource indicators | ✅ **2026-12-03 交付**：9207 由 IAM 批次提前落地（#396/#398）；8707 = PR #421（已合并，5d21b3ed；#408 已回填） | IAM **P3-1**（#408，剩余 authorize 侧绑定 + I14） |
| **Wave 1 — 官方 fulla-mcp** | TS sidecar，9 个 read-only 工具，stdio + Streamable HTTP | ⬜ 未开工（**入口门槛见 §3 门**） | AI-W1 系列 issue |
| **Wave 2b — CIMD** | client-id metadata document（draft-03）+ mcp scope 种子 + 教程 | ⬜ 未开工（入口门槛：draft-03 语义 diff） | AI-W2 系列 issue |
| **Wave 3 — 委托链** | RFC 8693 token exchange（主体 = IAM P3-4）+ actor 归因 + ID-JAG/EMA 跟踪 | ⬜ 战略储备，随 P3-4 启动 | AI-W3 stage issue（+ #411） |
| **横切 H** | 冲突仲裁 / 设计修订并入 / 叙事复查 | 🔄 | AI-H1/H2 issue |

排期原则：**AI 波次不锚定版本号**（同 IAM P4 的 no-milestone 先例）；W1 机会型（零 C++ 改动，可并行于 P2 尾部）；W2b 搭 P3（v1.8.0）版本火车；W3 随 P3-4 启动。

## 2. 竞争窗口（2026-12-03 复查结论）

- MCP 已是 Linux Foundation AAIF 企业基础设施；registry 第三方统计 6.5 万+ servers（未核实，方向参考）。
- **窗口收窄但未关死**：Keycloak 26.6-26.8 有实验性 CIMD/8707 + Token Exchange 委托（Preview，明确面向 agent）+ 官方 MCP-AS 文档，但全部标 *Experimental*；Cognito 2026-11 一次补齐 8693/CIMD/DCR；Casdoor 已宣称合规；Zitadel/Authentik CIMD 未落地。
- **叙事修正**：不再讲"OSS 缺位"，改讲"clean、GA 级、2026-07-28 + CIMD-03 的自托管 AS"生态位。
- **重心漂移信号**：行业向 Agent Gateway（Okta Agent Gateway、Obot）与 client-issued EMA（WorkOS × Claude，ID-JAG，2026-12-01）漂移——8693 委托链（W3）的战略权重上升。

## 3. Wave 1 — 官方 fulla-mcp（工作包）

设计底稿：[v1.5.0-ai-productization-design.md](../../designs/ai/v1.5.0-ai-productization-design.md) §6.2 九工具表（Wave 1 最完整的工具面参考；原 2026-09 旧方案 `01-wave1-mcp-server` 已随文档退役删除）。TS 独立包，零 C++ 改动。

| ID | 工作包 | 要点 | 验收 |
|---|---|---|---|
| A1-1 | 包骨架 + CI | mcp/ 目录、tsconfig/vitest/eslint、`_mcp.yml`（reusable，低权限挂 ci.yml）、npm `fulla-mcp` + GHCR 双发布（首次发布手动，D-1） | `npm pack` 可 npx；PR CI 绿 |
| A1-2 | 工具面 | 9 个 read-only 工具（表驱动单一注册表）+ readonly 白名单双防线 + fulla 错误包络→MCP error 映射 | tools/list 恰好 9 工具；单测覆盖映射表与白名单断言 |
| A1-3 | 认证闭环 | stdio=device flow（MFA/WebAuthn/consent 原样生效）；http=PKCE + introspection guard（iss+scope 校验，client 白名单）；`FULLA_MCP_REQUIRE_AUDIENCE` 开关默认 true（依赖 PR #421 合并） | 快速入门两条 curl 后盲跑可复现；AC-1~AC-10（01 文档 §15） |
| A1-4 | 部署与文档 | compose sidecar + nginx `/mcp/` 路由 + Dockerfile（非 root）+ quickstart（盲跑验收）+ GitHub MCP Registry listing + dogfooding 博客（"How fulla protects its own MCP server"） | AC-7 全链路（WSL 预演环境）；教程文盲跑 |

**入口门槛（gate）**：
1. **V-6 核实**：`/api/admin/*` 对 bearer token（非 session）的鉴权路径——P1-8 RBAC enforcement 落地后答案可能已变。若 admin API 仅认 session → 切方案 B（introspect 后用 client_credentials 服务凭证调 API，切换代价 ~1 天，已在 01 文档 §6.3 备好）。
2. PR #421 已合并（A1-3 的 audience 校验和 A1-4 的教程都依赖 8707）。

## 4. Wave 2b — CIMD + 收尾（工作包）

| ID | 工作包 | 要点 | 验收 |
|---|---|---|---|
| A2-1 | CIMD（draft-03） | **门槛：先做 -03 语义 diff**（64KB→**5KB** 上限、redirect 精确匹配 + RFC 9700 loopback 随机端口例外、SSRF=RFC 6890 块（环回例外仅 dev）、错误/畸形文档不缓存、Cache-Control 策略）；`FULLA_CIMD_ENABLED` 默认待评审；V050 已被占用，**迁移从 V051 起排** | AC-5/AC-6（02 文档 §14，按 -03 修订后执行） |
| A2-2 | mcp scope 种子 + 教程 | V051+ 迁移种 `mcp:admin:read`/`mcp:admin:write`（requires_admin_role=true，ON CONFLICT 幂等）+ "Protect your MCP server with fulla" 教程（对齐 Keycloak mcp-authz-server/Ory Hydra guide） | 教程盲跑可复现；种子进迁移非文档（种子漏 email 教训） |

## 5. Wave 3 — 委托链（随 P3-4 启动，先立框架不拆包）

- **主体 = IAM P3-4（#411）**：RFC 8693 最小委托/换发面——AI 侧不另建 issue，只在该 issue 内补 agent 场景验收（actor claims 归因：fulla-mcp 边界消除服务凭证代调，审计 actor=真实用户）。
- **AI 侧增量**（触发后再拆包）：ID-JAG / Enterprise-Managed Authorization 跟踪（WorkOS × Claude EMA 已上线，2026-12-01——市场信号出现即评估）；DPoP 评估（MCP roadmap 优先项，2027-03-30 版可能定稿）。

## 6. 与 IAM 路线图的联动矩阵

| AI 波次 | IAM 联动 | 处理 |
|---|---|---|
| Wave 2a（8707） | **P3-1 = #408**（resource indicators + refresh scope narrowing I14） | PR #421 = #408 的 token 端点半程；合并后回填 #408 状态为"部分落地"，剩余：authorize 端点 resource 绑定（阶段 2 加固）+ I14 刷新收窄 + offline_access 签发策略 |
| Wave 3（8693） | **P3-4 = #411** | 同一 issue，AI 侧补 agent 验收项 |
| Wave 2b（CIMD） | IAM 无对应包 | AI 独有 |
| RFC 9207 / PAR / private_key_jwt | 已被 IAM 批次提前消化（#396/#398、P3-2/P3-3 已 CLOSED） | 历史联动，无需动作 |

## 7. 横切工作（H）

| ID | 事项 | 性质 | 说明 |
|---|---|---|---|
| H-1 | `plans/ai-frontend-assistant.md`（门户 AI 助手）与 C 轨"内嵌 AI 不做"裁定**冲突** | 决策（2026-11-12 评估遗留） | 半天可裁；裁定后要么关计划要么修订 C 轨裁定记录 |
| H-2 | B1-B12 修订提案（`designs/ai/amendments-2026-11.md`）并入 v1.5.0 设计正文；设计内 V047/V048 失效编号按 **V051+** 重排 | 文档整理 | amendments 被接受后提案文件移 archive（designs/ai README 纪律） |
| H-3 | 竞争叙事季度复查 | 例行 | 下一窗口：2027-03 MCP spec 发布前后；复查 Keycloak Experimental→GA 与 gateway/EMA 漂移 |

## 8. 风险登记（Top 5）

| # | 风险 | 缓解 |
|---|---|---|
| R1 | CIMD draft 仍在变动（WGLC 未结束） | 实现集中在 CimdMetadataFetcher 单元 + 开关可关；-03 diff 前置为门槛 |
| R2 | MCP spec 2027-03-30 版再漂移（9207 SHOULD→MUST 等） | 12 个月 deprecation 政策缓冲；发布后 30 天内做一次 diff |
| R3 | 单人带宽与 IAM 主线冲突 | W1 零 C++ 可穿插；W2b/W3 挂 P3 火车不抢 P2 |
| R4 | gateway/EMA 漂移架空"IdP 保护 MCP"叙事（Okta Agent Gateway、Claude-issued EMA） | W3 委托链正是 IdP 侧的应对；叙事随 H-3 复查校准 |
| R5 | AI-washing 反噬 | 叙事纪律（§0 硬约束 4）+ read-only 起步 |

## 9. 里程碑度量（同 IAM §10 风格）

| 度量 | 来源 | 频率 |
|---|---|---|
| llms.txt / llms-full.txt 抓取量 | nginx access log | 周 |
| 文档站来自 LLM referrer 会话占比 | website analytics（对照 Vercel ~10% 量级，3 个月 ~5% 达标） | 月 |
| `fulla-mcp` npm 周下载 | npm stats（30 天内三位数/周） | 周 |
| MCP Registry listing 状态 + star | registry 页 | 月 |
| "Protect your MCP server" 教程 PV 排名 | website analytics（进 docs top-10） | 月 |

## 10. DoD（每波次）

1. CI 全绿（含三个隐藏门：initorder 快照 / llms 新鲜度 / 双 locale 错误码）。
2. CHANGELOG 条目带 AI 包 ID（A1-1…A2-2）与 PR 号（对齐 IAM 的 P0-1…P3-8 惯例）。
3. 工具面变更必须过 readonly 白名单单测；安全相关路径出审计事件。
4. 波次复盘数据回填本文件 §9 + `docs/internal/status/project-status.md`。

## 11. GitHub 侧镜像（2026-12-04 建立）

| 层 | 载体 |
|---|---|
| 标签 | 复用 `roadmap`；新增 `AI-W1` / `AI-W2` / `AI-W3` |
| 伞型 | Roadmap: AI productization — auth for agents（Wave 0–3） |
| 阶段 tracker | AI Wave 1 / AI Wave 2b / AI Wave 3（Wave 3 内链 #411） |
| 工作包 | AI-W1-1…A1-4、AI-W2b-1/2（W3 不拆包，随 P3-4） |
| 横切 | AI-H1（assistant 仲裁）、AI-H2（设计修订并入） |
| 状态纪律 | 状态只记在本文件 + GitHub issue，**不记 designs/ai/**（沿用其 README 纪律）；工作包完成时 CLOSED 并在 CHANGELOG 带 ID |

## 12. 修订约定

- 本文件为活文档：波次完成回填 §1 状态列与 §9 数据；方案级变更升版本号。
   - 与 `docs/internal/designs/ai/` 冲突时：设计管"怎么做"，本文件管"做什么、什么顺序、什么状态"。
- 迁移编号：任何新迁移先核 `apps/server/migrations/` 实际空号（当前 **V051**，V050 已被 client_assertion_jtis 占用）。
