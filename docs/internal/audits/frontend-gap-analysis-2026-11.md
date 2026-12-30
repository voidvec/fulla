# 用户前端与管理员前端的后端能力实现差距调研

> 日期：2026-11-16 · 基准面：`apps/server/openapi.yaml` v1.6.0（105 path / 134 operation）
> 姊妹文档：[2026-11-16-frontend-gap-remediation-plan.md](../plans/frontend-gap-remediation-2026-11.md)（差距补齐实现计划）
> 目录索引：[README.md](README.md)
> **状态（2026-12-30 复核）**：这是 UF / AF / BE / XC / Q 编号的**权威台账**，被 `.claude/skills/release-audit/SKILL.md` "双前端能力闭环"一步点名。自 2026-11-16 基线以来：Phase 1+2 随 v1.7.0 交付；**UF-06（自定义属性编辑器）与 AF-04（资源-范围矩阵）已随 v1.9.0（#563）交付**；AF-06（邮件模板）部分闭环——v1.10.0（#578）补了"恢复默认模板"动作，但 e2e 与内存模式 404 降级仍未验证。**仍开放**：UF-09（双轨 HTTP 债务）、AF-06 尾项、XC-01（discovery 消费）、UF-10（后端 `/api/me` 分页）、Q-1（管理员社交登录，产品决定）、Q-5。§6 "完成项回填"表以本段为准；openapi 行号是 v1.6.0 时点快照。

---

## 1. 调研范围与方法

### 1.1 基准与对象

| 项 | 内容 |
|---|---|
| 能力基准 | `apps/server/openapi.yaml`（`info.version: 1.6.0`，openapi.yaml:821），并与控制器注册路由（`libs/drogon/src/controllers/*.cc` 的 `ADD_METHOD_TO`）交叉验证——三层一致性门禁保证两者集合相等，差集仅 7 个治理豁免路由（Swagger UI / `/login` 重定向 / OPTIONS 预检） |
| 错误码基准 | `libs/common/src/error/ErrorCatalog.cc`（44 应用码 + 13 OAuth2 协议码，按 NETWORK/DATABASE/VALIDATION/AUTHENTICATION/AUTHORIZATION/INTERNAL 六域） |
| 对象一 | `frontends/user`（用户门户 SPA，v1.6.0，Vue 3 + Pinia + vue-i18n，PKCE 登录流） |
| 对象二 | `frontends/admin`（管理控制台 SPA，挂 `/admin/` 子路径） |
| 契约事实 | `.claude/rules/frontend-contract.md`（PKCE 强制、token 内存态、社交流两段式等实测口径） |

### 1.2 调研维度

1. **功能覆盖**：后端每个能力域/端点在前端是否有对应 UI 与调用。
2. **接口调用**：调用的方法/路径/参数/响应消费是否与契约一致，参数是否被后端实际支持。
3. **权限与状态处理**：角色/scope 门控的前端侧实现、登录态恢复、列表状态（分页/过滤/空态）。
4. **异常与边界处理**：错误码目录覆盖、未知码兜底、401/403/429、降级与静默失败。

### 1.3 置信度分级

- **已确认**：本调研已用代码证据（file:line）双向核实。
- **疑似**：有单侧证据，另一侧需进一步验证。
- **待确认**：属于产品/路线图决策，不是代码可裁定的事实。

### 1.4 明确排除项（防误判为差距）

以下后端端点**语义上不属于两个第一方前端的消费面**，不计入差距：

| 端点 | 排除理由 |
|---|---|
| `POST /oauth2/introspect`、`POST /oauth2/revoke`（客户端语义） | RFC 7662/7009 面向**第三方 RP 客户端**（客户端凭据认证）；前端仅在 logout 中以自家 client 身份调 revoke，属正确用法 |
| `GET+POST /oauth2/end_session` | OIDC RP-Initiated Logout，由第三方 RP 发起重定向消费；门户自身登出走 `POST /oauth2/logout`（Bearer 单点）是正确口径（契约规则已裁定） |
| `POST /oauth2/device_authorization` | 设备侧（TV/CLI）发起，非浏览器前端消费 |
| `GET /.well-known/*`（openid-configuration / oauth-authorization-server / jwks.json） | 面向第三方 RP 的发现文档；第一方前端硬编码端点可接受（工程观察项见 XC-01） |
| `POST /oauth2/register` 在 user 前端侧 | 用户自建应用走 `/api/me/applications`（配额/门禁更严格），DCR 由 admin 控制台消费——已覆盖 |
| `GET /api/admin/dashboard`（静态欢迎载荷） | 有意不被消费：实时数据在 `/api/admin/dashboard/stats`，admin FE 已用（观察项 AF-08） |

---

## 2. 后端能力清单（基准面摘要）

按功能域归纳（完整端点级清单以 openapi.yaml 为准，此处列域与前端相关要点）：

