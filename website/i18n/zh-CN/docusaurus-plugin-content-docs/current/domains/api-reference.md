# OAuth2 API 接口文档

> **完整 API 规范**: 手工维护的 OpenAPI 源文件为 [`apps/server/openapi.yaml`](https://github.com/voidvec/fulla/blob/master/apps/server/openapi.yaml)（**唯一契约源**，CI 通过 `openapi-spec-validator` + 治理门校验三层一致性与版本同步）；Swagger UI（`/docs/api`）在线浏览的是运行时由 Controller 代码生成的 `apps/server/docs/api/openapi.json`（派生产物）。

本服务提供基于 OAuth2.0 标准（RFC 6749）的认证授权服务。

## 端点分类概览 (Endpoint Categories)

| 分类 | 描述 | 前缀 |
|------|------|------|
| **Password Reset** | 密码重置请求与确认（基于邮件验证码） | `/api/password-reset` |
| **Email Verification** | 邮箱验证发送与确认 | `/api/email/verify` |
| **MFA (Multi-Factor Auth)** | TOTP 设置、验证、恢复码管理 | `/api/me/mfa`（登录补全为 `/oauth2/mfa/verify`） |
| **Admin API** | 用户管理、CSV 批量导入、注册邀请码、上游 IdP、Webhooks、客户端管理、审计日志（需 admin 角色） | `/api/admin` |
| **User Self-Service** | 用户个人资料更新、密码修改、活跃会话治理、MFA、Passkey、自助应用 | `/api/user`, `/api/me/sessions` |
| **OIDC Discovery & PAR** | OpenID Connect 发现端点、JWKS 与推送授权请求（RFC 9126） | `/.well-known/openid-configuration`, `/oauth2/jwks`, `/oauth2/par` |
| **联邦登录 (OIDC-in)** | 通用上游 OIDC 身份提供商与浏览器绑定社交登录 | `/api/auth/oidc/{provider}/login`, `/api/auth/providers` |
| **SCIM 2.0 目录供给** | RFC 7643/7644 用户与组自动供给（Bearer + `scim:read` / `scim:write`） | `/scim/v2/Users`, `/scim/v2/Groups` |

---

## 1. 授权端点 (Authorization Endpoint)

用于请求用户授权，获取 Authorization Code。

- **URL**: `/oauth2/authorize`
- **Method**: `GET`
- **Access**: 公开 (需登录)

### 请求参数 (Query Parameters)

| 参数名 | 必选 | 描述 | 示例 |
|---|---|---|---|
| `response_type` | 是 | 必须为 `code` | `code` |
| `client_id` | 是 | 客户端 ID | `fulla-portal` |
| `redirect_uri` | 是 | 回调地址 (需完全匹配) | `http://localhost:5173/callback` |
| `scope` | 否 | 申请的权限范围 | `openid profile` |
| `state` | 是（authorize） | 8–512 字节的不透明 CSRF 值 | `xyz12345` |
| `code_challenge` | 否 | PKCE code challenge（默认对所有客户端强制，`auth.require_pkce`） | `dBjftJeZ4CVK...` |
| `code_challenge_method` | 否 | 必须为 `S256`（`plain` 被拒绝；提供 challenge 时必填） | `S256` |
| `nonce` | 否 | OIDC nonce（防重放），openid scope 时回显到 id_token | `n-0S6_WzA2Mj` |
| `prompt` | 否 | OIDC 提示值，空格分隔：`none`/`login`/`consent`/`select_account`（§3.1.2.1）。`none` 禁止 UI；`login` 强制重认证；`consent` 强制同意页。`none` 与其他值并用 → 400 | `none` |
| `max_age` | 否 | 认证最大允許年齡（秒）。session auth_time 超齡 → 強制重认证 | `3600` |

### 响应

**成功响应**：
重定向至 `redirect_uri`，并附带 `code` 和 `state`。

`state` 是不透明值，发送时应作为单个 query/form 组件编码。登录、authorize、consent、错误和注销重定向在标准 query 解析一次后保留原值，包括 `&`、`=`、`+`、空格、`%`、`?` 和 `#`。不要再次解码：字面 `%26` 与 `&` 保持不同；回调原有 query 参数也会保留。authorize 保留既有的非空、8–512 字节限制；其他端点维持各自既有的可选 state 行为。

例如 `state=opaque+state%2B%26%3Dvalue%2526%3F%23` 表示 `opaque state+&=value%26?#`。默认 HTML 登录表单通过 HTML 属性转义和标准表单提交保留同一字段原值。

```http
HTTP/1.1 302 Found
Location: http://localhost:5173/callback?code=SplxlOBeZQQYbYS6WxSbIA&state=xyz12345
```

**错误响应**：
直接返回 JSON 错误或重定向带 error 参数。

```json
{
  "error": "invalid_client",
  "error_description": "Unknown client_id"
}
```

---

## 2. 令牌端点 (Token Endpoint)

用于使用 Authorization Code 换取 Access Token。

- **URL**: `/oauth2/token`
- **Method**: `POST`
- **Access**: 公开 (需 Client 认证)
- **Content-Type**: `application/x-www-form-urlencoded`

### 请求参数 (Form Data)

| 参数名 | 必选 | 描述 | 示例 |
|---|---|---|---|
| `grant_type` | 是 | 必须为 `authorization_code` | `authorization_code` |
| `code` | 是 | 上一步获取的 code | `SplxlOBeZQQYbYS6WxSbIA` |
| `redirect_uri` | 是 | 必须与获取 code 时一致 | `http://localhost:5173/callback` |
| `client_id` | 是 | 客户端 ID | `fulla-portal` |
| `client_secret` | 是 | 客户端密钥 (用于验证) | `portal-secret` |

### 响应

**成功 (200 OK)**:

```json
{
  "access_token": "2YotnFZFEjr1zCsicMWpAA",
  "token_type": "Bearer",
  "expires_in": 3600,
  "refresh_token": "tGzv3JOkF0XG5Qx2TlKWIA",
  "scope": "openid profile"
}
```

**响应头（F-019，RFC 6749 §5.1 / RFC 7009 §2.2.1）**：所有 token / introspect /
revoke 成功响应都带 `Cache-Control: no-store` 与 `Pragma: no-cache`，禁止中间
代理缓存含憑证的响应体。

*(注：`grant_type=refresh_token` 需先通过客户端认证（F-003/F-017，RFC 6749 §3.2.1/§6）：认证方式必须匹配客户端注册的 `token_endpoint_auth_method`——`client_secret_basic`（默认）仅接受 HTTP Basic（body 携带 `client_secret` 会被拒）；`client_secret_post` 仅接受表单字段；PUBLIC 客户端仅发 `client_id`（携带 secret 会被拒）。缺失或错误返回 401 `invalid_client`。refresh token 持久化仅 Postgres 后端支持；`storage_type="redis"` 已弃用，该模式下 refresh grant 返回 `unsupported_grant_type`（F-005）。)*

**失败 (400/401)**:

```json
{
  "error": "invalid_grant",
  "error_description": "Authorization code has expired"
}
```

**失败 (429 Too Many Requests)** — F-018 限流：`/oauth2/token`、
`/oauth2/introspect`、`/oauth2/revoke` 与 device_code 轮询共享一個进程内滑动窗口
限流器，按 `(client_ip, client_id)` 分桶。窗口内（默认 60s）**失败**計数達閾值
（默认 30，可經 `custom_config["auth"]["rate_limit"]` 配置 `max_failures` /
`window_seconds`）后，后续請求返回 429。仅計失败（认证/校验失败），成功清零。

```http
HTTP/1.1 429 Too Many Requests
Retry-After: 42
Content-Type: application/json

{
  "error": "invalid_request",
  "error_description": "Too many failed attempts; please retry later"
}
```

---

## 3. 用户信息端点 (UserInfo Endpoint)

用于验证 Access Token 并获取用户信息。

- **URL**: `/oauth2/userinfo`
- **Method**: `GET`
- **Access**: 受保护 (Bearer Token)

### 请求头 (Headers)

Authorization: `Bearer {access_token}`

### 响应

**成功 (200 OK)**:

```json
{
  "sub": "admin",
  "name": "admin",
  "email": "admin@example.com",
  "email_verified": true,
  "picture": "..."
}
```

**失败 (401 Unauthorized)**:

```json
{
  "error": "invalid_token"
}
```

**失败 (403 Forbidden)** — F-023：access token scope 不含 `openid`，或为 M2M
token（subject `client:*`）。响应附带
`WWW-Authenticate: Bearer error="insufficient_scope"`：

```json
{
  "error": "insufficient_scope",
  "error_description": "The access token does not have the openid scope required for userinfo"
}
```

### 3.w Introspection 与组织上下文

`POST /oauth2/introspect` 要求客户端认证，返回已保存的令牌状态，不是替 RP 重新
作当前授权决定。必须先检查 `active`，为 false 时忽略其他字段，即使服务器仍带有
元数据。不要缓存该 HTTP 响应（`Cache-Control: no-store`）。

当 `org_id` 存在时，它是授权请求或组织所属 `client_credentials` 应用签发令牌时
保存的组织绑定；introspection 不复核当前组织会员资格。移除成员或授权不会自动
撤销已签发 AT/RT，资源服务器必须另行实施当前组织授权。当前 Redis L2 token
payload 在缓存命中时可能省略这个绑定，缺少 `org_id` 不证明是个人上下文。到期与
缓存收敛仍是独立边界，见[令牌生命周期](token-lifecycle.md) §6–7。

### 3.x 路径→required-scope 映射（#43 资源-scope 模型）

`OAuth2AuthFilter` / `AuthorizationFilter` 在 access token 校验通过后，强制
路由的 required-scope（RFC 6750 §3.1）。要求按 `(path, method)` 在各 controller
的端点元数据上声明，启动时折叠进中央 `ResourceScopeRegistry`；两个 filter
在请求时查询该注册表。token scope 不足时返回 403，
响应附带 `WWW-Authenticate: Bearer realm="fulla", error="insufficient_scope",
scope="<required>"`，其中 `scope` 属性命名解锁该资源所需的 scope。

| 路径 | Required Scope | 备注 |
|---|---|---|
| `/oauth2/userinfo` | `openid` | 与 userinfo handler 内的 F-023 检查并存（defense-in-depth） |
| `/api/me`、`/api/me/*` | `profile` | 经 `OAuth2AuthFilter`（精确模板条目 + `/api/me` 前缀兜底；**不**被 `admin` 隐含） |
| `/api/admin/*` | 按路由的资源 scope（V023 家族：`users:read`/`users:write`、`clients:read`/`clients:write`、`tokens:read`/`tokens:write`、`roles:read`/`roles:write`、`audit:read`），精确匹配或经 `impliedBy` 由 `admin` 满足 | 经 `AuthorizationFilter`，**叠加在 RBAC 角色/权限门之上**（scope 门先跑，角色门后跑，两者都须通过） |

> 完整的资源-scope 授权模型（#43）**已上线**：路由级 required-scope、V023
> 资源-scope 家族、V043 权限目录（角色解析为其资源-scope 权限集，ADR-0014
> 委托式管理——见[配置指南 §15](../operate/configuration-guide.md)）。
> OIDC 标准 scope（`openid`/`profile`/`email`）永不被 `admin` 隐含——userinfo
> 请求始终需要真正携带 `openid` 的用户 token。完整
> `(path, method) → scopes` 矩阵可经
> `GET /api/admin/scopes/resources` 发现。Scope 匹配为空格分隔 token 的精确匹配
> （`fulla::drogon::utils::hasScope()`），避免 `openidprofile` 误过
> `openid`/`profile`。

### 3.y 客户端管理（无 RFC 7592 管理协议）

现有管理入口：

- **Admin API** `/api/admin/clients/*`：admin scope 与 admin role 双重门禁，管理所有客户端。
- **RFC 7591 动态注册** `POST /oauth2/register`（v1.4.0）：要求 Bearer token，以及随仓库发布的
  `AuthorizationFilter.rbac_rules` 所指定的角色（当前为 `admin`）。凭据缺失/无效返回
  401；已认证但不满足角色要求返回 403 `AUTHZ_INSUFFICIENT_PERMISSIONS`，使用应用
  ErrorEnvelope。注册只创建 client，不创建 owner 行；后续通过 admin API 管理，不能
  与自助应用注册混同。
- **自助应用** `POST /api/me/applications`（v1.4.0 开放平台）：Bearer token，受 `max_apps_per_user` 配额与
  `creation_rate_limit_per_day` 限制；创建者可在门户“我的应用”管理凭据、状态和删除。
- **组织所属应用**：由组织 owner/admin 管理，其组织授权可单独撤销，见
  [多租户](multi-tenancy.md) §3。

尚未实现 RFC 7592 `registration_access_token` 管理协议，即使用 registration token
访问 `/register/{client_id}` GET/PUT/DELETE；应用通过门户或 admin API 管理。

### 3.z nonce 重放防护（F-026：客户端责任）

OIDC Core §15.5.2 规定 nonce 重放检查为**客户端 MUST**：服务端在 id_token 中
**回显**（echo）客户端提交的 nonce，但**不**为其存储或做服务端重放检查。客户端
必须（1）为每次认证请求生成唯一的 nonce，（2）在收到 id_token 后比对回显值与
本地 nonce，并（3）拒绝重复或缺失 nonce 的 id_token。本服务遵循此分工，不
提供服务端 nonce 重放防护。

---

## 3.1 RP-Initiated Logout 端点 (End Session Endpoint)

OIDC RP-Initiated Logout 1.0 §2 — 終止用户的 server-side session，并（可選）重
定向到客户端注册的 `post_logout_redirect_uri`。

- **URL**: `/oauth2/end_session`
- **Method**: `GET`（鏈接式）或 `POST`（表單式）
- **Access**: 公开（不需 Bearer token）

### 請求參数 (Query/Form)

| 參数名 | 必選 | 描述 |
|---|---|---|
| `id_token_hint` | 否* | 此前签发的 id_token，其 `aud` 声明标识客户端用于校验 `post_logout_redirect_uri`（签名强制校验：RS256 + kid 匹配 + iss/exp/sub 策略；验签失败返回 400 AUTH_INVALID_ID_TOKEN_HINT，错误码 4006）。*提供 `post_logout_redirect_uri` 时必需 |
| `post_logout_redirect_uri` | 否 | 登出后重定向 URI，須为 `id_token_hint` 客户端注册的 redirect_uri，否則 400 |
| `state` | 否 | 不透明值，原样回顯到重定向 URI |

### 响应

- **200 OK**：未提供 `post_logout_redirect_uri` 时，返回 `{ "message": "Logged out successfully" }`，session 已清除。
- **302 Found**：提供并校验通过的 `post_logout_redirect_uri`（附 `state`）。
- **400 Bad Request**：`post_logout_redirect_uri` 未注册 / 缺 `id_token_hint` 无法标识客户端 / `id_token_hint` 验签失败（过期、issuer 不符、签名无效，错误码 4006）。

---

## 4. 辅助接口 (Helper Endpoints)

### 登录提交 (Internal)

- **URL**: `/oauth2/login`
- **Method**: `POST`
- **Desc**: 内部使用的表单提交接口，用于 Session 登录并重定向。

### WeChat 登录 (Optional)

- **URL**: `/api/wechat/login`
- **Method**: `POST`
- **Desc**: 处理微信小程序/扫码登录（演示用途）。

### Google 登录回调 (Optional)

- **URL**: `/api/google/login`
- **Method**: `POST`
- **Desc**: 接收前端传来的 Google Authorization Code，服务端向 Google 换取 Access Token 并调用 UserInfo API，返回过滤后的用户信息（`sub`, `name`, `email`, `picture`）。
- **请求参数**:
  - `code` (required): Google 返回的授权码
- **成功 (200 OK)**:
  ```json
  {"sub": "1234567890", "name": "John Doe", "email": "john@gmail.com", "picture": "..."}
  ```
- **失败 (400/502)**: code 无效或 Google API 不可达。

### 用户注册

- **URL**: `/api/register`
- **Method**: `POST`
- **Content-Type**: `application/x-www-form-urlencoded`
- **限流**: 每IP每分钟最多 5 次，全局每分钟 5000 次（Hodor 插件）

#### 请求参数 (Form Data)

| 参数名 | 必选 | 描述 |
|---|---|---|
| `username` | 是 | 用户名 |
| `password` | 是 | 密码（明文，服务端 SHA256+Salt 存储）|
| `email` | 否 | 邮件地址 |

#### 响应

- **成功 (200 OK)**: `User Registered`
- **失败 (400 Bad Request)**: 缺少用户名或密码
- **失败 (500 Internal Server Error)**: 用户名已存在等

### 管理员 Dashboard (RBAC Protected)

- **URL**: `/api/admin/dashboard`
- **Method**: `GET`
- **Access**: 受保护，需 `admin` 角色（Header: `Authorization: Bearer <token>`）

#### 响应

- **成功 (200 OK)**:
  ```json
  {"message": "Welcome to Admin Dashboard", "status": "success"}
  ```
- **失败 (401)**: Token 无效或缺失
- **失败 (403)**: 用户已登录但不具备 `admin` 角色

### 平台与企业能力端点（v1.7.0）

完整请求/响应 Schema 见 `apps/server/openapi.yaml`。P2 / v1.7.0 周期新增核心端点汇总如下：

| 能力域 | 端点 | 鉴权 / Scope | 参考文档 |
|---|---|---|---|
| **上游 OIDC 联邦** | `GET/POST /api/admin/upstream-providers`、`GET/PUT/DELETE /api/admin/upstream-providers/{providerKey}`、`GET /api/auth/providers`、`GET /api/auth/oidc/{provider}/login` | 管理员（`admin`）/ 公开登录 | [社交与上游登录](social-login.md) |
| **审计 Webhooks** | `GET/POST /api/admin/webhooks`、`GET/PUT/DELETE /api/admin/webhooks/{webhookId}`、`POST /api/admin/webhooks/{webhookId}/rotate-secret` | `webhooks:read` / `webhooks:write` | [Webhooks](webhooks.md) |
| **活跃会话治理** | `GET /api/me/sessions`、`DELETE /api/me/sessions/{sessionId}`、`DELETE /api/me/sessions` | 已登录用户 | [会话管理](session-management.md) |
| **身份运维** | `POST /api/admin/users/import`（CSV 批量导入）、`GET/POST /api/admin/registration-invitations`、`DELETE /api/admin/registration-invitations/{id}`、`GET /api/register/info` | `users:write`（管理员）/ 公开状态 | [配置指南](../operate/configuration-guide.md) |
| **PAR 与 `private_key_jwt`** | `POST /oauth2/par`（RFC 9126）、`POST /oauth2/token` 支持 `client_assertion_type=urn:ietf:params:oauth:client-assertion-type:jwt-bearer`（RFC 7523） | 客户端认证 | [OIDC 指南](oidc-guide.md) |
| **SCIM 2.0** | `GET /scim/v2/ServiceProviderConfig`、`/ResourceTypes`、`/Schemas`；`GET/POST/PUT/PATCH/DELETE /scim/v2/Users[/{id}]` 与 `/scim/v2/Groups[/{id}]` | 公开发现；Bearer `scim:read` / `scim:write` | [SCIM 2.0 目录供给](scim.md) |
| **令牌交换策略（v1.8+）** | `GET/POST /api/admin/delegation-policies`、`GET/PUT/DELETE /api/admin/delegation-policies/{id}` | `clients:read` / `clients:write` | [OIDC 指南](oidc-guide.md) |
| **GDPR 导出与开放平台（v1.8+）** | `GET /api/me/export`（GDPR Art. 20）、`GET /api/me/applications/scopes`、`POST /oauth2/userinfo`、`GET /api/admin/logs/export?format=jsonl` | 已登录用户 / `audit:read` | [可观测性](../operate/observability.md) |

---

## 5. 通用错误码

> **单一权威来源（single source of truth）**：本章节 5.1 与 5.2 的表格由后端 `ErrorCatalog`（`libs/common/include/fulla/common/error/ErrorCatalog.h`）的 `allEntries()` / `allOAuthEntries()` 生成并由自动化测试校验，请勿手工修改表格行。
> 任一不一致（缺失/多余条目、HTTP 状态码或 Error_Category 不匹配）都会导致校验测试失败：`fulla-tests -r ErrorCatalogDoc`。

### 5.1 应用错误码 (Application Error Codes)

业务端点（Application_Endpoint）返回统一的 Error Envelope，其 `error.code` 取值属于下表登记的 Error_Code 集合；`numeric_code` 与 `category` 同样取自下表，HTTP 状态码按 Error_Category（NETWORK 类按 numeric_code 区分 502/504）一致映射。少数面向资源语义的 VALIDATION 码通过条目级显式覆盖保留迁移前的 HTTP 状态码（方案 A / 需求 11.4）：`VALIDATION_RESOURCE_NOT_FOUND` → 404，资源已存在/冲突类（`VALIDATION_RESOURCE_CONFLICT`、`VALIDATION_USERNAME_TAKEN`、`VALIDATION_EMAIL_TAKEN`、`VALIDATION_CREDENTIAL_ALREADY_REGISTERED`）→ 409，`VALIDATION_RATE_LIMITED` → 429；其余 VALIDATION 码仍为 400。

| Error_Code | numeric_code | Error_Category | HTTP Status | 默认信息 (Client_Safe_Message) |
|---|---|---|---|---|
| `NET_CONNECTION_FAILED` | 1001 | NETWORK | 502 | 上游连接失败 |
| `NET_TIMEOUT` | 1002 | NETWORK | 504 | 请求超时 |
| `DB_CONNECTION_ERROR` | 2001 | DATABASE | 500 | 服务暂时不可用 |
| `DB_QUERY_ERROR` | 2002 | DATABASE | 500 | 服务暂时不可用 |
| `DB_CONSTRAINT_VIOLATION` | 2003 | DATABASE | 500 | 数据冲突 |
| `VALIDATION_INVALID_INPUT` | 3001 | VALIDATION | 400 | 输入参数有误 |
| `VALIDATION_MISSING_REQUIRED_FIELD` | 3002 | VALIDATION | 400 | 缺少必填字段 |
| `VALIDATION_FORMAT_ERROR` | 3003 | VALIDATION | 400 | 格式不正确 |
| `VALIDATION_PASSWORD_TOO_SHORT` | 3014 | VALIDATION | 400 | 密码长度不足 |
| `VALIDATION_RESOURCE_NOT_FOUND` | 3004 | VALIDATION | 404 | 资源不存在 |
| `VALIDATION_RESOURCE_CONFLICT` | 3005 | VALIDATION | 409 | 资源已存在或冲突 |
| `VALIDATION_USERNAME_TAKEN` | 3006 | VALIDATION | 409 | 该用户名已被注册 |
| `VALIDATION_EMAIL_TAKEN` | 3007 | VALIDATION | 409 | 该邮箱已被注册 |
| `VALIDATION_CREDENTIAL_ALREADY_REGISTERED` | 3008 | VALIDATION | 409 | 该安全密钥已注册，无需重复添加 |
| `WEBAUTHN_INVALID_ATTESTATION` | 3015 | VALIDATION | 400 | 注册声明无法通过验证 |
| `WEBAUTHN_CHALLENGE_MISMATCH` | 3016 | VALIDATION | 400 | 注册挑战校验失败 |
| `VALIDATION_RESET_TOKEN_INVALID` | 3009 | VALIDATION | 400 | 重置链接已失效，请重新申请 |
| `VALIDATION_VERIFICATION_TOKEN_INVALID` | 3010 | VALIDATION | 400 | 验证链接已失效，请重新发送邮件 |
| `VALIDATION_DEVICE_CODE_INVALID` | 3011 | VALIDATION | 400 | 设备码无效、已过期或已被处理 |
| `VALIDATION_RATE_LIMITED` | 3012 | VALIDATION | 429 | 请求过于频繁，请稍后重试 |
| `VALIDATION_REDIRECT_URI_NOT_REGISTERED` | 3013 | VALIDATION | 400 | 登出重定向地址未注册 |
| `EMAIL_TEMPLATE_NOT_FOUND` | 3017 | VALIDATION | 404 | 邮件模板不存在 |
| `EMAIL_TEMPLATE_CONTENT_REJECTED` | 3018 | VALIDATION | 400 | 邮件模板内容被拒绝 |
| `EMAIL_TEST_RECIPIENT_DENIED` | 3019 | VALIDATION | 403 | 测试收件人不在白名单 |
| `EMAIL_TEST_QUOTA_EXCEEDED` | 3020 | VALIDATION | 429 | 测试发送配额已用尽 |
| `AUDIT_EXPORT_WINDOW_REQUIRED` | 3021 | VALIDATION | 400 | 导出必须限定时间窗 |
| `AUDIT_EXPORT_TOO_LARGE` | 3022 | VALIDATION | 400 | 导出行数超过上限 |
| `CLAIM_MAPPING_RESERVED_CLAIM` | 3023 | VALIDATION | 400 | claim 名为保留字 |
| `CLAIM_MAPPING_INVALID_SOURCE` | 3024 | VALIDATION | 400 | 映射源路径不在白名单 |
| `CLAIM_MAPPING_FORBIDDEN_SCOPE` | 3025 | VALIDATION | 400 | 触发 scope 不允许 |
| `CUSTOM_ATTRIBUTES_INVALID` | 3026 | VALIDATION | 400 | 自定义属性不合法 |
| `VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED` | 3027 | VALIDATION | 400 | 回调地址未注册，请检查客户端 redirect_uri 配置 |
| `VALIDATION_INVITE_CODE_REQUIRED` | 3028 | VALIDATION | 400 | 此部署已启用邀请制注册，需要邀请码 |
| `VALIDATION_INVITE_CODE_INVALID` | 3029 | VALIDATION | 400 | 邀请码无效或无法使用 |
| `WEBAUTHN_NOT_CONFIGURED` | 3030 | VALIDATION | 400 | 通行密钥在此部署上未启用（服务器未配置 WebAuthn 域） |
| `AUTH_INVALID_CREDENTIALS` | 4001 | AUTHENTICATION | 401 | 用户名或密码错误 |
| `AUTH_TOKEN_EXPIRED` | 4002 | AUTHENTICATION | 401 | 登录已过期 |
| `AUTH_TOKEN_INVALID` | 4003 | AUTHENTICATION | 401 | 登录凭证无效 |
| `AUTH_SESSION_REQUIRED` | 4007 | AUTHENTICATION | 401 | 需要先登录 |
| `AUTH_MFA_CODE_INVALID` | 4004 | AUTHENTICATION | 401 | 验证码不正确 |
| `AUTH_MFA_NOT_CONFIGURED` | 4005 | AUTHENTICATION | 401 | 尚未设置双重验证，请先完成设置 |
| `AUTH_INVALID_ID_TOKEN_HINT` | 4006 | AUTHENTICATION | 400 | 登录令牌提示无效 |
| `AUTH_MFA_REQUIRED` | 4008 | AUTHENTICATION | 401 | 需要完成 MFA 验证 |
| `AUTH_PASSWORD_CHANGE_REQUIRED` | 4009 | AUTHENTICATION | 403 | 必须先修改密码 |
| `AUTHZ_ACCESS_DENIED` | 5001 | AUTHORIZATION | 403 | 没有访问权限 |
| `AUTHZ_INSUFFICIENT_PERMISSIONS` | 5002 | AUTHORIZATION | 403 | 权限不足 |
| `AUTH_SOCIAL_ACCOUNT_NOT_LINKED` | 5003 | AUTHORIZATION | 403 | 该第三方账号尚未绑定本地账户 |
| `INTERNAL_ERROR` | 6001 | INTERNAL | 500 | 服务器内部错误 |

### 5.2 OAuth2 协议错误码 (RFC 6749 §5.2 / RFC 7009 / RFC 8628)

OAuth2 协议端点（OAuth2_Protocol_Endpoint）保持 RFC 6749 §5.2 错误体结构 `{ "error", "error_description", "error_uri" }`，其 `error` 取值与 HTTP 状态码取自下表。

| error | HTTP Status | 默认 error_description |
|---|---|---|
| `invalid_request` | 400 | 请求参数缺失或无效 |
| `invalid_client` | 401 | 客户端认证失败 |
| `invalid_grant` | 400 | 授权许可无效或已过期 |
| `unauthorized_client` | 400 | 客户端无权使用该授权类型 |
| `unsupported_grant_type` | 400 | 不支持的授权类型 |
| `invalid_scope` | 400 | 请求的 scope 无效 |
| `server_error` | 500 | 服务器内部错误 |
| `temporarily_unavailable` | 503 | 服务暂时不可用 |
| `access_denied` | 403 | 授权请求被拒绝（用户无权或拒绝授权） |
| `unsupported_token_type` | 400 | 不支持的令牌类型 |
| `authorization_pending` | 400 | 授权尚未完成，请稍后重试 |
| `slow_down` | 400 | 轮询过于频繁，请降低频率 |
| `expired_token` | 400 | 设备码已过期，请重新发起授权 |

### 5.3 HTTP 状态码速查

| HTTP Status | 描述 | 原因示例 |
|---|---|---|
| `200` | OK | 请求成功 |
| `302` | Found | 重定向 (如 OAuth2 授权跳转) |
| `400` | Bad Request | 参数错误, `invalid_grant`, `unauthorized_client` |
| `401` | Unauthorized | Token 无效或过期, `invalid_client` |
| `403` | Forbidden | **RBAC 拦截**: 用户已登录但缺少所需角色, `access_denied` |
| `429` | Too Many Requests | 触发限流 (Rate Limiting) |
| `500` | Internal Server Error | 服务器内部错误 |

---

## 6. API 契约维护流程（OpenAPI 治理）

HTTP API 契约的**单一事实源是 [`apps/server/openapi.yaml`](https://github.com/voidvec/fulla/blob/master/apps/server/openapi.yaml)**；本篇是它的导读与补全（含错误码表等 yaml 未承载的内容）。

### 6.1 变更流程

1. 修改端点行为时，同步修改 `apps/server/openapi.yaml`（新端点 / 参数 / 响应）。
2. Controller 内经 `OpenApiGenerator::addEndpoint()` 登记的元数据保持一致（`fulla-tests -r OpenApiGenerator` 校验登记完整性）。
3. Swagger UI（`http://localhost:5555/docs/api/`）由服务器托管，用于人工核对。

### 6.2 破坏性变更门（CI）

`OpenAPI Governance` workflow 在 PR 上运行 **oasdiff breaking** 门：对比 PR 与 master 的 `openapi.yaml`，任何破坏性变更（删路径、收紧请求体、收窄响应等）都会使 CI 失败，除非：

- 变更伴随主版本号升级；或
- 在 `tools/openapi-governance/oasdiff-breaking-ignore.md` 中显式豁免并写明理由。

本地可复现同一命令（见 `.github/workflows/openapi-governance.yml` 头部注释）。

### 6.3 质量标准

*   **必需字段**：`path`, `method`, `summary`, `description`, `tags`, `responses`, `requiresAuth`。
*   **推荐做法**：为每个响应码提供 `responseExamples`，并详细定义参数的 `type` 和 `location`。

### 6.4 故障排查

*   **Swagger UI 无法访问**：检查静态资源是否随服务器分发，确认静态文件服务已启用。
*   **登记校验失败**：运行 `fulla-tests -r OpenApiGenerator` 单元测试，查看具体的注册错误。
*   **治理门误报**：核对 `oasdiff breaking` 输出与豁免清单条目是否对应同一 path/operation。


## 浏览器绑定社交登录

`GET /api/auth/providers` 只返回 provider 名称与已弃用的空 authorize_url。
POST `/api/auth/providers/{provider}/authorize` 先初始化绑定 Cookie（204），
携带 Cookie 重试一次签发 600 秒一次性交易（200）。
POST `/api/{github,google,wechat}/login` 必须在 JSON/表单正文提交 code/state，
并携带准确允许的 Origin 和同一 Cookie；禁止查询参数凭据。
错误码与升级边界见[社交登录指南](social-login.md)。
