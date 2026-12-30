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

  it('clears state and restores adapter on exitDemoMode()', () => {
    const { getUrl } = stubBrowser('https://admin.fulla.dev/admin/?demo=1')
    installDemoAdapterIfEnabled()
    exitDemoMode()
    expect(isDemoMode()).toBe(false)
    expect(getUrl().search).toBe('')
  })
})
