export interface User {
  sub: string
  name: string
  email?: string
  email_verified?: boolean
  roles?: string[]
}

// #158: `error` carries the NormalizedError (not the resolved string) so the
// login banner re-translates on locale switch; plain strings keep snapshot
// semantics (chrome copy via t()).
export interface LoginResult {
  success?: boolean
  mfaRequired?: boolean
  mfaToken?: string
  passwordChangeRequired?: boolean
  // P0-3 (#257): set when the second factor was a backup code — the number of
  // codes left after that consumption (0 = re-bind required).
  backupCodesRemaining?: number
  error?: import('../services/errorAdapter').NormalizedError | string
}

export interface TokenResponse {
  access_token: string
  // Optional per the OAuth2/OIDC specs (and openapi.yaml): M2M flows may not
  // mint one. Writing an undefined value would persist the string "undefined".
  refresh_token?: string
  token_type: string
  expires_in: number
  id_token?: string
}

export interface AuthorizedApp {
  client_id: string
  name?: string
}

export interface UserProfile {
  username: string
  email: string
  email_verified: boolean
  mfa_enabled: boolean
  created_at?: string
}

export interface SocialLink {
  provider: string
  subject: string
  linked_at?: string
}

export interface UserSession {
  session_id: string
  ip_address: string
  user_agent: string
  amr: string
  auth_time: number
  created_at: number
  last_seen_at: number
  expires_at: number
  is_current: boolean
}

// v1.4.0 provider tiers: one entry of the GET /api/auth/providers discovery
// response. Begin a browser-bound transaction to obtain a navigation URL.
export interface ExternalProviderInfo {
  provider: string
  /** @deprecated Always empty; use the provider authorize POST. */
  authorize_url: string
}
