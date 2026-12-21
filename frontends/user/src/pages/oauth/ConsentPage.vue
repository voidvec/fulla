<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { useRoute } from 'vue-router'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { useAuthStore } from '../../stores/auth'
import { normalizeError } from '../../services/errorAdapter'
import DData from '../../components/ui/DData.vue'

const { t, locale } = useI18n()
const route = useRoute()
const auth = useAuthStore()
const loading = ref(false)
// P1-1 (#279): locale for the server-side scope-description dimension
// (zh* pages ask the server for the zh-CN column; the frontend dictionary
// below remains the missing-key fallback).
const localeTag = computed(() =>
  String(locale.value).toLowerCase().startsWith('zh') ? 'zh-CN' : 'en',
)

const clientId = route.query.client_id as string || ''
const scope = route.query.scope as string || ''
const redirectUri = route.query.redirect_uri as string || ''
const state = route.query.state as string || ''
// Gap-fix E7: the server's consent page URL explicitly carries the session
// user's id (AuthorizationEndpointController). Trust that value first — the
// store's userinfo may not have loaded yet (no auth meta on this route before
// the guard was added), and `sub` used to be silently submitted as ''.
const serverUserId = route.query.user_id as string || ''
const userId = serverUserId || auth.user?.sub || ''
// P0 #1: PKCE/nonce must round-trip through the consent page, otherwise the
// authorization code is issued without a stored code_challenge and the token
// endpoint's PKCE verification is silently skipped.
const codeChallenge = route.query.code_challenge as string || ''
// F1: server-minted CSRF nonce from the authorize->consent redirect; the
// consent POST must echo it (one-shot, TTL-bounded server-side).
const consentCsrf = route.query.consent_csrf as string || ''
const parTx = route.query.par_tx as string || ''
const codeChallengeMethod = route.query.code_challenge_method as string || ''
const nonce = route.query.nonce as string || ''
// v1.4.0 M1b (#223 second half): owner attribution and the org-membership
// banner come from the SERVER (GET /oauth2/consent/context, derived from
// session state), never from URL params — a phisher could forge
// owner_name=Your Bank on a fake consent link. Any fetch failure (401/400/
// network) degrades to no attribution/no banner, matching the empty-
// owner_name degradation the redirect URL always had.
const ownerName = ref('')
const orgName = ref('')
// P0-6 (#260): the application's display name (falls back to the raw
// client_id — a branding lookup never blocks the consent flow).
const clientName = ref('')
// P1-1 (#279): brand surfaces. Logos render ONLY via <img src> (SVG in an
// img context does not execute scripts; never wrapped in an anchor).
const clientLogoUri = ref('')
const orgLogoUri = ref('')
const orgPrimaryColor = ref('')
// P1-1 (#279): server-side localized scope descriptions (fallback to the
// frontend dictionary per missing key).
const serverScopeDescriptions = ref<Record<string, string>>({})
// #542 (B12): scopes flagged requires_admin_role=true by GET /oauth2/consent/context.
// When non-empty, the consent page renders a prominent warning banner and
// requires an explicit secondary confirmation before enabling Approve.
const adminPrivilegeScopes = ref<Set<string>>(new Set())
const adminScopeConfirmed = ref(false)
const contextReady = ref(!consentCsrf)
const contextFailed = ref(false)
const hasAdminScope = computed(() =>
  scopes.value.some((s) => adminPrivilegeScopes.value.has(s)),
)
// RFC 8707 (v1.8.0 R2): target resource indicators and authoritative scope
// hydrated from server-side par_tx when present.
const resources = ref<string[]>([])
const serverScope = ref('')

