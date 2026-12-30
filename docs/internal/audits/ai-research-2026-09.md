# AI 产品化深度调研：MCP、原生 AI 服务，还是其它形式？

> 调研日期：2026-09-12（**2026-09-18 勘误与增量见文末附录**）
> 方法：三路并行网络调研（MCP 生态与竞品 / agent identity 赛道 / infra 产品 AI 化模式与社区反馈）+ fulla 本地代码与文档盘点。
> 所有外部事实均带来源 URL 与日期；无法核实的条目已显式标注。本地代码结论以本仓库当日 HEAD 为准。
>
> **下游文档**：方案先收编为 [`v1.5.0-ai-productization-design.md`](../designs/ai/v1.5.0-ai-productization-design.md)
> （2026-09-18），现行权威设计为 [`ai-productization-design-v2.md`](../designs/ai/ai-productization-design-v2.md)（2026-12-21）；旧三份方案已随 2026-12-30 的文档退役删除。
> **现状（2026-12-30 复核）**：**冻结的调研快照**（竞品与标准状态停在 2026-09-18）。§4.2 的协议缺口中 RFC 8707 / RFC 9207 已于 v1.7.0–v1.8.0 交付，Wave 0 已于 2026-09-20 交付（#224），仅 CIMD 仍未开工（[#441](https://github.com/voidvec/fulla/issues/441)）。保留价值：MCP 规范演进时间线、厂商矩阵与"自托管 OSS agent 身份"的竞品窗口分析是 AI 路线图 Wave 1 / 2b 定位的仅有出处；Keycloak 等竞品状态自 2026-09 起已漂移，引用前须重核。

---

## 0. 结论（TL;DR）

**这不是三选一的问题。对身份基础设施（fulla）而言，AI 产品化的正确形态与 SaaS 产品相反：不是"给产品加 AI"，而是"产品成为 AI 时代的身份层"。**

四形态裁定：

| 形态 | 裁定 | 理由 |
|---|---|---|
| **B. 为 agent / MCP 生态提供 auth（"auth for agents"）** | ✅ **战略主攻** | fulla 主场（OAuth2/OIDC 本身就是核心能力）；MCP 2026-07-28 spec 把 OAuth 2.1 + 一串 RFC 定为合规门槛，正好是 fulla 的作业范围；竞品已在抢跑但 OSS 自托管生态位仍有空白 |
| **A. 官方 fulla MCP server** | ✅ **低成本配套，尽快做** | 行业标配（Auth0/Okta/WorkOS/Clerk/Stytch/Ory/Supabase 全有）；核心价值是 dogfooding + HN 叙事，不是功能收入 |
| **D. AI-native DX（llms.txt / docs-MCP / 机器可读文档）** | ✅ **立即做，赶 9/15 发布** | 成本 1-2 天；有直接获客因果证据（Vercel ~10% 注册来自 ChatGPT；Supabase 60% 数据库由 agent 创建） |
| **C. 内嵌 AI 功能（copilot / 异常检测）** | ❌ **暂缓（至少 2026 内不做）** | PostHog Max AI 被用户戏称 Clippy 后砍掉重做的实证反例；Sentry Seer 的成功前提（专有 runtime 数据上下文）fulla 不具备；HN 受众对 AI-washing 高度敏感 |

推荐路线图见 §5。fulla 缺口盘点见 §4。

---

## 1. MCP 生态现状（2026-09）

### 1.1 协议演进与治理