| # | 能力域 | 端点数 | 前端相关要点 |
|---|---|---|---|
| A1 | OAuth2/OIDC 协议（authorize/token/introspect/revoke/register/end_session/userinfo/device） | 10 | PKCE 强制；userinfo v1.6.0 移除 legacy `username` 键；device approve 需 admin 角色 |
| A2 | 登录/会话（login/mfa-verify/password-change/logout/consent） | 5 | login 三分支 200（code/mfa_required/password_change_required）；未验证邮箱 403 `AUTHZ_ACCESS_DENIED` |
| A3 | WebAuthn/Passkey（注册 begin/finish、**登录 begin/finish**、列表、删除） | 6 | 登录起点无认证（session cookie）；删除允许删最后一个 |
| A4 | MFA 自服务（setup/verify/disable） | 3 | verify 返回 10 个 backup codes 仅一次 |
| A5 | 社交登录（providers 发现、两段式 authorize、github/google/wechat login、links 增删查） | 8 | state 一次性 600s；`AUTH_SOCIAL_ACCOUNT_NOT_LINKED`(5003) |
| A6 | 用户自服务（me/profile/password/注销、custom-attributes、authorized-apps、注册、邮箱验证 ×3、密码重置 ×2） | 13 | `resend-by-email` 匿名按 email 重发（#198）；custom-attributes 是 claim-mappings 的数据源 |
| A7 | 组织成员自服务（组织 CRUD、成员、**邀请 GET/POST/DELETE**、accept、org consents、consent-requests 全套含**申请人撤回**、继任提名全套） | 15 | 邀请 token 一次性 72h 仅创建时返回 |
| A8 | 组织管理 admin（列表/建/查/改/删、成员、transfer-ownership） | 7 | 删除级联 CLOSED |
| A9 | 开放平台应用自服务（me/applications GET/POST/**PATCH**/DELETE/**rotate-secret**/**transfer**、admin suspend/resume） | 8 | PATCH 缺席字段不变；transfer 个人↔org |
| A10 | Admin 用户管理（分页 q/role/locked 过滤、建（含 **must_change_password**）、查/改/删/禁/启、roles） | 9 | 建/改含 org_id 直接 400（废弃列） |
| A11 | Admin 客户端/角色/scope/claims/tokens/邮件模板 | 26 | `GET /api/admin/scopes/resources` 只读矩阵；tokens 列表支持 client_id/user_id 过滤（见 BE-01） |
| A12 | 审计与 dashboard（dashboard、stats、logs 分页、**logs/export CSV**） | 4 | export 支持 `all=true` 全量（上限 50 万行） |
| A13 | 发现/元数据（authorize-context、consent/context、well-known ×3） | 5 | 登录页/同意屏品牌与 i18n 文案 |
| A14 | 健康检查（health/live/ready） | 3 | ready 三态值域（not_configured 是健康态） |

---

## 3. 两个前端实现现状对比（域级矩阵）

图例：✅ 已覆盖 · ◐ 部分覆盖 · ➖ 不适用（该前端无此消费面） · ❌ 未覆盖

| 能力域 | user 前端 | admin 前端 | 说明 |
|---|---|---|---|
| A1 OAuth2 协议 | ◐ | ◐ | user：authorize/token/consent/userinfo ✅，**passkey 登录端点 ❌（UF-01）**；admin：token/userinfo/register/device-approve ✅。introspect/end_session 按排除项不计 |
| A2 登录/会话 | ✅ | ✅ | 双端均含 MFA 分支与强制改密分支（#145）；user 另有 consent 页（原生 form POST 跟 302，正确） |
| A3 Passkey | ◐ | ➖ | user：注册+列表 ✅，**登录 ❌（UF-01）**、**删除 ❌（UF-03）** |
| A4 MFA 自服务 | ✅ | ➖ | setup/verify/disable + backup codes 一次性展示 ✅ |
| A5 社交登录 | ◐ | ➖ | user：发现/两段式/三 provider 登录/绑定/解绑 ✅；**admin 登录页无社交入口（Q-1，待确认）** |
| A6 用户自服务 | ◐ | ➖ | **custom-attributes ❌（UF-06）**、**resend-by-email ❌（UF-05）**；其余 11 端点 ✅ |
| A7 组织自服务 | ◐ | ➖ | **邀请 GET 列表/DELETE 撤回 ❌（UF-02）**、**consent-request 申请人撤回 ❌（UF-07）**；其余 13 端点 ✅ |
| A8 组织管理 admin | ➖ | ✅ | 7 端点全覆盖（含 transfer-ownership 与级联删除） |
| A9 应用自服务 | ◐ | ✅ | user：GET/POST/rotate/DELETE ✅，**PATCH 编辑 ❌（UF-04a）**、**transfer ❌（UF-04b）**、创建表单缺 org_slug/grants（UF-04c）；admin：suspend/resume ✅ |
| A10 用户管理 | ➖ | ◐ | 全端点 ✅；**创建缺 must_change_password 选项（AF-03）**、role 过滤硬编码（AF-05） |
| A11 客户端/角色/scope/claims/tokens/邮件 | ➖ | ◐ | 仅 **scopes/resources 未消费（AF-04）**；其余 25 端点 ✅ |
| A12 审计/dashboard | ➖ | ◐ | stats/logs/export ✅；**export 无 all=true 选项（AF-06）** |
| A13 发现/元数据 | ◐ | ➖ | user：authorize-context + consent/context ✅（品牌降级正确）；well-known 见 XC-01 |
| A14 健康 | ➖ | ✅ | admin ready 三态渲染符合契约值域 |
| 权限与状态（横切） | ✅ | ◐ | user：org 角色 UI 门控（owner/admin/member v-if，OrganizationsPage.vue:609,633）✅；admin：**仅登录时 'admin' 角色断言，无细粒度权限（AF-01）** |

