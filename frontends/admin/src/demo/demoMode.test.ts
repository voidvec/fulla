import { describe, it, expect, beforeEach, afterEach, vi } from 'vitest'
import axios from 'axios'
import {
  isDemoMode,
  installDemoAdapterIfEnabled,
  exitDemoMode,
  getDemoUser,
} from './demoMode'

function createMemoryStorage() {
  const store = new Map<string, string>()
  return {
    getItem: (key: string) => store.get(key) ?? null,
    setItem: (key: string, value: string) => { store.set(key, String(value)) },
    removeItem: (key: string) => { store.delete(key) },
    clear: () => { store.clear() },
  }
}

function stubBrowser(urlStr: string) {
  let currentUrl = new URL(urlStr)
  const storage = createMemoryStorage()
  vi.stubGlobal('sessionStorage', storage)
  vi.stubGlobal('window', {
    get location() {
      return {
        get href() { return currentUrl.toString() },
        get search() { return currentUrl.search },
      }
    },
    history: {
      replaceState: (_state: unknown, _title: string, nextUrl: string) => {
        currentUrl = new URL(nextUrl, currentUrl)
      },
    },
  })
  return { storage, getUrl: () => currentUrl }
}

describe('admin demoMode', () => {
  beforeEach(() => {
    stubBrowser('https://admin.fulla.dev/admin/')
    exitDemoMode()
  })

  afterEach(() => {
    exitDemoMode()
    vi.unstubAllGlobals()
  })

  it('activates via ?demo=1 query param and persists in sessionStorage', () => {
    expect(isDemoMode()).toBe(false)
    const { storage } = stubBrowser('https://admin.fulla.dev/admin/?demo=1')
    expect(isDemoMode()).toBe(true)
    expect(storage.getItem('fulla_admin_demo')).toBe('1')
    expect(getDemoUser().roles).toContain('admin')
  })

  it('serves mock GET responses and blocks mutating requests when installed', async () => {
    stubBrowser('https://admin.fulla.dev/admin/?demo=1')
    expect(installDemoAdapterIfEnabled()).toBe(true)

    const stats = await axios.get('/api/admin/dashboard/stats')
    expect(stats.status).toBe(200)
    expect(stats.data.total_users).toBeGreaterThan(0)

    const health = await axios.get('/health/ready')
    expect(health.data.status).toBe('ok')

    const users = await axios.get('/api/admin/users')
    expect(Array.isArray(users.data.users)).toBe(true)
    expect(users.data.users.length).toBeGreaterThan(0)

    await expect(axios.post('/api/admin/users', { username: 'test' })).rejects.toMatchObject({
      response: { status: 403 },
    })
  })

  it('matches field shapes expected by detail, provider, template, delegation, and export views', async () => {
    stubBrowser('https://admin.fulla.dev/admin/?demo=1')
    installDemoAdapterIfEnabled()

    const client = await axios.get('/api/admin/clients/fulla-portal')
    expect(typeof client.data.redirect_uris).toBe('string')
    expect(typeof client.data.allowed_grant_types).toBe('string')

    const providers = await axios.get('/api/admin/upstream-providers')
    expect(providers.data.providers[0].provider_key).toBe('github')

    const templates = await axios.get('/api/admin/email-templates')
    expect(templates.data.templates[0].template_key).toBe('email_verification')
    expect(templates.data.templates[0].locale).toBe('en')

    const policies = await axios.get('/api/admin/delegation-policies')
    expect(policies.data.policies[0].actor_client_id).toBe('acme-web-spa')
    expect(Array.isArray(policies.data.policies[0].allowed_target_resources)).toBe(true)
    expect(policies.data.policies[0].max_ttl_seconds).toBeGreaterThan(0)

    const exported = await axios.get('/api/admin/logs/export', {
      params: { format: 'csv' },
      responseType: 'blob',
    })
    expect(exported.data).toBeInstanceOf(Blob)
    expect(await (exported.data as Blob).text()).toContain('oauth2.token.issued')
  })

  it('clears state and restores adapter on exitDemoMode()', () => {
    const { getUrl } = stubBrowser('https://admin.fulla.dev/admin/?demo=1')
    installDemoAdapterIfEnabled()
    exitDemoMode()
    expect(isDemoMode()).toBe(false)
    expect(getUrl().search).toBe('')
  })
})