onMounted(async () => {
  if (!consentCsrf) return
  try {
    const params = new URLSearchParams({
      consent_csrf: consentCsrf,
      client_id: clientId,
      redirect_uri: redirectUri,
      user_id: serverUserId,
      // P1-1 (#279): localized scope descriptions ride the same call.
      locale: localeTag.value,
    })
    if (parTx) params.set('par_tx', parTx)
    if (scope) params.set('scope', scope)
    if (state) params.set('state', state)
    const resp = await axios.get('/oauth2/consent/context', { params })
    ownerName.value = typeof resp.data?.owner_name === 'string' ? resp.data.owner_name : ''
    const org = resp.data?.org
    if (org && typeof org === 'object' && typeof org.org_name === 'string') {
      orgName.value = org.org_name
      if (typeof org.logo_uri === 'string' && org.logo_uri) orgLogoUri.value = org.logo_uri
      if (typeof org.primary_color === 'string' && org.primary_color)
        orgPrimaryColor.value = org.primary_color
    }
    if (Array.isArray(resp.data?.scope_descriptions)) {
      const map: Record<string, string> = {}
      const privileged = new Set<string>()
      for (const d of resp.data.scope_descriptions) {
        if (d && typeof d.scope === 'string') {
          if (typeof d.description_i18n === 'string')
            map[d.scope] = d.description_i18n
          if (d.requires_admin_role === true)
            privileged.add(d.scope)
        }
      }
      serverScopeDescriptions.value = map
      adminPrivilegeScopes.value = privileged
    }
    if (Array.isArray(resp.data?.resources)) {
      resources.value = resp.data.resources.filter(
        (r: unknown): r is string => typeof r === 'string' && r.length > 0,
      )
    }
    if (typeof resp.data?.scope === 'string' && resp.data.scope) {
      serverScope.value = resp.data.scope
    }
    if (typeof resp.data?.client_name === 'string' && resp.data.client_name)
      clientName.value = resp.data.client_name
    contextReady.value = true
  } catch {
    // #542 fail-closed: if /oauth2/consent/context fails, we cannot verify
    // whether any requested scope requires_admin_role; block approval rather
    // than silently hiding the high-privilege warning.
    contextFailed.value = true
    contextReady.value = true
  }
  try {
    const resp = await axios.get('/oauth2/authorize-context', { params: { client_id: clientId } })
    if (typeof resp.data?.client_name === 'string' && resp.data.client_name) {
      clientName.value = resp.data.client_name
    }
    // P1-1: client logo + owning-org brand (display-only; the owner
    // attribution label above is the anti-phishing pairing).
    if (typeof resp.data?.logo_uri === 'string' && resp.data.logo_uri)
      clientLogoUri.value = resp.data.logo_uri
    if (resp.data?.org && typeof resp.data.org === 'object') {
      if (typeof resp.data.org.logo_uri === 'string' && resp.data.org.logo_uri)
        orgLogoUri.value = resp.data.org.logo_uri
      if (typeof resp.data.org.primary_color === 'string' && resp.data.org.primary_color)
        orgPrimaryColor.value = resp.data.org.primary_color
    }
  } catch {
    // Degrade silently: the raw client_id renders instead.
  }
})

const scopes = computed(() => (serverScope.value || scope).split(' ').filter(Boolean))

// Neither the server-provided nor the store user id is known — submitting
// would 500 server-side ("failed to get user mapping"). Block the action
// instead of firing a request that cannot succeed.
const missingUserId = !userId

// #43: resource-scope vocabulary. The legacy bare 'read'/'write' labels are
// dropped; the OIDC standard scopes keep their human-readable descriptions and
// the resource-prefixed admin scopes are listed for completeness (they
// normally appear only for admin-console clients, not end users). The map is
// a computed so descriptions follow locale switches.
const scopeDescriptions = computed<Record<string, string>>(() => ({
  openid: t('oauth.scopes.openid'),
  profile: t('oauth.scopes.profile'),
  email: t('oauth.scopes.email'),
  offline_access: t('oauth.scopes.offline_access'),
  admin: t('oauth.scopes.admin'),
  'users:read': t('oauth.scopes.users:read'),
  'users:write': t('oauth.scopes.users:write'),
  'clients:read': t('oauth.scopes.clients:read'),
  'clients:write': t('oauth.scopes.clients:write'),
  'tokens:read': t('oauth.scopes.tokens:read'),
  'tokens:write': t('oauth.scopes.tokens:write'),
  'roles:read': t('oauth.scopes.roles:read'),
  'roles:write': t('oauth.scopes.roles:write'),
  'audit:read': t('oauth.scopes.audit:read'),
}))