**总量口径**：后端 134 operation 中，扣除 §1.4 排除项（约 8 个）与各前端不适用面后——user 前端缺 **11 个 operation**（webauthn 登录 ×2、邀请 GET/DELETE ×2、webauthn 删除 ×1、应用 PATCH ×1、transfer ×1、resend-by-email ×1、custom-attributes ×2、consent-request 撤回 ×1）另加 1 处表单字段缺口（UF-04c）与 3 个错误码目录缺口（UF-08）；admin 前端缺 **1 个端点**（scopes/resources）另加 1 个表单选项（must_change_password）与 1 个导出选项（all=true）；后端契约文档缺 1 处参数记录（BE-01）。

---

## 4. 差距明细

> 每项含：状态置信度 / 维度 / 描述 / 证据 / 影响范围 / 严重程度 / 优先级 / 可验证依据。
> 严重程度：高（功能闭环受损或安全卫生）· 中（管理效率/明确 UX 缺口）· 低（打磨/工程债）。
> 优先级：P1（应尽快）· P2（下一迭代）· P3（择机）。

### 4.1 用户前端（frontends/user）

#### UF-01 【已确认·高·P1】Passkey 登录流缺失——注册的凭据无法用于登录

- **维度**：功能覆盖 / 接口调用。
- **描述**：后端提供完整的 passkey 登录端点 `POST /oauth2/webauthn/authenticate/begin` 与 `/finish`（openapi.yaml:6656/6668，session cookie 认证、失败统一 401 AUTH_INVALID_CREDENTIALS），user 前端登录页没有任何 passkey 登录入口，全仓库无这两个端点的调用。
- **证据**：`frontends/user/src/pages/auth/LoginPage.vue` 仅账密 + MFA + 社交三种入口；`frontends/user/src/pages/account/SecurityPage.vue:263,300` 只调用 register/begin+finish 与列表。
- **影响**：功能闭环断裂——用户按 UI 引导注册了 passkey，之后却不能用它在门户登录（passkey 恰恰是后端 A3 域的核心价值）；安全侧还叠加 UF-03（不能删旧凭据）。
- **可验证依据**：`grep -rn "authenticate/begin" frontends/user` 无结果；e2e `security-features.spec.ts` 只有注册用例、无登录用例；手动在登录页找不到 passkey 按钮。

#### UF-02 【已确认·中·P2】组织邀请只能创建——无列表、无撤回

- **维度**：功能覆盖 / 状态处理。
- **描述**：后端 `GET /api/me/organizations/{slug}/invitations`（列待处理邀请）与 `DELETE .../invitations/{invitationId}`（撤回）已提供（openapi.yaml:3848/4663）；前端只实现了 `POST`（OrganizationsPage.vue:362）并在创建瞬间展示一次性 token（OrganizationsPage.vue:366）。
- **影响**：邀请发错邮箱无法撤回（72h 内占用邀请席位）；管理员看不到有哪些待处理邀请及其过期状态；一次性 token 错过展示时机后无处找回（只能撤回重发——而这也不可用）。
- **可验证依据**：`grep -rn "invitations" frontends/user/src/pages/account/OrganizationsPage.vue` 仅 1 处 POST；e2e `open-platform.spec.ts` 无邀请列表/撤回断言。

#### UF-03 【已确认·中·P1】Passkey 凭据不能删除

- **维度**：功能覆盖 / 安全卫生。
- **描述**：后端 `DELETE /api/me/webauthn/credentials/{credentialId}` 已提供（openapi.yaml:5173，允许删最后一个、外人凭据 404 防枚举）；前端凭据列表只读（SecurityPage.vue:595-621 仅展示 name/sign_count/active）。
- **影响**：设备丢失/换机后无法从 UI 移除旧凭据，凭据越积越多且存在被盗凭据无法作废的安全隐患（后端刻意放行"删最后一个"正说明这是预期操作）。
- **可验证依据**：`grep -rn "DELETE" frontends/user/src/pages/account/SecurityPage.vue` 的 webauthn 段无删除调用；与 UF-01 同域，可一并验收。

