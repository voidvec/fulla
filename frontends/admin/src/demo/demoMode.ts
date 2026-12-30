import axios, { AxiosError, type AxiosAdapter, type InternalAxiosRequestConfig } from 'axios'

const DEMO_STORAGE_KEY = 'fulla_admin_demo'
const DEMO_ACCESS_TOKEN = 'demo-access-token'

let originalAdapter: AxiosAdapter | typeof axios.defaults.adapter | null = null
let adapterInstalled = false

export function isDemoMode(): boolean {
  try {
    if (typeof window !== 'undefined') {
      const params = new URLSearchParams(window.location.search)
      if (params.get('demo') === '1') {
        sessionStorage.setItem(DEMO_STORAGE_KEY, '1')
        return true
      }
      if (params.get('demo') === '0') {
        sessionStorage.removeItem(DEMO_STORAGE_KEY)
        return false
      }
    }
    return sessionStorage.getItem(DEMO_STORAGE_KEY) === '1'
  } catch {
    return false
  }
}

export function getDemoUser() {
  return {
    sub: 'demo-admin-001',
    username: 'demo-admin',
    email: 'demo@fulla.dev',
    roles: ['admin'],
  }
}

export function getDemoAccessToken(): string {
  return DEMO_ACCESS_TOKEN
}

const NOW = new Date().toISOString()
const HOUR_AGO = new Date(Date.now() - 3600_000).toISOString()
const DAY_AGO = new Date(Date.now() - 86400_000).toISOString()
const WEEK_AGO = new Date(Date.now() - 7 * 86400_000).toISOString()

const SAMPLE_USERS = [
  {
    id: 'usr-demo-001',
    username: 'alice.chen',
    email: 'alice@acme.example',
    status: 'active',
    email_verified: true,
    mfa_enabled: true,
    locked: false,
    roles: ['admin'],
    created_at: WEEK_AGO,
    last_login_at: HOUR_AGO,
  },
  {
    id: 'usr-demo-002',
    username: 'bob.kumar',
    email: 'bob@acme.example',
    status: 'active',
    email_verified: true,
    mfa_enabled: false,
    locked: false,
    roles: ['developer'],
    created_at: WEEK_AGO,
    last_login_at: DAY_AGO,
  },
  {
    id: 'usr-demo-003',
    username: 'carol.smith',
    email: 'carol@acme.example',
    status: 'active',
    email_verified: false,
    mfa_enabled: false,
    locked: false,
    roles: ['user'],
    created_at: DAY_AGO,
    last_login_at: null,
  },
  {
    id: 'usr-demo-004',
    username: 'dave.ops',
    email: 'dave@acme.example',
    status: 'suspended',
    email_verified: true,
    mfa_enabled: true,
    locked: true,
    roles: ['auditor'],
    created_at: WEEK_AGO,
    last_login_at: DAY_AGO,
  },
]

const SAMPLE_CLIENTS = [
  {
    client_id: 'fulla-portal',
    name: 'Fulla User Portal',
    client_type: 'public',
    status: 'active',
    redirect_uris: 'https://app.fulla.dev/callback',
    allowed_grant_types: 'authorization_code,refresh_token',
    token_endpoint_auth_method: 'none',
    scopes: ['openid', 'profile', 'email', 'offline_access'],
    allowed_resources: ['https://api.acme.example'],
    offline_access_policy: 'allow',
    backchannel_logout_uri: '',
    logo_uri: '',
    created_at: WEEK_AGO,
  },
  {
    client_id: 'acme-web-spa',
    name: 'Acme Web Console',
    client_type: 'public',
    status: 'active',
    redirect_uris: 'https://console.acme.example/oauth/callback',
    allowed_grant_types: 'authorization_code,refresh_token',
    token_endpoint_auth_method: 'none',
    scopes: ['openid', 'profile', 'email'],
    allowed_resources: ['https://api.acme.example'],
    offline_access_policy: 'consent',
    backchannel_logout_uri: 'https://console.acme.example/api/backchannel-logout',
    logo_uri: '',
    created_at: DAY_AGO,
  },
  {
    client_id: 'billing-worker',
    name: 'Billing Sync Service (M2M)',
    client_type: 'confidential',
    status: 'active',
    redirect_uris: '',
    allowed_grant_types: 'client_credentials',
    token_endpoint_auth_method: 'client_secret_basic',
    scopes: ['users:read', 'audit:read'],
    allowed_resources: ['https://billing.acme.example'],
    offline_access_policy: 'deny',
    backchannel_logout_uri: '',
    logo_uri: '',
    created_at: WEEK_AGO,
  },
]