| Spec 版本 | 关键变化（与 auth 相关） |
|---|---|
| 2025-03-26 | 首版；Streamable HTTP 取代 HTTP+SSE |
| 2025-06-18 | MCP server 定位为 **OAuth Resource Server**；RFC 9728 protected resource metadata 做 AS 发现；client **MUST** 实现 RFC 8707 resource indicators（防 token 混淆） |
| 2025-11-25 | 引入 **CIMD（Client ID Metadata Document）** 作为 DCR 的替代；新增 AS 防滥用、localhost redirect 风险、信任策略等安全章节 |
| **2026-07-28（现行）** | 最大一次修订：stateless core（去掉 initialize 握手/Mcp-Session-Id）；**DCR 正式 deprecated，CIMD 成为首选注册方式**（PR #2858）；**RFC 9207 `iss` 参数**（SEP-2468）；凭证绑定 issuer（SEP-2352）；Tasks 转为 extension；12 个月正式 deprecation 政策 |

来源：[spec changelog 2025-06-18](https://modelcontextprotocol.io/specification/2025-06-18/changelog)、[2025-11-25 authorization](https://modelcontextprotocol.io/specification/2025-11-25/basic/authorization)、[2026-07-28 changelog](https://modelcontextprotocol.io/specification/2026-07-28/changelog)、[Aaron Parecki: MCP authorization update 2025-11-25](https://aaronparecki.com/2025/11/25/1/mcp-authorization-spec-update)。

- **治理**：2025-12-09 Anthropic 把 MCP 捐给 Linux Foundation 旗下新成立的 **Agentic AI Foundation（AAIF，与 OpenAI/Block 共同发起）**（[Anthropic 公告](https://www.anthropic.com/news/donating-the-model-context-protocol-and-establishing-of-the-agentic-ai-foundation)、[MCP blog](https://blog.modelcontextprotocol.io/posts/2025-12-09-mcp-joins-agentic-ai-foundation/)）。MCP 已是企业基础设施，不再是单厂商项目。
- **Registry**：preview 2025-09-08 上线；API 2025-10-24 冻结 v0.1，**GA 未官宣**（[registry GitHub](https://github.com/modelcontextprotocol/registry)）。GitHub MCP Registry 2025-09-16 上线（[github.blog](https://github.blog/ai-and-ml/github-copilot/meet-the-github-mcp-registry-the-fastest-way-to-discover-mcp-servers/)）。
- **采纳**：OpenAI 2025-03、Google DeepMind 2025-04、Microsoft Build 2025-05（Windows 原生 MCP）。
- **Roadmap（2026-08-22 更新）**："**Agent Identity and Enterprise-Ready Security**" 是优先方向：DPoP 定稿、Workload Identity Federation（SEP-1933）、ID-JAG / Enterprise-Managed Authorization 扩展、**RFC 8693 token exchange**（[roadmap](https://modelcontextprotocol.io/development/roadmap)）。

### 1.2 当前 spec 对授权服务器（AS）的要求 = fulla 的合规门槛

对 [2026-07-28 authorization spec](https://modelcontextprotocol.io/specification/2026-07-28/basic/authorization) 的逐条核实：

- 基座：**OAuth 2.1**（draft-ietf-oauth-v2-1-13）+ RFC 6750 + RFC 8414 + RFC 7591 + **RFC 8707** + **RFC 9728** + **RFC 9207** + **CIMD**（draft-ietf-oauth-client-id-metadata-document-00）+ OIDC Discovery。
- AS **MUST** 实现 OAuth 2.1（PKCE 内含）；**MUST** 发布 RFC 8414 metadata 或 OIDC Discovery。
- **CIMD：SHOULD 支持**（AS 与 client 双侧）。**DCR（RFC 7591）：MAY，已 deprecated**，仅为无 CIMD 的 AS 保留兼容位。
- **RFC 8707**：client MUST 在 authorize/token 请求携带 `resource`（MCP server 的规范 URI）；MCP server **MUST** 校验 token audience 是自己，MUST NOT 接受/透传外来 token（防 confused-deputy / token passthrough）。
- **RFC 9207 `iss`**：AS SHOULD 携带并宣告 `authorization_response_iss_parameter_supported:true`；下一版预期升为 MUST。
- Bearer token 只走 `Authorization` header；401/403/400 语义 + `WWW-Authenticate` scope 提示 + `insufficient_scope` step-up；refresh token 规则；client 凭证按 issuer 隔离（SEP-2352）。
- RFC 9728 的实现主体是 **MCP server（resource server）一侧**，不是 AS。

### 1.3 身份厂商的 MCP 动作矩阵

| 厂商 | 官方 MCP server | "Auth for MCP/agents" 产品 |
|---|---|---|
| **Auth0/Okta** | ✅ Auth0 MCP（2025-09-02，stdio + device flow，[blog](https://auth0.com/blog/announcement-auth0-mcp-server-is-here/)）；Okta MCP（2025-09-22，OSS 自托管，[GitHub](https://github.com/okta/okta-mcp-server)） | ✅ "Auth for MCP" **GA 2026-05-06**，含 CIMD 注册（[blog](https://auth0.com/blog/auth0-auth-for-mcp-servers-generally-available/)） |
| **WorkOS** | ✅ management MCP server | ✅ [workos.com/mcp](https://workos.com/mcp)：AuthKit 作为 MCP 的 drop-in OAuth 2.1 AS；自称 GA 2026-05（vendor 声明，未独立核实） |
| **Clerk** | ✅ remote OAuth-protected，beta 2026-01-20（[changelog](https://clerk.com/changelog/2026-01-20-clerk-mcp-server)） | 部分 |
| **Stytch** | ✅ remote `mcp.stytch.dev`，2025-07-07（[blog](https://stytch.com/blog/stytch-mcp-server/)） | ✅ Connected Apps 定位 "auth for AI Agents & MCP"（2025-04-11 起） |
| **Ory** | ✅ [ory/mcp](https://github.com/ory/mcp)（TS，含 `@ory/mcp-oauth-provider`） | ✅ Hydra-for-MCP 集成指南 |
| **Supabase** | ✅ remote OAuth 2.1 `mcp.supabase.com/mcp` | 文档级 |
| **Keycloak** | ❌ 仅社区（[sshaaf/keycloak-mcp-server](https://github.com/sshaaf/keycloak-mcp-server)） | ⚠️ 官方文档有"用 Keycloak 当 MCP 的 AS"指南（[mcp-authz-server](https://www.keycloak.org/securing-apps/mcp-authz-server)，`mcp:tools` scope），但无 server 无产品 |
| **Zitadel** | ❌ 仅社区 + [feature request #9875](https://github.com/zitadel/zitadel/issues/9875) | ⚠️ 有 agent identity 文档 |
| **AWS Cognito** | ❌ | ❌（只作为他人 MCP 的 AS 教程出现） |
| **Microsoft Entra** | ⚠️ 间接（Microsoft MCP Server for Enterprise 2025-11，只读 Graph） | ✅ Entra Agent ID（见 §2） |

**要点：SaaS 厂商全部双线布局（自家 MCP server + "auth for MCP" 产品）；fulla 的 OSS 直接同类（Keycloak/Zitadel/Cognito）官方全部缺位 —— 这是时间窗口。**

---

## 2. Agent identity 赛道（标准 + 大厂 + 资本）

### 2.1 标准（IETF/OIDF）

| 草案/标准 | 状态（2026-09-12 核实） | 意义 |
|---|---|---|
| **Identity & Authorization Chaining**（draft-ietf-oauth-identity-chaining） | **-17（2026-07-19），已进 RFC Editor 队列**（[datatracker](https://datatracker.ietf.org/doc/draft-ietf-oauth-identity-chaining/)） | 跨信任域代理委托的基座：RFC 8693 token exchange 换 JWT grant → RFC 7523 兑换。agent 调下游服务的核心原语 |
| **CIMD**（draft-ietf-oauth-client-id-metadata-document） | -02（2026-07-06），**WG Last Call**（[datatracker](https://datatracker.ietf.org/doc/draft-ietf-oauth-client-id-metadata-document/)） | `client_id` = HTTPS URL 承载 client metadata，免预注册；MCP 2025-11-25 起采纳为推荐注册路径 |
| **ID-JAG / Cross-App Access**（draft-ietf-oauth-identity-assertion-authz-grant） | WG 采纳（2025-09），-04（2026-05-21） | IdP 发短时效 assertion，agent 到下游 AS 兑 token；标准化 Okta XAA；已纳入 MCP 授权扩展（[oauth.net/cross-app-access](https://oauth.net/cross-app-access/)） |
| DPoP | **RFC 9449（稳定）** | Google Agent Gateway 已用它把 token 绑定 agent 凭证 |
| Agent 相关个人 I-D（on-behalf-of-user、agent-grants、transaction-tokens-for-agents、multi-agent authz 等） | 均未 WG 采纳，早期提案（多篇来自 China Mobile/CNNIC） | 信号：agent 场景的 OAuth 扩展是活跃争议区 |
| OIDF | 无正式 agentic WG（未找到）；有 [AI Identity Management CG](https://openid.net/cg/artificial-intelligence-identity-management-community-group/)（2026-03 回应 NIST） | — |

### 2.2 大厂产品（全部已 GA 或接近）

- **Microsoft Entra Agent ID**：GA（[Learn 更新 2026-08-13](https://learn.microsoft.com/en-us/entra/agent-id/whats-new-agent-id)）。`agentIdentity` 对象 + blueprint、生命周期治理、OBO/自主 agent 的 access package、**针对 agent 的 Conditional Access 模板**（封锁高风险/自主 agent）。
- **AWS Bedrock AgentCore Identity**：**GA 2025-10-13**（[what's new](https://aws.amazon.com/about-aws/whats-new/2025/10/amazon-bedrock-agentcore-available/)）。三维身份（AWS/工作负载/用户）、跨重启持久 workload identity、凭证 vault、3-legged OAuth 入/出站 + session 绑定。
- **Google（Gemini Enterprise Agent Platform）**：Cloud Next '26 发布（[docs 2026-09-11 抓取](https://docs.cloud.google.com/gemini-enterprise-agent-platform/govern/agent-identity-overview)）。SPIFFE per-agent 身份、24h 自动轮换 X.509 + mTLS、**DPoP at Agent Gateway**、用户凭证 vault 化（agent 永远看不到）。
- **Okta/Auth0**："Auth for GenAI"（2025-04）→ "Auth0 for AI Agents"；推动 CIMD 与 XAA/ID-JAG 标准。
- **Ping "Identity for AI"**：2025-11 launch，2026 年初 GA（[PR](https://www.prnewswire.com/news-releases/ping-identity-launches-identity-for-ai-solution-to-power-innovation-and-trust-in-the-agent-economy-302606897.html)）。agent 一等身份 + 到期凭证。
- **CyberArk Secure AI Agents**：2025-12 GA（[BusinessWire](https://www.businesswire.com/news/home/20251104815025/en/CyberArk-Introduces-First-Identity-Security-Solution-Purpose-Built-to-Protect-AI-Agents-with-Privilege-Controls)）。agent 发现 + **只允许访问注册过的 MCP server + 每次调用全审计**；开源 Agent Guard。
- **SailPoint Agentic Fabric**（2026-05-11）：agent = 一类 machine identity，纳入 NHI 治理（发现/属主/access review）。
- **Cloudflare**：Agents SDK 内嵌 OAuth；企业 MCP 参考架构；MCP 流量检测 + WriteGuard 工具级写控（2026-08，[blog](https://blog.cloudflare.com/mcp-security-updates/)）。

### 2.3 资本信号

Composio $29M A 轮；Arcade 收购 Smithery（"MCP 的 Docker Hub"，7000+ servers）；Scalekit $5.5M；**Keycard $38M、Oak $60M（2026-07 出 stealth）、Hush $30M**（agent/NHI 方向，[Crunchbase News](https://news.crunchbase.com/cybersecurity/identity-security-startup-funding-ai-agents-sam-altman-world-orb/)）；Cerby $40M B（agentic AI 专项）；Clerk $50M C（agentic auth 需求驱动）。YC 2026 批次约 15 家 identity 初创在做"agent 的 scoped permissions / approval flows / audit logs"（[YC identity 榜单](https://www.ycombinator.com/companies/industry/identity)）。

> 注：Keycard/Oak/Hush 具体轮次金额来自搜索摘要，未直接核实原始稿；"Weld" 这家 agent identity 初创未能确认存在（之前的记忆有误，予以更正）。

### 2.4 "支持 agent 的 IdP" 功能清单（有需求证据的）

1. **CIMD 免注册接入**（MCP spec 硬要求 + IETF WGLC）
2. **Token exchange / actor claims 委托链**（RFC 8693 = identity chaining 与 ID-JAG 的基底；Google/Okta 产品已落地同模式）
3. **短时效、强绑定凭证**（DPoP / 短 TTL / audience binding——Google 24h X.509、Ping 到期凭证）
4. **Human-in-the-loop consent / OBO 授权**（draft-mishra-oauth-agent-grants；Entra OBO vs 自主 agent 区分；AgentCore 3LO session 绑定）
5. **Agent 生命周期 + 注册表 + 审计**（Entra blueprint、CyberArk allowlist+审计、SailPoint access review）
6. **针对 agent 的条件访问 / 风控**（Entra CA 模板）
7. **NHI 治理收敛**（WEF 引例：某 Fortune 500 有 420 万 NHI vs 5 万人类账号）

---

## 3. Infra 产品 AI 化的模式与社区反馈

### 3.1 三种形态的真实战绩

- **MCP server（普遍成功，已成 infra 标配）**：Neon（2024-12 首发→2025-04 remote）、GitHub（2025-04 local→2025-06-12 remote preview）、Stripe（remote-first `mcp.stripe.com` + OAuth）、Cloudflare（remote + 开源 workers-oauth-provider）、Supabase、Notion（2025-07-15 hosted GA）、Atlassian。**收敛路径：local stdio 先行 → remote HTTP + OAuth 是战略终态**（Stripe 例外，直接 remote-first）。
- **内嵌 AI（两极分化）**：
  - 成功案例的共同点 = **AI 站在产品已有的专有数据上下文上**（Sentry Seer：基于自家遥测的 AI 调试，AI Code Review 2025-09-24，Seer Agent 2026-01-27 扩张）。
  - 失败模式 = 贴牌 chatbot：**PostHog 2025-11-19 发文《为什么我们砍掉自己的 AI assistant》——用户把它当 Clippy**（[posthog.com](https://posthog.com/blog/why-we-killed-our-ai-product-assistant)）。HN 上 "AI features bolted on" 被类比为 2010 年强加社交登录按钮（[HN 45426205](https://news.ycombinator.com/item?id=45426205)）。
  - v0（~$42M ARR 估算）说明 AI-as-product-surface 能收钱，但流量 -64%（2025-05 起，Barclays 二手数据）显示波动极大。
- **AI-native DX（性价比之王）**：llms.txt 已是 devtools 事实标准（Stripe 2025-03 起、Cloudflare、Vercel、Mintlify/Fern/GitBook 自动生成）；**Mintlify 给每个托管文档站自动生成 docs-MCP server + 一键"install in Claude/Cursor"**；**Vercel ~10% 注册来自 ChatGPT**（rauchg，vendor 声明）。

### 3.2 最强因果证据：agent 可访问性 = 获客渠道

- **Supabase：~60% 的新数据库由 agent 创建**（CEO 在 YC 访谈，二手转述）；Series E 时 ~30% 注册来自 AI builder。
- Vercel：~10% 注册来自 ChatGPT（GEO/llms.txt 效果）。
- 都是**漏斗故事**而非功能收入故事——对开源项目（目标是 adoption）恰好是最相关的那类证据。

### 3.3 安全是 MCP 时代的主叙事（对 IdP 是利好）

- Supabase MCP 提示注入外泄事件（General Analysis 披露，Simon Willison 2025-07-06 定性 "lethal trifecta"）→ Supabase 的响应 = **read-only by default + 视 LLM 为不可信 + 弃 service_role**（[defense-in-depth-mcp](https://supabase.com/blog/defense-in-depth-mcp)）。
- 2026 年话语已成熟对抗：tool poisoning 为标志性威胁（抽样 ~5.5% server 中招，[Practical DevSecOps 2026](https://www.practical-devsecops.com/mcp-security-statistics-2026-report/)）；OWASP MCP Top 10 成形；OX Security 2026-04 披露影响 ~20 万实例的系统性缺陷（token audience 校验类，[CSA note 2026-05](https://labs.cloudsecurityalliance.org/research/csa-research-note-mcp-security-crisis-20260504-csa-styled/)）。
- **含义：token audience binding / scope 收紧 / 最小权限这些"教科书式 OAuth 卫生"，正是当前 MCP 生态最大缺口 —— 这恰是一个 IdP 的主场和卖点。**

---

## 4. fulla 现状盘点（2026-09-12，HEAD 实测）

### 4.1 已有（对齐 MCP-AS 合规门槛）

| 能力 | 状态 | 证据 |
|---|---|---|
| RFC 7591 DCR | ✅ 已实现 | `ClientRegistrationController`、`ClientRegistrationService`、`/oauth2/register`（openapi.yaml:3380） |
| Discovery | ✅ | `/.well-known/oauth-authorization-server`、`openid-configuration`、`jwks.json` |
| OAuth 2.0 核心流 | ✅ | authorize/token/consent/introspect/revoke/device flow/end_session（PKCE 强制） |
| Resource registry + 细粒度 scope | ✅ | `/api/admin/scopes`、`/api/admin/scopes/resources`（Tier-2 DB 驱动） |
| 强认证基座 | ✅ | WebAuthn（含 oauth2 流内 authenticate begin/finish）、MFA、backchannel logout |
| 治理面 | ✅ | organizations、roles、审计日志、token 撤销（by client/by user） |

### 4.2 缺口（对照 MCP 2026-07-28 spec + agent checklist）

| 缺口 | MCP spec 要求级 | 备注 |
|---|---|---|
| **RFC 8707 `resource` 参数**（authorize+token 接受 + audience 校验签发） | **MUST 级生态事实**（防 confused-deputy 的核心） | 代码中无 `resource` 参数处理——OX Security 报的 20 万实例缺陷即此类 |
| **RFC 9207 `iss`**（authorize 响应参数） | SHOULD（下版预期 MUST） | 现仅有 id_token/logout_token 的 iss claim，无 authorize 响应参数 |
| **CIMD**（client_id=URL + 拉取 metadata document） | SHOULD（DCR 已 deprecated） | fulla 有 7591 DCR 做底，CIMD 是新的注册通道 |
| **RFC 8693 token exchange**（actor/委托） | MCP roadmap 优先项；identity chaining 已进 RFC editor 队列 | 无（grep 命中全是 social login 上游 code 交换） |
| DPoP | roadmap（远期） | 无 |
| MCP 官方文档痕迹 | — | 官方 docs/ 中 **零 MCP 痕迹**（仅 docs-local 会话转储偶然命中） |
| 官方 MCP server | — | 无 |

**结论：fulla 离"MCP-compliant authorization server"只差两三个中等规模特性（8707 / 9207 / CIMD），而不是一次架构级改造。** 这是好消息，也是窗口期内的可执行命题。

---

## 5. 推荐路线图（结合 9/15 HN 发布窗口）

### Wave 0 — AI-native DX（本周，赶发布，不改代码）
- docs 站补 `llms.txt` / `llms-full.txt`（Mintlify 类托管平台一行开关；自托管则静态生成）。
- README/docs 加 "agent-ready" 段落：给 coding agent 的安装/配置指引（类 Stripe 的 instructions 段）。
- 博客（9/15-16 目标）可安全加入一段 "why an IdP matters in the agentic web" 叙事——不承诺日期。

### Wave 1 — 官方 fulla MCP server（1-2 周）
- **TypeScript 独立包**（行业全部如此：Keycloak/Auth0/Okta/Ory 的 MCP server 均为 npm 包，不进 C++ 单体；Cloudflare workers 托管 remote 是成熟路径）。
- **Read-only 工具集**（Supabase 事件教训）：列 clients/users/logs/dashboard stats/health。
- **用 fulla 自己当 AS 保护它**（client credentials 或 PKCE + resource scope）→ 一篇 "How fulla protects its own MCP server" 的 dogfooding 博客 = HN 叙事素材。
- AS 侧顺手补 **RFC 9207 `iss`**（小改动，SPEC 里 SHOULD）。

### Wave 2 — "MCP-compliant AS" 特性集（2-4 周，可并入 IAM hardening M2 协议闭合）
- **RFC 8707 `resource` 参数**：authorize/token 接受 + token 签发 audience 绑定 + 验证（这是防 confused-deputy 的正门，安全叙事核心）。
- **CIMD**：client_id 为 HTTPS URL 时拉取并校验 metadata document；DCR 保留兼容。
- 官方文档 quickstart：**"Protect your MCP server with fulla"**（对齐 Keycloak mcp-authz-server / Ory Hydra guide / Auth0 quickstart，OSS 同类里最薄的一环）。

### Wave 3 — agent 身份战略特性（季度级）
- **RFC 8693 token exchange**（actor claims / 委托链）——identity chaining 进 RFC editor 后需求会加速。
- 跟踪 ID-JAG / EMA（MCP 授权扩展已纳入）；agent 审计与 consent 强化可与安全审计 D 项批次（备份码/consent 强制等）合并设计。
- DPoP 远期排期。

### 明确不做（2026 内）
- 内嵌 AI copilot / AI 异常检测（PostHog Clippy 反例 + 无专有数据上下文 + C++ 侧 AI 基建成本高 + HN 受众敏感）。
- 自建 MCP registry / agent 平台类产品（超出现有边界）。

### 商业模式注记
Wave 0-2 全部建议进 AGPL core（生态标准特性，做不进核心就没有故事）；agent 治理/审计类高级能力（Wave 3 之后）可留作商业版差异化——届时再决策。

---

## 6. 风险与反面证据（诚实呈现）

1. **B 轨竞争密度极高**：Microsoft/AWS/Google/Okta/Ping/CyberArk/SailPoint 全部 GA，创业公司融资 $30M-60M 级。但他们打的是**企业治理**（lifecycle/CA/NHI）市场；"自托管 OSS IdP 给自己的 MCP server 当 AS"这个生态位，Keycloak/Zitadel/Cognito 官方至今缺位——fulla 能守的是开发者自托管场景，不是企业 NHI 治理。
2. **MCP 规范仍在快速漂移**（12 个月 deprecation 政策；9207/8707 的 SHOULD→MUST 升级预期）。跟 spec 的成本是持续性的——但这对任何想做 auth 的产品都一样，且这正是 fulla 的能力所在。
3. **二手数据风险**：Supabase "60%/90%"、Vercel "10%"、v0 ARR、llms.txt 站点数均为 vendor/二手声明，方向可信、数值不可引用到对外材料。
4. **AI-washing 反噬**：HN 受众对"贴牌 AI"高度敏感；fulla 的叙事必须是"infra for agents"而不是"AI-powered IdP"。
5. 本调研未验证的部分已在各节内联标注（registry GA、WorkOS GA 日期、若干融资数字、OIDF agentic WG 缺失等）。

---

## 附：本地盘点命令备忘

```bash
# DCR/TE/PAR：grep -rnE "\b(7591|7592|8693|9126|8707)\b" libs apps
# RFC 8707 resource 参数：grep -rnE '"resource"|resource_indicator' libs/drogon/src/controllers libs/oauth2/src  → 无命中
# RFC 9207 iss：仅 id_token/logout_token claim，无 authorize 响应参数
# MCP 文档痕迹：grep -rni mcp docs docs-local README.md → 仅 docs-local 会话转储偶然命中
```

---

## 附录：2026-09-18 勘误与增量（对抗性评审轮的四路复核）

### 勘误（修正本文正文的四条事实）

| # | 正文原说法 | 2026-09-18 复核结论 |
|---|---|---|
| E1 | §2.1 称 CIMD「-02，WG Last Call」 | **误记**：datatracker 状态仍 "I-D Exists"（-02, 2026-07-06），无 WGLC 记录（https://datatracker.ietf.org/doc/draft-ietf-oauth-client-id-metadata-document/） |
| E2 | §1.3 矩阵称 Keycloak「官方文档有指南但无 server 无产品」 | **已过时**：Keycloak 26.7.4（2026-09-16）官方文档 "Integrating with MCP" 已成体系（RFC 8414/9207/DCR、CIMD experimental），**但 RFC 8707 仍明确不支持**（对 MCP 2026-07-28 仅 Partially Supported）；Keycloak 并于 2026-09-12 加入 CNCF incubating。窗口仍在但收窄中 |
| E3 | §2.1 ID-JAG 表格名称 | 草案已更名 **draft-ietf-oauth-identity-assertion-authz-grant**（模式称 Cross-App Access / XAA，媒体类型 `oauth-id-jag+jwt` 保留）；identity-chaining -17 仍在 RFC Editor 队列未出编号 |
| E4 | §1.1 Registry「GA 未官宣」 | 维持：官方 Registry 仍 preview（API v0.1 冻结，未 GA）；规模 ~3,012 server（第三方口径 2026-03） |

### 增量（本文之后发生的事实）

- MCP spec 现行版仍 2026-07-28（无新版）；**2026-08-22 新 roadmap** 把 agent identity（DPoP/WIF/XAA/token exchange）列为一等优先，与 IETF OAuth/WIMSE 协作。
- Ory 发布商业产品 "Ory Agent Security"（2026-09-10）；Zitadel 07-09 月 agent identity 内容攻势 + v3 预览；**self-hosted OSS agent identity 位置仍无人**（Cakewalk 2026-04 盘点 8 家 agent IAM 全为商业 SaaS）。
- 商业化先例增量：n8n（license-key 单仓库标杆，Business/Enterprise 自托管 + 每日 phone-home + $2.5B 估值）、Metabase（AGPL+付费层：OSS 免费无限用户 / Enterprise $20k/年纯支持层）、Redis 8 以 AGPLv3 回归开源（2025-05）、HashiCorp→OpenTofu 分叉链（BSL 风险实证）；sso.tax 定价纪律（登录协议永不收费）；自托管 IdP 锚点带 Ory $770/年 → Cloud-IAM 225€/月 → Skycloak $599/月 → Metabase $20k/年。
- fulla 侧落地状态：**Wave 0（llms.txt/README agent 段）截至 2026-09-18 仍未实施**；Wave 1/2 未开工。

### 指针

以上全部已折入 [`v1.5.0-ai-productization-design.md`](../designs/ai/v1.5.0-ai-productization-design.md)
（组合排期 V037/V038、B1-B5 修复定谳、竞争矩阵刷新）与
[`../designs/tenancy/v1.5.0-real-tenant-design.md`](../designs/tenancy/v1.5.0-real-tenant-design.md) v2（商业化四条腿校准）。