#### UF-04 【已确认·高·P1 / 中·P2】自建应用管理三处缺口：编辑、转移、创建表单字段

- **维度**：功能覆盖 / 接口调用。拆三子项：
  - **UF-04a【高·P1】**：`PATCH /api/me/applications/{clientId}`（改 name/redirect_uris/grants/scopes/logo_uri，openapi.yaml:3260）无调用。ApplicationsPage.vue 仅有 GET(:57)/POST(:79)/rotate-secret(:99)/DELETE(:115)。**影响**：redirect_uri 配错只能删除重建，而软删会"立即从授权/token/内省消失"——授权关系全丢，对已上线应用是破坏性操作。
  - **UF-04b【中·P2】**：`POST .../transfer`（个人↔org 转移管理锚，openapi.yaml:3443）无调用。**影响**：个人建的应用无法归入组织管理（组织化运营路径断点）；与 UF-04c 叠加后"在 org 语境下建应用"与"事后转入 org"两条路都不通。
  - **UF-04c【中·P2】**：创建表单（ApplicationsPage.vue:70-84）只送 name/client_type/redirect_uris/scopes/logo_uri，缺后端支持的 `org_slug`（在指定组织下建）与 `allowed_grant_types`（grant 白名单）。**影响**：grant 类型只能吃默认值；无法直接为组织建应用。
- **可验证依据**：`grep -n "http.\(patch\|post\|delete\|get\)" frontends/user/src/pages/account/ApplicationsPage.vue`；对照 openapi.yaml:3103-3443 请求体定义。

#### UF-05 【已确认·中·P2】登录被"邮箱未验证"阻断时无自助恢复路径

- **维度**：异常与边界处理。
- **描述**：开启 `auth.require_email_verification` 时（**prod 配置为 true**，apps/server/config/config.prod.json:258），登录返回 403 `AUTHZ_ACCESS_DENIED`（描述 "login: email not verified"，libs/drogon/src/controllers/SessionController.cc:832-837）。前端该码落入通用"拒绝"文案，且登录页没有调用后端已提供的匿名端点 `POST /api/verify-email/resend-by-email`（openapi.yaml:5412，#198 专为此场景加的防枚举重发）。
- **影响**：prod 环境下未验证用户被锁在门外且提示语不着边际，唯一出路是翻旧邮件——注册转化率直接受损。该端点是后端专门为此场景实现的，前端未接。
- **可验证依据**：`grep -rn "resend-by-email" frontends/user` 无结果；`grep -n "AUTHZ_ACCESS_DENIED" frontends/user/src/services/messages/en.ts` 文案为通用拒绝（无邮箱验证语境）。

#### UF-06 【已确认·低·P3】自定义属性（custom attributes）无任何 UI

- **维度**：功能覆盖。
- **描述**：后端 `GET/PUT /api/me/profile/custom-attributes`（openapi.yaml:5199，深度≤2/≤8KiB/键规则校验）是 admin 侧 claim-mappings（`source_path: custom_attributes.<key>`）的唯一用户侧数据源；user 前端未调用。错误码 `CUSTOM_ATTRIBUTES_INVALID` 也只在 admin 目录有文案（admin messages/en.ts）。
- **影响**：管理员配置了 custom_attributes 来源的 claim 映射后，用户没有任何途径填充这些属性——整条"用户属性 → token claims"链路在 UI 层断裂（只能裸 API 调用）。当前若无部署使用 claim-mappings+custom-attributes 组合则影响为潜在。
- **可验证依据**：`grep -rn "custom-attributes" frontends/user/src` 无结果。

#### UF-07 【已确认·低·P3】consent-request 申请人不能撤回自己的请求

- **维度**：功能覆盖。
- **描述**：后端 `DELETE /api/me/organizations/{slug}/consent-requests/{requestId}`（申请人撤回，他人 id 统一 404 防枚举，openapi.yaml:4426）无前端调用；OrganizationsPage 只实现了提交（经 RequestOrgAuthModal.vue:62）与管理者审批/拒绝（:204/:224）。
- **影响**：成员提交错应用的授权请求后只能等管理员拒绝，流程噪音。
- **可验证依据**：`grep -rn "consent-requests" frontends/user/src` 无 DELETE 调用。

#### UF-08 【已确认·低·P2】错误码目录缺 3 个用户侧实际会遇到的码