const SAMPLE_ORGS = [
  {
    id: 'org-demo-001',
    slug: 'acme-corp',
    name: 'Acme Corporation',
    status: 'active',
    member_count: 14,
    primary_color: '#2563eb',
    logo_uri: '',
    created_at: WEEK_AGO,
  },
  {
    id: 'org-demo-002',
    slug: 'northstar-labs',
    name: 'Northstar Labs',
    status: 'active',
    member_count: 6,
    primary_color: '#0f766e',
    logo_uri: '',
    created_at: DAY_AGO,
  },
]

const SAMPLE_ROLES = [
  { id: 'role-admin', name: 'admin', description: 'Full platform administrator', user_count: 2, is_system: true },
  { id: 'role-dev', name: 'developer', description: 'Application & OAuth2 client manager', user_count: 5, is_system: false },
  { id: 'role-auditor', name: 'auditor', description: 'Read-only security & audit viewer', user_count: 3, is_system: false },
  { id: 'role-user', name: 'user', description: 'Standard authenticated user', user_count: 128, is_system: true },
]

const SAMPLE_SCOPES = [
  { name: 'openid', description: 'OpenID Connect identity scope', is_system: true, resource: '' },
  { name: 'profile', description: 'Basic user profile claims', is_system: true, resource: '' },
  { name: 'email', description: 'User email and verification status', is_system: true, resource: '' },
  { name: 'offline_access', description: 'Issue rotating refresh tokens', is_system: true, resource: '' },
  { name: 'users:read', description: 'Read user directory entries', is_system: true, resource: 'users' },
  { name: 'users:write', description: 'Create and manage users', is_system: true, resource: 'users' },
  { name: 'clients:read', description: 'Read OAuth2 client configurations', is_system: true, resource: 'clients' },
  { name: 'audit:read', description: 'Query immutable audit log stream', is_system: true, resource: 'audit' },
]

const SAMPLE_TOKENS = [
  {
    id: 'tok-demo-001',
    jti: 'jti-9f8e7d6c5b4a',
    user_id: 'usr-demo-001',
    username: 'alice.chen',
    client_id: 'fulla-portal',
    scope: 'openid profile email',
    token_type: 'access_token',
    revoked: false,
    issued_at: HOUR_AGO,
    expires_at: new Date(Date.now() + 3600_000).toISOString(),
  },
  {
    id: 'tok-demo-002',
    jti: 'jti-1a2b3c4d5e6f',
    user_id: 'usr-demo-002',
    username: 'bob.kumar',
    client_id: 'acme-web-spa',
    scope: 'openid profile',
    token_type: 'refresh_token',
    revoked: false,
    issued_at: DAY_AGO,
    expires_at: new Date(Date.now() + 14 * 86400_000).toISOString(),
  },
]

const SAMPLE_LOGS = [
  {
    id: 'log-demo-001',
    timestamp: NOW,
    action: 'oauth2.token.issued',
    actor: 'alice.chen',
    actor_id: 'usr-demo-001',
    target: 'fulla-portal',
    outcome: 'success',
    ip_address: '203.0.113.42',
    details: { grant_type: 'authorization_code', pkce: 'S256' },
  },
  {
    id: 'log-demo-002',
    timestamp: HOUR_AGO,
    action: 'admin.client.updated',
    actor: 'alice.chen',
    actor_id: 'usr-demo-001',
    target: 'acme-web-spa',
    outcome: 'success',
    ip_address: '203.0.113.42',
    details: { field: 'backchannel_logout_uri' },
  },
  {
    id: 'log-demo-003',
    timestamp: DAY_AGO,
    action: 'auth.login.failed',
    actor: 'dave.ops',
    actor_id: 'usr-demo-004',
    target: 'fulla-portal',
    outcome: 'failure',
    ip_address: '198.51.100.19',
    details: { reason: 'invalid_credentials', lockout_count: 5 },
  },
]

const SAMPLE_INVITATIONS = [
  {
    id: 'inv-demo-001',
    code: 'FULLA-DEMO-PREVIEW',
    max_uses: 50,
    used_count: 12,
    revoked: false,
    note: 'Public launch preview batch',
    created_by: 'alice.chen',
    created_at: DAY_AGO,
    expires_at: new Date(Date.now() + 30 * 86400_000).toISOString(),
  },
]

