/**
 * Flattened authorize-request context on the SPA's routes.
 *
 * `/oauth2/authorize` sends a user who has to (re)authenticate to
 * `/login?client_id=...&redirect_uri=...&state=...&response_type=...`: the
 * OAuth parameters flattened onto the query (there is no `redirect` param).
 * Two places must agree on what "this URL carries an authorize request"
 * means — the login page, which rebuilds the authorize URL after a successful
 * login, and the router's guest guard, which has to let such a URL render.
 * They share this module so the two decisions cannot drift apart.
 */

/** Keys forwarded back to /oauth2/authorize (whitelist; values verbatim). */
export const AUTHORIZE_CARRY_KEYS = [
  'client_id', 'redirect_uri', 'scope', 'state', 'response_type',
  'code_challenge', 'code_challenge_method', 'nonce', 'org_id',
] as const

// The portal's own client id, read from the same env authService.ts uses —
// importing authService here would drag axios into the router's guest-guard
// path. Fallback exemption only: the authoritative first-party signal is
// the authorize→login redirect's `first_party=1` marker (server registry),
// so this guess covers just the marker-less portal login URL (v1.7.2).
const PORTAL_CLIENT_ID = (import.meta.env.VITE_CLIENT_ID as string | undefined) || 'fulla-portal'

/** The single string value of a query key ('' when absent or repeated). */
function single(query: Record<string, unknown>, key: string): string {
  const value = query[key]
  return typeof value === 'string' ? value : ''
}

/**
 * True when the query carries an authorize request a login can resume. The
 * two keys the authorize URL cannot be rebuilt without are the client and the
 * response type; every other key is optional pass-through.
 */
export function isAuthorizeResumeRequest(query: Record<string, unknown>): boolean {
  return single(query, 'client_id') !== '' && single(query, 'response_type') !== ''
}

/**
 * Rebuild `/oauth2/authorize?...` from the flattened parameters. Only the
 * whitelisted keys are forwarded and their values are passed through verbatim
 * — the server re-validates redirect_uri against the client registration.
 * Returns '' when the query is not a resumable authorize request.
 *
 * v1.7.2: after a fresh login for a THIRD-PARTY client the rebuilt request
 * carries `prompt=consent`, so the backend's F-022 handling forces the
 * consent screen even when recorded consent covers every scope — an
 * expired-SSO re-login re-confirms the app authorization (Google-style)
 * instead of silently minting a code. The authorize→login redirect never
 * carries `prompt`, so this is a set, not a merge.
 *
 * Which clients are exempt is the SERVER's decision, not this page's: the
 * authorize→login redirect marks first-party clients (built-ins ∪
 * `oauth2.first_party_client_ids` ∪ `admin_console.client_ids`) with
 * `first_party=1`, so an operator-configured first-party client is exempt
 * too — the SPA cannot re-derive that list at build time. The portal's own
 * client id stays as a fallback for a login URL without the marker (the
 * portal is first-party in every registry). `first_party` itself is not an
 * authorize parameter and is never forwarded.
 */
export function buildAuthorizeResumeUrl(query: Record<string, unknown>): string {
  if (!isAuthorizeResumeRequest(query)) return ''
  const params = new URLSearchParams()
  for (const key of AUTHORIZE_CARRY_KEYS) {
    const value = single(query, key)
    if (value !== '') params.set(key, value)
  }
  if (single(query, 'first_party') !== '1' && single(query, 'client_id') !== PORTAL_CLIENT_ID) {
    params.set('prompt', 'consent')
  } else if (single(query, 'prompt') !== '') {
    params.set('prompt', single(query, 'prompt'))
  }
  return `/oauth2/authorize?${params.toString()}`
}