- **维度**：异常与边界处理。
- **描述**：与后端 ErrorCatalog 44 码对比，user 前端目录（services/messages/en.ts，31 个后端码）缺：
  - `AUTH_SOCIAL_ACCOUNT_NOT_LINKED`（5003/403）——社交登录交换时账号未绑定且禁用自动建号就会返回（openapi.yaml:2939 域），此时用户看到的是 `__unknown__` 兜底"发生未知错误"而不是"请先绑定账号"引导；
  - `WEBAUTHN_INVALID_ATTESTATION` / `WEBAUTHN_CHALLENGE_MISMATCH`——passkey 注册后端校验失败时同样落兜底（本地 DOMException 已有区分处理 SecurityPage.vue:313-328，但后端 400 未覆盖）。
  - （`AUTH_MFA_REQUIRED`/`AUTH_PASSWORD_CHANGE_REQUIRED` 为 200 分支结构性处理，不需文案；`CUSTOM_ATTRIBUTES_INVALID` 随 UF-06 一并补。）
- **影响**：三个真实场景的错误提示不可理解；与 admin 目录的镜像一致性测试（Property 14）只测交集映射，不报缺码。
- **可验证依据**：`grep -c "" 对比`——后端 `grep -oE '"[A-Z]+_[A-Z_]+"' libs/common/src/error/ErrorCatalog.cc | sort -u` 与前端目录做差集，差集中用户可达的即上述 3+1 码。

#### UF-09 【已确认·低·P3】services 层与页面层 HTTP 调用双轨并存（工程债）

- **维度**：接口调用（工程质量）。
- **描述**：userService 14 个导出中 9 个无调用方（getProfile/changePassword/setupMfa/verifyMfaSetup/disableMfa/getAuthorizedApps/revokeApp/resendVerificationEmail/verifyEmail/register/requestPasswordReset/confirmPasswordReset 等与页面内直接调用并存）；auth 域 4 个页面（Register/ForgotPassword/ResetPassword/VerifyEmail）用裸 axios（无共享实例的 Bearer/401 刷新/超时管辖）。
- **影响**：同一端点两份实现漂移风险（改契约改一处漏一处）；裸 axios 路径不受统一拦截器与超时约束。这些是公开端点，无 401 刷新需求，**功能上无害**，纯维护性债务。
- **可验证依据**：调用方计数见调研清单 §1.1-1.2；`grep -rn "axios.post\|axios.get" frontends/user/src/pages` 列出裸调用点。

#### UF-10 【已确认·信息·P3】列表端点全量拉取、响应 total 未消费

- **维度**：状态处理。
- **描述**：authorized-apps/applications/organizations/members 均一次性全量拉取；后端这些 `/api/me` 端点本身也无分页参数（响应含 total 字段，前端未用）。
- **影响**：当前规模无碍；属于与后端一致的**已知边界**，单侧无法改善（见 Q-5）。
- **可验证依据**：`grep -rn "per_page\|page=" frontends/user/src` 无结果。

### 4.2 管理员前端（frontends/admin）

#### AF-01 【已确认·中高·P1】细粒度权限模型未落地——委托运营角色完全无法使用控制台

- **维度**：权限与状态处理。
- **描述**：后端已实现对象级权限体系：`GET/PUT /api/admin/roles/{id}/permissions`（P1-8）、RBAC 规则支持 `permissions: [users:read]` 形态（apps/server/config.json:207-224，最长模式优先）、scope 门 `users:read/write` 等细粒度 scope（全部 `implied_by: ["admin"]`）。admin 前端：① 登录/恢复会话时硬断言 `user.roles` 含字面 `'admin'`（frontends/admin/src/stores/auth.ts:105-109），不含即登出；② 路由守卫只判 `requiresAuth`（router/index.ts:103-118），无菜单级/按钮级权限控制。
- **影响**：管理员通过角色权限 UI（RolesPage 已能配 users:read 等）委托出的运营账号**登录控制台即被踢出**——后端授权模型与前端门禁脱节，P1-8 的管理面形同虚设。当前单管理员部署无感，多角色运营一上就撞。
- **可验证依据**：auth.ts:105-109 与 userinfo `roles` 字段；创建一个仅有 `users:read` 权限角色的用户访问 /admin/ 会被 "Admin role required" 拒绝，但其 token 直接调 `/api/admin/users` 是 200。

#### AF-02 【已确认·中·P2】users 过滤与角色指派的实现折扣

- **维度**：接口调用 / 状态处理。拆两点：
  - **role 过滤硬编码**：后端 `role` 参数接受任意角色名（openapi.yaml:2489），前端下拉只有 admin/user 两项（UsersPage.vue:222-265）——自定义角色无法过滤。
  - **列表页角色指派为自由文本**：逗号分隔手输（UsersPage.vue:480-485），与详情页复选框（数据来自 GET /api/admin/roles，UserDetailPage.vue:95）风格不一致，角色名拼写错误要到提交才失败。
- **影响**：管理效率与一致性；随自定义角色增多而加重。
- **可验证依据**：对照两页实现；POST `/api/admin/users` 201 响应中的 `roles_failed` 字段（部分失败语义）恰说明后端预期角色名可能无效。