const SAMPLE_WEBHOOKS = [
  {
    id: 'wh-demo-001',
    url: 'https://hooks.acme.example/fulla-events',
    events: ['user.created', 'user.mfa_enabled', 'token.revoked'],
    enabled: true,
    created_at: WEEK_AGO,
  },
]

const SAMPLE_EMAIL_TEMPLATES = [
  {
    template_key: 'email_verification',
    locale: 'en',
    subject: 'Verify your Fulla email address',
    body_html: '<p>Hello {{username}}, click <a href="{{verify_url}}">here</a> to verify your email.</p>',
    body_text: 'Hello {{username}}, visit {{verify_url}} to verify your email.',
    updated_at: WEEK_AGO,
  },
  {
    template_key: 'password_reset',
    locale: 'en',
    subject: 'Reset your Fulla password',
    body_html: '<p>Hello {{username}}, reset your password using <a href="{{reset_url}}">this link</a>.</p>',
    body_text: 'Hello {{username}}, reset your password at {{reset_url}}.',
    updated_at: WEEK_AGO,
  },
]

function normalizePath(url: string | undefined): string {
  if (!url) return ''
  try {
    const parsed = new URL(url, 'https://demo.local')
    return parsed.pathname
  } catch {
    return url.split('?')[0] || ''
  }
}

function buildDemoAuditExportBlob(format: string | undefined): Blob {
  if (format === 'jsonl') {
    const lines = SAMPLE_LOGS.map((entry) => JSON.stringify(entry)).join('\n') + '\n'
    return new Blob([lines], { type: 'application/x-ndjson' })
  }
  const header = 'id,timestamp,action,actor,target,outcome,ip_address'
  const rows = SAMPLE_LOGS.map((entry) =>
    [entry.id, entry.timestamp, entry.action, entry.actor, entry.target, entry.outcome, entry.ip_address].join(','),
  )
  return new Blob([[header, ...rows].join('\n') + '\n'], { type: 'text/csv;charset=utf-8' })
}

