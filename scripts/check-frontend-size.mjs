#!/usr/bin/env node
// Bundle-size budget gate (#159): fails when raw JS output grows beyond the
// recorded baseline + 10% headroom — both the total across dist/assets/*.js
// and the index (entry) chunk of each frontend.
//
// The entry-chunk budget doubles as the AOT guard: the vue-i18n runtime
// message compiler coming back into the bundle costs ~90-100 KB on the main
// chunk, far beyond the headroom, so a plugin/alias regression trips this
// gate loudly instead of shipping a silently slower app.
//
// Run from the repo root AFTER `npm run build` in both frontends (CI does
// this in _frontend.yml). Raise a baseline ONLY with written justification
// in the PR — same discipline as the coverage ratchet.
import { readdirSync, statSync, existsSync } from 'node:fs'
import { join, resolve } from 'node:path'

// Raw-bytes baselines recorded 2026-09-08 with @intlify/unplugin-vue-i18n
// precompilation active (issue #159; see docs/contribute/frontend-i18n.md).
// Re-baselined 2026-09-17 for v1.4.0: two new lazy-loaded portal pages
// (My Applications, My Organizations), the editable profile form, bilingual
// catalogs for both, and two nav entries (PR #218). Re-measured 2026-09-18
// after the review fixes (admin governance UI + orgs page; CI-build numbers
// — the local build measured ~9KB lower).
// Re-baselined 2026-10-30 for v1.6.0 P1-7 (#284): the RFC 7591 registration
// modal (client-type + auth-method selects, post-logout input, RFC-7591
// grant checkboxes) plus its bilingual i18n catalog added ~2.4KB raw to the
// admin bundle (439.3KB measured vs the 438.2KB cap). admin.total base
// 398.4KB -> 400.4KB.
// Re-baselined 2026-11-12 for audit wave B (#329): the claim-mappings admin
// page (table + create/edit modals + confirm dialog wiring, lazy route) and
// the audit-logs export controls plus their bilingual i18n catalogs added
// ~15.6KB raw to the admin bundle (456.0KB measured vs the 440.5KB cap,
// CI-build numbers). admin.total base 400.4KB -> 456.0KB, main 143.0KB ->
// 156.2KB.
// Re-baselined 2026-11-12 for the user-frontend minor group (#305): 17
// dependency minors (vue ecosystem) add ~4.6KB raw to the user bundle
// (418.6KB CI-measured vs the 414.0KB cap; main 155.2KB stayed inside at
// 157.6KB — both bases moved to the CI-measured numbers for consistency).
// user.total base 376.4KB -> 418.6KB, main 143.3KB -> 155.2KB.
// Re-baselined 2026-11-26 for the frontend gap remediation (phase 1+2):
// passkey sign-in and the verification-link panel on the login page,
// passkey delete, application edit / owner / transfer, the invitations
// list, consent-request withdrawal, the permission-aware admin console,
// catalog-driven role pickers, the full audit export, and the bilingual
// catalogs and error-code copy for all of it. Local and CI builds measure
// the same now (master built here: user 428.3/162.5KB, admin 495.5/168.1KB,
// identical to the CI lines). On top of that this adds user +30.3KB total
// and +9.2KB main, admin +8.1KB total and +3.4KB main — no new dependency,
// every chunk's growth is feature code or message text — which crosses the
// headroom on user.main (171.7KB vs the 170.7KB cap) and admin.total
// (503.6KB vs the 501.6KB cap). All four bases move to the measured numbers
// so the next change starts from the current size. user.total 418.6KB ->
// 458.6KB, main 155.2KB -> 171.7KB; admin.total 456.0KB -> 503.6KB, main
// 156.2KB -> 171.5KB.
// Re-baselined 2026-12-26 for the admin-frontend-minor group (#567): 20
// dependency minors (vue, vue-i18n, vue-router, axios, pinia, vite 8.4 /
// rolldown 1.5) plus explicit axios/errorAdapter chunk splitting in
// frontends/admin/vite.config.ts (keeping index-*.js at 185.9KB inside the
// 188.6KB AOT guard) bring admin.total to 557.8KB vs the 554.0KB cap (+3.8KB
// over headroom; extra chunk wrappers + dependency minors). admin.total base
// 503.6KB -> 557.8KB; admin.main stays at 171.5KB so the AOT guard stays tight.
const BUDGETS = {
  user: { total: 469603, main: 175842 },
  admin: { total: 571145, main: 175578 },
}
const HEADROOM = 1.1

let failed = false
for (const [app, budget] of Object.entries(BUDGETS)) {
  const assets = resolve(`frontends/${app}/dist/assets`)
  if (!existsSync(assets)) {
    console.error(`FAIL ${app}: ${assets} missing — run "npm run build" first`)
    failed = true
    continue
  }
  const js = readdirSync(assets).filter((f) => f.endsWith('.js'))
  const entries = js.filter((f) => /^index-.+\.js$/.test(f))
  if (entries.length !== 1) {
    console.error(`FAIL ${app}: expected exactly one index-*.js entry chunk, found ${entries.length}`)
    failed = true
    continue
  }
  const total = js.reduce((s, f) => s + statSync(join(assets, f)).size, 0)
  const main = statSync(join(assets, entries[0])).size
  const capTotal = Math.ceil(budget.total * HEADROOM)
  const capMain = Math.ceil(budget.main * HEADROOM)
  const ok = total <= capTotal && main <= capMain
  console.log(
    `${ok ? 'OK' : 'FAIL'} ${app}: total ${kb(total)}/${kb(capTotal)} (base ${kb(budget.total)}), ` +
    `main ${kb(main)}/${kb(capMain)} (base ${kb(budget.main)})`,
  )
  if (!ok) failed = true
}
process.exit(failed ? 1 : 0)

function kb(n) {
  return `${(n / 1024).toFixed(1)} KB`
}