#### AF-03 【已确认·低·P2】创建用户缺 `must_change_password` 选项

- **维度**：功能覆盖。
- **描述**：后端 `POST /api/admin/users` 支持 `must_change_password`（openapi.yaml:2489 建用户 body），且后端有完整的强制首登改密流（login 返回 password_change_required → /oauth2/password/change，两个前端登录页都已实现消费端）。admin 创建表单（UsersPage.vue:393-447）有 email_verified/mfa_enabled 复选框但缺此字段。
- **影响**：管理员无法从控制台发起"首登强制改密"账号（如代创建的初始账号），后端这条已实现的安全流程前端无入口。
- **可验证依据**：`grep -n "must_change_password" frontends/admin/src` 仅 UserDetailPage 编辑态有（Info tab）；创建表单无。

#### AF-04 【已确认·低·P3】`GET /api/admin/scopes/resources`（路径→scope 矩阵）未消费

- **维度**：功能覆盖。
- **描述**：后端提供只读的 (path,method)→required_scopes 矩阵（openapi.yaml:2366，#43）；设置页只展示了 scope 目录与 OIDC 密钥状态（SettingsPage.vue:55,70），未调用该端点。
- **影响**：配置 roles/permissions 时缺一个权威参考视图（哪个权限控制哪些端点），管理员需翻 openapi 才能判断委托范围。
- **可验证依据**：`grep -rn "scopes/resources" frontends/admin/src` 无结果。

#### AF-05 【已确认·低·P3】审计 CSV 导出无"全量"选项

- **维度**：接口调用。
- **描述**：后端 `/api/admin/logs/export` 支持 `all=true`（或 from/to 窗口，上限 `audit.export_max_rows` 默认 50 万，openapi.yaml:1612）；前端固定用近 24h 窗口导出（LogsPage.vue:74-88，空默认近 24h 以规避 WINDOW_REQUIRED），未提供 all 选项。
- **影响**：合规/年度审计需要全量导出时只能手工拉大窗口；属可用性折扣非功能缺失。
- **可验证依据**：`grep -n "all" frontends/admin/src/pages/logs/LogsPage.vue` 导出参数段无 all。

#### AF-06 【已确认·低·P3】email-templates 页无 e2e 覆盖、memory 部署 404 无降级提示

- **维度**：异常与边界 / 测试基线。
- **描述**：该页功能完整（列表含内容/编辑/测试发送，openapi 列表响应自带 subject/body_* 故 GET 单条不必调），但：① 21 个 e2e spec 中无专属用例；② memory 存储部署该端点 404（openapi.yaml:1463），页面无专门"当前部署不支持"降级文案（EmailTemplatesPage.vue 无 404 分支），会落通用错误横幅。
- **影响**：回归无防护；memory 部署（如本地 dev）体验混淆。
- **可验证依据**：`ls frontends/admin/tests/e2e/` 无 email 相关 spec；页面代码无 404 特判。

#### AF-07 【已确认·信息·P3】admin 登录页无社交登录入口

- **维度**：功能覆盖（待产品确认，见 Q-1）。
- **描述**：后端 `/api/auth/providers` 及三 provider 登录端点与角色无关（社交账号绑定本地账号后可有任何角色）；admin 登录页仅账密+MFA。
- **影响**：即便社交账号具有 admin 角色，也无法用它登入控制台（可登门户）。是否要支持属产品决策。

#### AF-08 【信息·非差距】`GET /api/admin/dashboard`（静态欢迎载荷）未调用

- 有意为之：仪表盘用 `/api/admin/dashboard/stats`（实时统计）+ `/health/ready`。记录在案防止后续误判为遗漏。

### 4.3 跨端 / 两侧前端共同观察

#### XC-01 【已确认·低·P3】两前端均不消费 OIDC 发现文档，端点全硬编码

- **维度**：接口调用（健壮性）。
- **描述**：`/.well-known/openid-configuration` 声明的端点地址在两个前端全部硬编码（login/token/userinfo/revoke/logout 等）。
- **影响**：第一方前端与 OP 同源部署时可接受；若后端路径演进（v2 前缀等）需改代码。属可选健壮性改进，非缺陷。
- **可验证依据**：`grep -rn "well-known" frontends/*/src` 无结果。

#### XC-02 【已确认·非差距·记录】userinfo legacy `username` 键移除无前端影响

- 后端 v1.6.0 从 UserInfoResponse 移除 legacy `username`（openapi.yaml:281-284）。两前端展示用户名走 `name` 字段（user：AppLayout.vue:79-107、ProfilePage 用 /api/me 的 username；admin：AdminLayout.vue:99），组织成员/管理页用各自 API 的 username 字段。**已核实无消费点断裂**。user 前端 `types/index.ts:39` 的 User.username 声明为宽泛类型（来自 userinfo 时可能为空），无运行时引用。