function resolveDemoGet(path: string, config?: InternalAxiosRequestConfig): unknown {
  if (path === '/health/ready') {
    return { status: 'ok', database: 'connected', redis: 'connected' }
  }
  if (path === '/api/admin/dashboard/stats') {
    return {
      total_users: 138,
      total_clients: SAMPLE_CLIENTS.length,
      active_tokens: 42,
      failures_today: 3,
      logs_today: 284,
    }
  }
  if (path === '/api/admin/users') {
    return { users: SAMPLE_USERS, total: SAMPLE_USERS.length, page: 1, per_page: 20, total_pages: 1 }
  }
  if (path.startsWith('/api/admin/users/')) {
    const id = path.slice('/api/admin/users/'.length).split('/')[0]
    return SAMPLE_USERS.find((u) => u.id === id) || SAMPLE_USERS[0]
  }
  if (path === '/api/admin/clients') {
    return { clients: SAMPLE_CLIENTS, total: SAMPLE_CLIENTS.length, page: 1, per_page: 20 }
  }
  if (path.startsWith('/api/admin/clients/')) {
    const id = path.slice('/api/admin/clients/'.length).split('/')[0]
    return SAMPLE_CLIENTS.find((c) => c.client_id === id) || SAMPLE_CLIENTS[0]
  }
  if (path === '/api/admin/organizations') {
    return { organizations: SAMPLE_ORGS, total: SAMPLE_ORGS.length }
  }
  if (path.startsWith('/api/admin/organizations/') && path.endsWith('/members')) {
    return {
      members: [
        { user_id: 'usr-demo-001', username: 'alice.chen', email: 'alice@acme.example', role: 'owner', joined_at: WEEK_AGO },
        { user_id: 'usr-demo-002', username: 'bob.kumar', email: 'bob@acme.example', role: 'member', joined_at: DAY_AGO },
      ],
    }
  }
  if (path.startsWith('/api/admin/organizations/')) {
    const slug = path.slice('/api/admin/organizations/'.length).split('/')[0]
    return SAMPLE_ORGS.find((o) => o.slug === slug) || SAMPLE_ORGS[0]
  }
  if (path === '/api/admin/roles') {
    return { roles: SAMPLE_ROLES }
  }
  if (path.startsWith('/api/admin/roles/') && path.endsWith('/permissions')) {
    return { permissions: ['users:read', 'users:write', 'clients:read', 'clients:write', 'audit:read'] }
  }
  if (path === '/api/admin/scopes') {
    return { scopes: SAMPLE_SCOPES }
  }
  if (path === '/api/admin/scopes/resources') {
    return { resources: ['users', 'clients', 'tokens', 'roles', 'audit', 'webhooks'] }
  }
  if (path === '/api/admin/claim-mappings') {
    return {
      mappings: [
        { id: 'cm-demo-001', scope: 'profile', claim_name: 'department', attribute_key: 'department', enabled: true },
      ],
    }
  }
  if (path === '/api/admin/upstream-providers') {
    return {
      providers: [
        {
          provider_key: 'github',
          display_name: 'GitHub',
          issuer: 'https://github.com',
          client_id: 'Iv1.demo0000000001',
          client_secret_set: true,
          scopes: 'read:user user:email',
          enabled: true,
        },
        {
          provider_key: 'google',
          display_name: 'Google Workspace',
          issuer: 'https://accounts.google.com',
          client_id: 'demo-google-client.apps.googleusercontent.com',
          client_secret_set: true,
          scopes: 'openid profile email',
          enabled: true,
        },
      ],
    }
  }
  if (path === '/api/admin/registration-invitations') {
    return { invitations: SAMPLE_INVITATIONS }
  }
  if (path === '/api/admin/delegation-policies') {
    return {
      policies: [
        {
          id: 1,
          actor_client_id: 'acme-web-spa',
          allowed_subject_audiences: ['https://api.acme.example'],
          allowed_target_resources: ['https://billing.acme.example'],
          allowed_scopes: ['users:read'],
          max_ttl_seconds: 300,
          delegation_mode: 'delegation',
          enabled: true,
          description: 'Allow Acme Web Console to exchange tokens for Billing Sync',
        },
      ],
    }
  }
  if (path === '/api/admin/tokens') {
    return { tokens: SAMPLE_TOKENS, total: SAMPLE_TOKENS.length, page: 1, per_page: 20 }
  }
  if (path === '/api/admin/logs/export') {
    const fmt = (config?.params as Record<string, string> | undefined)?.format
    return buildDemoAuditExportBlob(fmt)
  }
  if (path === '/api/admin/logs') {
    return { logs: SAMPLE_LOGS, total: SAMPLE_LOGS.length, page: 1, per_page: 20 }
  }
  if (path === '/api/admin/webhooks') {
    return { webhooks: SAMPLE_WEBHOOKS }
  }
  if (path === '/api/admin/email-templates') {
    return { templates: SAMPLE_EMAIL_TEMPLATES }
  }
  if (path === '/api/admin/oidc/keys') {
    return {
      keys: [
        { kid: 'fulla-rs256-2026-12', algorithm: 'RS256', use: 'sig', status: 'active', created_at: WEEK_AGO },
      ],
      issuer: 'https://auth.fulla.dev',
    }
  }
  if (path === '/oauth2/userinfo') {
    return getDemoUser()
  }
  return {}
}

export function createDemoAdapter(): AxiosAdapter {
  return async (config: InternalAxiosRequestConfig) => {
    const method = (config.method || 'get').toUpperCase()
    const path = normalizePath(config.url)

    if (method !== 'GET' && method !== 'HEAD') {
      const response = {
        data: {
          error: {
            code: 'AUTHZ_ACCESS_DENIED',
            message: 'Demo mode is read-only. Run `docker compose up` locally to test write operations.',
          },
        },
        status: 403,
        statusText: 'Forbidden',
        headers: {},
        config,
      }
      throw new AxiosError(
        'Demo mode is read-only',
        AxiosError.ERR_BAD_REQUEST,
        config,
        null,
        response,
      )
    }

    const data = resolveDemoGet(path, config)
    return {
      data,
      status: 200,
      statusText: 'OK',
      headers: { 'content-type': data instanceof Blob ? data.type : 'application/json' },
      config,
    }
  }
}

export function installDemoAdapterIfEnabled(): boolean {
  if (!isDemoMode()) return false
  if (!adapterInstalled) {
    originalAdapter = axios.defaults.adapter
    axios.defaults.adapter = createDemoAdapter()
    adapterInstalled = true
  }
  return true
}

export function exitDemoMode(): void {
  try {
    sessionStorage.removeItem(DEMO_STORAGE_KEY)
  } catch {
    // ignore storage errors
  }
  if (adapterInstalled) {
    axios.defaults.adapter = originalAdapter ?? undefined
    adapterInstalled = false
  }
  if (typeof window !== 'undefined') {
    const url = new URL(window.location.href)
    if (url.searchParams.has('demo')) {
      url.searchParams.delete('demo')
      window.history.replaceState({}, '', url.toString())
    }
  }
}