/**
 * P1-1 (#279): the server-side localized description (admin-editable,
 * locale-aware) wins; the frontend dictionary above is the missing-key
 * fallback (custom scopes the dictionary never knew); the raw scope name is
 * the last resort.
 */
function describeScope(s: string): string {
  return serverScopeDescriptions.value[s] || scopeDescriptions.value[s] || s
}

/**
 * Submit consent via XHR and navigate the top-level window ourselves.
 *
 * The previous implementation used a dynamically built native form POST so
 * the browser would follow the backend's 302 to the RP directly (F-020).
 * That breaks under `form-action 'self'`: Chrome — contrary to the CSP spec
 * (w3c/webappsec-csp#8) — also applies form-action to the redirect that
 * FOLLOWS a form submission, so even a same-origin POST whose 302 lands on a
 * cross-origin RP callback is killed; only `form-action *` made the flow
 * work (observed in the WeKnora integration, 2026-11). With json=true the
 * endpoint returns {"code"|"error", "location"} (the same contract as
 * /oauth2/login) and this JS-initiated navigation — not a form submission,
 * exempt from form-action — carries the code/state to the RP.
 */
const consentError = ref('')

async function handleConsent(action: 'approve' | 'deny') {
  loading.value = true
  consentError.value = ''

  const effectiveScope = serverScope.value || scope
  const fields: Record<string, string> = {
    client_id: clientId,
    user_id: userId,
    scope: effectiveScope,
    redirect_uri: redirectUri,
    state,
    action,
    json: 'true',
  }
  if (action === 'approve' && hasAdminScope.value && adminScopeConfirmed.value) {
    fields.admin_scope_confirmed = 'true'
  }
  if (consentCsrf) {
    fields.consent_csrf = consentCsrf
  }
  if (parTx) {
    fields.par_tx = parTx
  }
  if (codeChallenge) {
    fields.code_challenge = codeChallenge
    fields.code_challenge_method = codeChallengeMethod
  }
  if (nonce) fields.nonce = nonce

  try {
    const resp = await axios.post('/oauth2/consent', new URLSearchParams(fields))
    const target = resp.data?.location
    // Defense in depth: the target is built server-side from the client's
    // registered redirect_uri, but a navigation API will happily execute a
    // `javascript:` URL — refuse anything that is not an absolute http(s)
    // location before leaving the SPA.
    if (typeof target !== 'string' || !/^https?:\/\//i.test(target)) {
      throw new Error('invalid consent redirect target')
    }
    window.location.assign(target)
    // Navigation in flight: keep the buttons disabled until the page unloads.
  } catch (e) {
    loading.value = false
    // Envelope errors (expired consent_csrf, session loss, PKCE guards...)
    // surface through the standard Frontend_Error_Module mapping.
    consentError.value = normalizeError(e).message
  }
}
</script>