### 4.4 后端契约文档差距（治理项，非前端缺陷）

#### BE-01 【已确认·中低·P2】openapi.yaml 未记录 `/api/admin/tokens` 的过滤参数

- **维度**：接口契约文档。
- **描述**：实现读取 `client_id`/`user_id` 过滤与 `page`/`per_page`（libs/drogon/src/admin/TokenManagementService.cc:69-83），且 admin 前端已在用（TokensPage.vue:283-315 过滤 + 分页）；但 openapi.yaml:2402 的 GET 定义**没有任何 query 参数记录**（仅 bearer 安全项）。
- **影响**：契约文档与实现漂移；CI 门禁只校验 METHOD+path 集合，不校验参数级，后续若有人"以 spec 为准"清理前端参数会误伤可用功能；也会误导 API 消费者。
- **可验证依据**：`sed -n '2402,2416p' apps/server/openapi.yaml` 无 parameters 段；对照 TokenManagementService.cc:71-72。

---

## 5. 影响评估

### 5.1 按用户旅程归并

| 旅程 | 受影响差距 | 综合评估 |
|---|---|---|
| 登录与恢复 | UF-01、UF-05、AF-07 | prod 强制邮箱验证时新用户流失风险（UF-05）；passkey 投入无回报（UF-01） |
| 账号安全自助 | UF-01、UF-03、UF-08 | 安全能力（passkey）注册/删除/登录三环缺两环；错误提示兜底降低可信度 |
| 自建应用（开放平台） | UF-04a/b/c | 最重的功能闭环缺口：应用生命周期"建-改-转-密钥-删"五环缺"改/转"两环，改配置=破坏性重建 |
| 组织协作 | UF-02、UF-07 | 邀请不可管理（列表/撤回）；请求不可撤回；不影响核心授权流 |
| 管理运营 | AF-01、AF-02、AF-03、AF-05 | AF-01 使后端委托权限模型在前端不可用；其余为效率折扣 |
| 平台演进（claims 定制） | UF-06、AF-04 | custom-attributes 无 UI 使 claim-mappings 的用户侧数据源断链；scope 矩阵无视图 |

### 5.2 风险集中点

1. **契约漂移类**（BE-01、UF-09）：现有 CI 门（三层路由一致、组件双副本、错误目录 Property 14）都**不覆盖参数级与"目录码超集"**，同类问题会再生。
2. **单侧可实现**：除 UF-10（分页需后端先行）与 AF-01（需后端 userinfo 暴露 permissions 或前端拉取角色权限——后端 roles/permissions API 已有，纯前端可做）外，全部差距可前端单侧补齐，不动后端行为。
3. **e2e mock 契约**：补差距必须同步改 `tests/e2e/helpers/mock-api.ts`（契约规则明示：修功能不修 mock = 假绿）。

---

## 6. 优先级汇总表

| 优先级 | 编号 | 标题 | 严重度 | 置信度 | 状态 |
|---|---|---|---|---|---|
| P1 | UF-01 | Passkey 登录流缺失 | 高 | 已确认 | ✅ 已完成（`198a7abc`、`13de5a1d`） |
| P1 | UF-03 | Passkey 凭据不能删除 | 中 | 已确认 | ✅ 已完成（`198a7abc`） |
| P1 | UF-04a | 自建应用不能编辑（PATCH） | 高 | 已确认 | ✅ 已完成（`fb626add`、`13de5a1d`） |
| P1 | AF-01 | 细粒度权限模型未落地（委托角色被拒） | 中高 | 已确认 | ✅ 前端完成（`ad16075e`、`5f92e53a`；服务端白名单配套见 #375） |
| P2 | UF-02 | 组织邀请无列表/撤回 | 中 | 已确认 | ✅ 已完成（`2142d7d5`） |
| P2 | UF-04b | 应用个人↔组织转移缺失 | 中 | 已确认 | ✅ 已完成（`bed4880f`） |
| P2 | UF-04c | 创建应用缺 org_slug/grant 字段 | 中低 | 已确认 | ✅ 已完成（`bed4880f`） |
| P2 | UF-05 | 邮箱未验证登录阻断无自助恢复 | 中 | 已确认 | ✅ 已完成（`94f2d06c`） |
| P2 | UF-08 | 错误码目录缺 3 码 | 低 | 已确认 | ✅ 已完成（`d5b1eb26`、`56514f87`） |
| P2 | AF-02 | role 过滤硬编码 / 角色指派自由文本 | 低 | 已确认 | ✅ 已完成（`aafdae3b`） |
| P2 | AF-03 | 创建用户缺 must_change_password | 低 | 已确认 | ✅ 已完成（`aafdae3b`） |
| P2 | BE-01 | openapi 缺 tokens 过滤参数记录 | 中低 | 已确认 | ✅ 已完成（`362a38c2`） |
| P3 | UF-06 | custom-attributes 无 UI | 低 | 已确认 | ⏳ Phase 3 排期（T3.1；Q-4 已裁定通用编辑器） |
| P3 | UF-07 | consent-request 申请人撤回缺失 | 低 | 已确认 | ✅ 已完成（`440fc0c1`、`a54989c3`；覆盖提交后当场与管理者队列，普通成员刷新后需后端接口） |
| P3 | UF-09 | services 层双轨 HTTP（工程债） | 低 | 已确认 | ⏳ Phase 3 排期（T3.3） |
| P3 | UF-10 | 列表全量拉取（后端同限） | 信息 | 已确认 | — 范围外（待后端分页，Q-5） |
| P3 | AF-04 | scopes/resources 矩阵未消费 | 低 | 已确认 | ⏳ Phase 3 排期（T3.2） |
| P3 | AF-05 | 审计导出无全量选项 | 低 | 已确认 | ✅ 已完成（`e9d453d2`） |
| P3 | AF-06 | email-templates 无 e2e / 404 降级 | 低 | 已确认 | ⏳ Phase 3 排期（T3.4） |
| P3 | AF-07 | admin 无社交登录入口 | 低 | 待确认（Q-1） | — 待产品裁定（Q-1） |
| P3 | XC-01 | 发现文档未消费（端点硬编码） | 低 | 已确认 | ⏳ Phase 3 可选（T3.5） |

