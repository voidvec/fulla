import { describe, it, expect, vi, beforeEach } from 'vitest'

const { getMock, deleteMock } = vi.hoisted(() => ({
  getMock: vi.fn(),
  deleteMock: vi.fn(),
}))

vi.mock('../../src/services/http', () => ({
  default: {
    get: getMock,
    post: vi.fn(),
    put: vi.fn(),
    delete: deleteMock,
  },
}))

import { userService } from '../../src/services/userService'

describe('userService session governance', () => {
  beforeEach(() => {
    getMock.mockReset()
    deleteMock.mockReset()
  })

  it('fetches active sessions with credentials', async () => {
    const sample = [
      {
        session_id: 'sid-current',
        ip_address: '127.0.0.1',
        user_agent: 'Mozilla/5.0 Chrome/130',
        amr: 'pwd',
        auth_time: 1700000000,
        created_at: 1700000000,
        last_seen_at: 1700000100,
        expires_at: 1700003600,
        is_current: true,
      },
    ]
    getMock.mockResolvedValue({ data: { status: 'success', total: 1, sessions: sample } })

    const sessions = await userService.getSessions()
    expect(getMock).toHaveBeenCalledWith('/api/me/sessions', { withCredentials: true })
    expect(sessions).toEqual(sample)
  })

  it('returns empty array when sessions field is absent', async () => {
    getMock.mockResolvedValue({ data: {} })
    const sessions = await userService.getSessions()
    expect(sessions).toEqual([])
  })

  it('url-encodes sessionId when revoking a single session', async () => {
    deleteMock.mockResolvedValue({ data: { status: 'success' } })
    await userService.revokeSession('sid/a b')
    expect(deleteMock).toHaveBeenCalledWith('/api/me/sessions/sid%2Fa%20b', {
      withCredentials: true,
    })
  })

  it('revokes all or only other sessions according to excludeCurrent', async () => {
    deleteMock.mockResolvedValueOnce({ data: { status: 'success', revoked_count: 2 } })
    const allRes = await userService.revokeAllSessions(false)
    expect(deleteMock).toHaveBeenCalledWith('/api/me/sessions', { withCredentials: true })
    expect(allRes).toEqual({ revoked_count: 2 })

    deleteMock.mockResolvedValueOnce({ data: { status: 'success', revoked_count: 1 } })
    const othersRes = await userService.revokeAllSessions(true)
    expect(deleteMock).toHaveBeenCalledWith('/api/me/sessions?exclude_current=true', {
      withCredentials: true,
    })
    expect(othersRes).toEqual({ revoked_count: 1 })
  })
})