<template>
  <div>
    <h1 class="font-display text-[25px] font-bold text-neutral-900 tracking-tight leading-tight">
      {{ $t('oauth.consent.title') }}
    </h1>
    <p class="mt-1.5 text-sm text-neutral-500">
      {{ $t('oauth.consent.subtitle') }}
    </p>

    <!-- Org-membership banner (v1.4.0 M1b): server-derived from the flow's
         org binding — shown only when the authorization is org-scoped.
         P1-1 (#279): the banner carries the org brand (logo via <img> only,
         accent color); branding is display-only and stays paired with the
         owner attribution label below (anti-phishing). -->
    <div
      v-if="orgName"
      class="flex items-center gap-2.5 mt-5 px-4 py-3 bg-brand-50 border rounded-card text-sm text-brand-800"
      :style="orgPrimaryColor ? { borderColor: orgPrimaryColor } : undefined"
      data-testid="consent-org-banner"
    >
      <!-- Logo ONLY in an img context (SVG scripts inert); never an <a>. -->
      <img
        v-if="orgLogoUri"
        :src="orgLogoUri"
        alt=""
        class="w-5 h-5 rounded-[4px] object-contain shrink-0"
        referrerpolicy="no-referrer"
        @error="orgLogoUri = ''"
      >
      <svg
        v-else
        class="w-4 h-4 shrink-0"
        viewBox="0 0 20 20"
        fill="currentColor"
        aria-hidden="true"
      >
        <path
          d="M10 2a4.5 4.5 0 00-4.5 4.5v2H5a2 2 0 00-2 2v6a2 2 0 002 2h10a2 2 0 002-2v-6a2 2 0 00-2-2h-.5v-2A4.5 4.5 0 0010 2zm-2.5 4.5a2.5 2.5 0 015 0v2h-5v-2z"
        />
      </svg>
      {{ $t('oauth.consent.orgBanner', { org: orgName }) }}
    </div>

    <!-- Client identity block -->
    <div class="flex items-center gap-3.5 mt-6 px-4 py-3.5 bg-page border border-neutral-200 rounded-card">
      <!-- P1-1 (#279): client logo in img context only (no anchor wrap). -->
      <img
        v-if="clientLogoUri"
        :src="clientLogoUri"
        alt=""
        class="w-[38px] h-[38px] rounded-[9px] object-contain shrink-0 bg-page border border-neutral-200"
        referrerpolicy="no-referrer"
        data-testid="consent-client-logo"
        @error="clientLogoUri = ''"
      >
      <div
        v-else
        class="w-[38px] h-[38px] rounded-[9px] bg-brand-100 text-brand-700 flex items-center justify-center font-bold text-[15px] shrink-0"
      >
        {{ clientId.slice(0, 2).toUpperCase() || 'CL' }}
      </div>
      <div class="min-w-0">
        <div
          class="font-bold text-[15.5px] leading-tight text-neutral-900 truncate"
          data-testid="consent-client-name"
        >
          {{ clientName || clientId || $t('oauth.consent.unknownClient') }}
        </div>
        <DData
          :value="clientId.length > 10 ? clientId.slice(0, 10) + '…' : clientId"
          label="client_id"
          class="mt-1"
        />
        <!-- Owner attribution (v1.4.0, server-derived since v1.4.0 M1b):
             shown only for self-registered apps -->
        <p
          v-if="ownerName"
          class="mt-0.5 text-xs text-neutral-500"
          data-testid="consent-owner-name"
        >
          {{ $t('oauth.consent.providedBy', { owner: ownerName }) }}
        </p>
      </div>
    </div>

    <!-- Requested permissions: human voice left, machine voice right -->
    <div class="mt-7">
      <p class="text-[10.5px] font-semibold tracking-[0.09em] uppercase text-neutral-500 mb-1">
        {{ $t('oauth.consent.permissionsHeading') }}
      </p>
      <div
        v-for="s in scopes"
        :key="s"
        class="flex items-center gap-3 py-3 border-b border-neutral-100"
      >
        <span class="w-[21px] h-[21px] rounded-full bg-success-50 border border-success-200 text-success-600 flex items-center justify-center shrink-0">
          <svg
            class="w-[11px] h-[11px]"
            viewBox="0 0 12 12"
            fill="none"
            aria-hidden="true"
          >
            <path
              d="M2.5 6.2 5 8.7l4.5-5.4"
              stroke="currentColor"
              stroke-width="1.8"
              stroke-linecap="round"
              stroke-linejoin="round"
            />
          </svg>
        </span>
        <span class="flex-1 text-sm text-neutral-600">
          {{ describeScope(s) }}
          <span
            v-if="adminPrivilegeScopes.has(s)"
            class="ml-1.5 inline-block px-1.5 py-0.5 text-[11px] font-semibold rounded bg-error-50 text-error-700 border border-error-200"
            data-testid="consent-admin-scope-badge"
          >
            {{ $t('oauth.consent.adminScopeBadge') }}
          </span>
        </span>
        <DData :value="s" />
      </div>
    </div>

    <!-- #542 (B12): prominent warning + explicit confirmation when any requested
         scope carries requires_admin_role=true -->
    <div
      v-if="hasAdminScope"
      class="mt-5 p-4 rounded-card bg-error-50 border border-error-200 text-error-700 text-sm"
      data-testid="consent-admin-scope-warning"
    >
      <p class="font-semibold">
        {{ $t('oauth.consent.adminScopeWarningTitle') }}
      </p>
      <p class="mt-1 text-xs leading-relaxed">
        {{ $t('oauth.consent.adminScopeWarningBody') }}
      </p>
      <label class="mt-3 flex items-start gap-2 text-xs font-medium cursor-pointer">
        <input
          v-model="adminScopeConfirmed"
          type="checkbox"
          class="mt-0.5"
          data-testid="consent-admin-scope-confirm"
        >
        <span>{{ $t('oauth.consent.adminScopeConfirmLabel') }}</span>
      </label>
    </div>

    <!-- RFC 8707 (v1.8.0 R2): target resource servers bound to this grant -->
    <div
      v-if="resources.length > 0"
      class="mt-6"
      data-testid="consent-resources"
    >
      <p class="text-[10.5px] font-semibold tracking-[0.09em] uppercase text-neutral-500 mb-1">
        {{ $t('oauth.consent.resourcesHeading') }}
      </p>
      <div
        v-for="r in resources"
        :key="r"
        class="flex items-center gap-3 py-2.5 border-b border-neutral-100"
      >
        <DData :value="r" />
      </div>
    </div>

    <p
      v-if="contextFailed"
      class="mt-4 text-center text-sm text-error-600"
      data-testid="consent-context-error"
    >
      {{ $t('oauth.consent.contextLoadFailed') }}
    </p>

    <!-- Blocking state: no usable user id (gap-fix E7 companion) -->
    <p
      v-if="missingUserId"
      class="mt-4 text-center text-sm text-error-600"
      data-testid="consent-missing-user"
    >
      {{ $t('oauth.consent.missingUser') }}
    </p>

    <!-- Submission failure: the XHR submit keeps the user on the page (the
         old native form POST navigated to a raw error page instead). -->
    <p
      v-if="consentError"
      class="mt-4 text-center text-sm text-error-600"
      data-testid="consent-submit-error"
    >
      {{ consentError }}
    </p>

    <!-- Actions: Deny (quiet) / Authorize (primary stamp) -->
    <div class="flex gap-2.5 mt-7">
      <button
        :disabled="loading || missingUserId"
        class="flex-1 py-3 border border-neutral-300 text-neutral-700 text-sm font-medium rounded-ctl hover:bg-neutral-50
               focus-visible:outline-none focus-visible:ring-[3px] focus-visible:ring-ring
               disabled:opacity-50 disabled:cursor-not-allowed transition-colors"
        @click="handleConsent('deny')"
      >
        {{ $t('oauth.consent.deny') }}
      </button>
      <button
        :disabled="loading || missingUserId || !contextReady || contextFailed || (hasAdminScope && !adminScopeConfirmed)"
        class="consent-authorize flex-1 py-3 bg-brand-600 text-white text-sm font-medium rounded-ctl hover:bg-brand-700 shadow-sm
               focus-visible:outline-none focus-visible:ring-[3px] focus-visible:ring-ring
               disabled:opacity-50 disabled:cursor-not-allowed transition-all duration-150 active:scale-[0.98]"
        :class="loading ? 'stamp-pulse' : ''"
        @click="handleConsent('approve')"
      >
        {{ loading ? $t('oauth.consent.authorizing') : $t('oauth.consent.authorize') }}
      </button>
    </div>

    <!-- Session microcopy (mono) -->
    <p class="mt-7 pt-4 border-t border-neutral-100 font-mono text-[11.5px] text-neutral-500 text-center">
      {{ $t('oauth.consent.signedInAs', { name: auth.user?.name || auth.user?.sub || '—' }) }}
    </p>
  </div>
</template>

<style scoped>
/* Stamp micro-interaction: one 400ms brand-ring pulse at the moment of
   authorization — the class mounts when loading flips true on approve.
   Static under prefers-reduced-motion. */
.stamp-pulse {
  animation: stamp-pulse 400ms var(--ease-spring, ease-out);
}

@keyframes stamp-pulse {
  0%   { box-shadow: 0 0 0 0 oklch(46% 0.150 252 / 0.45); }
  100% { box-shadow: 0 0 0 14px oklch(46% 0.150 252 / 0); }
}

@media (prefers-reduced-motion: reduce) {
  .stamp-pulse {
    animation: none;
  }
}
</style>
