import http from './http'
import type { User, UserProfile, AuthorizedApp, SocialLink, UserSession } from '../types'

export const userService = {
  async getUserInfo(): Promise<User> {
    const resp = await http.get<User>('/oauth2/userinfo')
    return resp.data
  },

  async getProfile(): Promise<UserProfile> {
    const resp = await http.get<UserProfile>('/api/me')
    return resp.data
  },

  async changePassword(oldPassword: string, newPassword: string): Promise<void> {
    await http.put('/api/me/password', JSON.stringify({ old_password: oldPassword, new_password: newPassword }), {
      headers: { 'Content-Type': 'application/json' },
    })
  },

  async setupMfa(): Promise<{ secret: string; otpauth_uri?: string }> {
    const resp = await http.post('/api/me/mfa/setup')
    return resp.data
  },

  async verifyMfaSetup(code: string): Promise<void> {
    await http.post('/api/me/mfa/verify', new URLSearchParams({ code }))
  },

  async disableMfa(password: string): Promise<void> {
    await http.post('/api/me/mfa/disable', new URLSearchParams({ password }))
  },

  async getAuthorizedApps(): Promise<AuthorizedApp[]> {
    // Backend envelope: {authorized_apps: [...], total} (UserSelfServiceController).
    // The old `resp.data.apps || resp.data` fell through to the whole wrapper
    // object instead of the array (gap-fix E5).
    const resp = await http.get('/api/me/authorized-apps')
    return resp.data?.authorized_apps || []
  },

  async revokeApp(clientId: string): Promise<void> {
    await http.delete(`/api/me/authorized-apps/${clientId}`)
  },

  async resendVerificationEmail(): Promise<void> {
    await http.post('/api/verify-email/resend')
  },

  async verifyEmail(token: string): Promise<string> {
    const resp = await http.get(`/api/verify-email?token=${encodeURIComponent(token)}`)
    return resp.data?.message || 'Email verified'
  },

  async getSocialLinks(): Promise<SocialLink[]> {
    const resp = await http.get('/api/me/social/links')
    return resp.data?.social_links || []
  },

  // #71: server-minted one-time link state + the provider authorize URL to
  // redirect to. The link-back POST must present the same state.
  async beginSocialLink(provider: string): Promise<{ state: string; authorize_url: string }> {
    const resp = await http.post(
      `/api/me/social/links/${encodeURIComponent(provider)}/authorize`,
      JSON.stringify({}),
      { headers: { 'Content-Type': 'application/json' } }
    )
    return resp.data
  },

  async linkSocialAccount(provider: string, code: string, state: string): Promise<void> {
    await http.post(
      `/api/me/social/links/${encodeURIComponent(provider)}`,
      JSON.stringify({ code, state }),
      { headers: { 'Content-Type': 'application/json' } }
    )
  },

  async unlinkSocialAccount(provider: string): Promise<void> {
    await http.delete(`/api/me/social/links/${encodeURIComponent(provider)}`)
  },

  async getSessions(): Promise<UserSession[]> {
    const resp = await http.get('/api/me/sessions', { withCredentials: true })
    return resp.data?.sessions || []
  },

  async revokeSession(sessionId: string): Promise<void> {
    await http.delete(`/api/me/sessions/${encodeURIComponent(sessionId)}`, {
      withCredentials: true,
    })
  },

  async revokeAllSessions(excludeCurrent = false): Promise<{ revoked_count: number }> {
    const path = excludeCurrent
      ? '/api/me/sessions?exclude_current=true'
      : '/api/me/sessions'
    const resp = await http.delete(path, { withCredentials: true })
    return { revoked_count: resp.data?.revoked_count ?? 0 }
  },

  async getCustomAttributes(): Promise<Record<string, unknown>> {
    const resp = await http.get('/api/me/profile/custom-attributes')
    return resp.data?.custom_attributes || {}
  },

  async saveCustomAttributes(attributes: Record<string, unknown>): Promise<Record<string, unknown>> {
    const resp = await http.put(
      '/api/me/profile/custom-attributes',
      JSON.stringify({ custom_attributes: attributes }),
      { headers: { 'Content-Type': 'application/json' } }
    )
    return resp.data?.custom_attributes || attributes
  },

  async exportMyData(): Promise<unknown> {
    const resp = await http.get('/api/me/export')
    return resp.data
  },
}
