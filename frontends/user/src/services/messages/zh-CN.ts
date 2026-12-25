/**
 * Simplified-Chinese (zh-CN) error message resources — PLACEHOLDER / SEED.
 *
 * Task 9.3 owns this file and will complete + verify FULL coverage of every
 * backend Error_Code and every OAuth2 protocol code, plus add any other
 * locales. This seed contains the reserved fallback keys plus the catalog
 * entries already defined in design.md so that `errorAdapter.ts` compiles and
 * is functional in the meantime.
 *
 * Invariants task 9.3 must preserve (Requirements 9.1, 9.4):
 *   - reserved keys `__unknown__` and `__network__` are present and non-empty
 *   - every entry is a non-empty string with no unreplaced placeholders
 *   - no Internal_Detail (SQL/paths/stack traces) beyond Request_ID
 */
export const zhCN: Record<string, string> = {
  // --- Reserved fallback keys (required by errorAdapter) ---
  __unknown__: '发生未知错误，请稍后重试',
  __network__: '网络连接失败，请检查网络后重试',
  __client__: '请求未能发出（客户端错误），详情请查看浏览器控制台',

  // --- Backend Error_Code catalog (design.md initial entries) ---
  NET_CONNECTION_FAILED: '上游连接失败',
  NET_TIMEOUT: '请求超时',
  DB_CONNECTION_ERROR: '服务暂时不可用',
  DB_QUERY_ERROR: '服务暂时不可用',
  DB_CONSTRAINT_VIOLATION: '数据冲突',
  VALIDATION_INVALID_INPUT: '输入参数有误',
  VALIDATION_MISSING_REQUIRED_FIELD: '缺少必填字段',
  VALIDATION_FORMAT_ERROR: '格式不正确',
  VALIDATION_PASSWORD_TOO_SHORT: '密码长度不足',

  VALIDATION_RESOURCE_NOT_FOUND: '资源不存在',
  VALIDATION_RESOURCE_CONFLICT: '资源已存在或冲突',
  AUTH_INVALID_CREDENTIALS: '用户名或密码错误',
  AUTH_TOKEN_EXPIRED: '登录已过期',
  AUTH_TOKEN_INVALID: '登录凭证无效',
  AUTH_SESSION_REQUIRED: '需要先登录',
  AUTHZ_ACCESS_DENIED: '没有访问权限',
  AUTHZ_INSUFFICIENT_PERMISSIONS: '权限不足',
  INTERNAL_ERROR: '服务器内部错误',

  // --- auth-flow-error-code-gaps: 9 new backend Error_Codes ---
  // Wording is kept character-for-character identical to frontends/admin's
  // zh-CN.ts (Requirement 9.3) and must equal the catalog's default
  // Client_Safe_Message (Requirement 9.4).
  VALIDATION_USERNAME_TAKEN: '该用户名已被注册',
  VALIDATION_EMAIL_TAKEN: '该邮箱已被注册',
  VALIDATION_CREDENTIAL_ALREADY_REGISTERED: '该安全密钥已注册，无需重复添加',
  VALIDATION_RESET_TOKEN_INVALID: '重置链接已失效，请重新申请',
  VALIDATION_VERIFICATION_TOKEN_INVALID: '验证链接已失效，请重新发送邮件',
  VALIDATION_DEVICE_CODE_INVALID: '设备码无效、已过期或已被处理',
  VALIDATION_RATE_LIMITED: '请求过于频繁，请稍后重试',
  VALIDATION_REDIRECT_URI_NOT_REGISTERED: '登出重定向地址未注册',
  VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED: '回调地址未注册，请检查客户端 redirect_uri 配置',
  // --- P2-5c: invite-only registration ---
  VALIDATION_INVITE_CODE_REQUIRED: '此部署已启用邀请制注册，注册需要邀请码',
  VALIDATION_INVITE_CODE_INVALID: '邀请码无效或无法使用',
  AUTH_MFA_CODE_INVALID: '验证码不正确',
  AUTH_MFA_NOT_CONFIGURED: '尚未设置双重验证，请先完成设置',

  // --- 用户可达但此前没有文案的码（UF-08）---
  AUTH_SOCIAL_ACCOUNT_NOT_LINKED: '该第三方账号尚未绑定本地账户，请先在安全设置中绑定后重试',
  WEBAUTHN_INVALID_ATTESTATION: '该安全密钥使用的格式或算法不受支持，请换一个设备或安全密钥重试',
  WEBAUTHN_CHALLENGE_MISMATCH: '安全密钥注册校验失败，请重新开始注册',
  WEBAUTHN_NOT_CONFIGURED: '通行密钥在此部署上未启用（服务器未配置 WebAuthn 域），请联系管理员',

  // --- OAuth2 / RFC 6749 protocol error codes ---
  invalid_request: '请求参数缺失或无效',
  invalid_client: '客户端认证失败',
  invalid_grant: '授权许可无效或已过期',
  unauthorized_client: '客户端无权使用该授权类型',
  unsupported_grant_type: '不支持的授权类型',
  invalid_scope: '请求的 scope 无效',
  invalid_target: '请求的 resource 目标无效',
  server_error: '服务器内部错误',
  temporarily_unavailable: '服务暂时不可用',
  access_denied: '授权请求被拒绝',

  // --- RFC 7009 (token revocation) §2.2.1 ---
  unsupported_token_type: '不支持的令牌类型',

  // --- RFC 8628 (device authorization grant) §3.5 polling error codes ---
  authorization_pending: '授权尚未完成，请稍后重试',
  slow_down: '轮询过于频繁，请降低频率',
  expired_token: '设备码已过期，请重新发起授权',

  // --- RFC 6750 (Bearer Token Usage) §3.1 WWW-Authenticate error codes ---
  invalid_token: '提供的访问令牌无效或已过期',
  insufficient_scope: '权限不足，缺少所需的 scope',

  // --- OIDC Core 1.0 §3.1.2.6 authorization-error codes ---
  login_required: '需要重新登录以完成授权',
  consent_required: '需要用户同意才能完成授权',
  interaction_required: '需要用户交互才能完成授权',
}