> 注（2026-11-26）：上述提交号位于分支 `feat/frontend-gap-phase12`（已 rebase 至 `origin/master` `763e7f1d`，未 push / 未开 PR）；另有收尾提交 `0c672355`（体积门重新定基线）与 `a54989c3`（两处 E2E 修复）。详细偏差与待裁定项见计划文档 §7。

---

## 7. 待确认问题清单

| # | 问题 | 需要谁裁定 | 关联 |
|---|---|---|---|
| Q-1 | admin 控制台是否要开放社交登录入口（社交绑定账号+admin 角色场景）？ | 产品 | AF-07 |
| Q-2 | 设备授权（RFC 8628）当前面向普通用户的 verification_uri 指向 admin 控制台且 approve 需 admin 角色（DeviceAuthController.cc:77-110，#146 有意为之）；"device 自助批准"已在 [ai-productization 计划二 Phase 1](../plans/ai-productization-roadmap/ai-agent-oauth-onboarding.md) 规划——本调研**不将其计为差距**，补齐时避免与本计划冲突 | 路线图 | — |
| Q-3 | AF-01 的实现口径：前端权限感知用 userinfo `roles` 数组够不够（admin 角色断言改为"能访问任意 /api/admin 资源"探测），还是要求 userinfo/新端点暴露 permissions 集合？涉及是否动后端契约 | 架构 | AF-01 |
| Q-4 | UF-06 的 UI 形态：自定义属性做成通用键值编辑器，还是跟随 claim-mappings 配置动态渲染表单（后者体验好但耦合 admin 配置）？ | 产品/架构 | UF-06 |
| Q-5 | `/api/me` 列表端点（authorized-apps/organizations/applications）是否需要后端补分页参数？当前前后端一致地无分页，量级上来前不阻塞 | 后端 | UF-10 |
| Q-6 | `require_email_verification` 的部署矩阵确认：仅 prod=true（config/config.prod.json:258），dev/docker 默认关闭——UF-05 的优先级按 prod 口径定为 P2，若 staging 也开启则维持，若 prod 计划关闭可降 P3 | 运维 | UF-05 |

---

## 附：本调研的证据锚点（复查入口）

- 后端基准：`apps/server/openapi.yaml`（版本 openapi.yaml:821）、`libs/common/src/error/ErrorCatalog.cc`、`libs/drogon/src/filters/AuthorizationFilter.cc`、`libs/drogon/src/authz/ResourceScopeRegistry.cc`、`apps/server/config.json:207-224`
- user 前端：`frontends/user/src/services/{http,authService,userService,socialLogin,errorAdapter}.ts`、`src/services/messages/en.ts`、`src/stores/auth.ts`、`src/router/index.ts`、`src/pages/account/{SecurityPage,ApplicationsPage,OrganizationsPage}.vue`、`src/pages/auth/LoginPage.vue`
- admin 前端：`frontends/admin/src/stores/auth.ts`、`src/router/index.ts`、`src/pages/users/{UsersPage,UserDetailPage}.vue`、`src/pages/tokens/TokensPage.vue`、`src/pages/logs/LogsPage.vue`、`src/pages/settings/SettingsPage.vue`、`src/pages/email/EmailTemplatesPage.vue`、`src/services/messages/en.ts`
- 关键单点证据：TokenManagementService.cc:69-83（tokens 过滤实现）、SessionController.cc:815-837（邮箱验证策略）、DeviceAuthController.cc:77-110（verification_uri 默认指向）、config/config.prod.json:258（prod 强制邮箱验证）
