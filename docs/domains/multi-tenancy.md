---
sidebar_position: 7
---

# Multi-Tenancy (Organizations)

fulla's multi-tenancy today is an **organizational layer**: organizations
group users and clients, carry branding fields, anchor the v1.4.0 tenant
semantics (org-scoped authorization, organization consents, owner
succession), and are managed through admin APIs plus self-service portal
flows. This page documents exactly what exists, what it does **not**
do yet, and how to use it without over-assuming isolation.

> **Read this first**: organizations are metadata and ownership grouping,
> not a hard isolation boundary. Authorization is enforced by RBAC + scopes
> (see [RBAC Guide](rbac-guide.md)); today an org-scoped principal is not
> automatically fenced off from other orgs' data.

## 1. Model (V017 + V034/V036–V038 + V042)

The core `organizations` table is V017; the organization layer now spans five
more migrations — `organization_members` + `organization_invitations` (V034),
`organization_consents` (V036; the same migration adds
`organizations.require_mfa`, org columns on codes/tokens, `audit_logs.org_id`,
and seeds the `org` scope), `organization_succession_nominations` (V037),
`organization_consent_requests` (V038), and the `organizations.deleted_at`
soft-delete marker (V042):

```sql
organizations (
    id              SERIAL PRIMARY KEY,
    slug            VARCHAR(50) UNIQUE,   -- 3–50 chars, lowercase
    name            VARCHAR(200),
    logo_uri        VARCHAR(512),         -- branding
    primary_color   VARCHAR(7),           -- branding
    issuer_override VARCHAR(512),         -- stored; see §4 roadmap
    require_mfa     BOOLEAN DEFAULT FALSE,-- V036; enforced by the org context gate
    created_at / updated_at
)
```

Two nullable foreign keys attach entities to an organization:

| Column | On | Semantics |
|---|---|---|
| `org_id` | `users` | Deprecated single-org anchor from V017. **Read-only since v1.4.0** (the admin API write surface was removed); `NULL` = unset. Physical removal planned for v2.0. |
| (dropped) | `oauth2_clients` | The V017 `org_id` column was never read or written by code and was **dropped in V036**. Client ownership lives in `oauth2_client_owners.org_id` (v1.4.0). |

The authoritative organization anchors since v1.4.0 are the M:N membership
table (`organization_members`) and `oauth2_client_owners.org_id`;
`users.org_id` is a legacy read-only column kept only for migration.

## 2. Admin API surface

All routes require an admin-scope token (`AuthorizationFilter`;
`impliedBy: admin`) — [API Reference](api-reference.md) §client management:

| Method & path | Purpose |
|---|---|
| `GET /api/admin/organizations` | List organizations (id, slug, name, branding) |
| `POST /api/admin/organizations` | Create (slug: 3–50 lowercase chars, unique) |
| `GET /api/admin/organizations/{slug}` | Fetch one |
| `PATCH /api/admin/organizations/{slug}` | Update name / `logo_uri` / `primary_color` (v1.6.0, P1-4 #281; slug is immutable; brand fields use the P1-1 validation rules; audited `org_updated`) |
| `DELETE /api/admin/organizations/{slug}` | Soft delete with a closed cascade (v1.6.0, P1-4 #281; V042 `deleted_at` + `#del-<id>` slug placeholder): pending invitations and succession nominations voided, org consents revoked, owned clients suspended (their tokens introspect inactive), memberships detached — one transaction; audited `org_deleted` |
| `GET /api/admin/organizations/{slug}/members` | Read-only member roster (user_id, username, role, joined_at) (v1.6.0, #281) |
| `DELETE /api/admin/organizations/{slug}/members/{userId}` | Remove a membership — removing the last owner is rejected with 409 (transfer ownership first); audited `org_member_removed` (v1.6.0, #281) |
| `POST /api/admin/organizations/{slug}/transfer-ownership` | Reassign the owner seat to another live user (rescues the soft-deleted-owner deadlock; the old owner is demoted to admin) |

Additionally:

- The admin user API (`POST/PUT /api/admin/users`) **no longer accepts
  `org_id`** (v1.4.0 org-anchor convergence): a request body containing the
  key is rejected with 400, whatever its value. Organization membership is
  managed through the organization membership APIs (`organization_members`),
  and the `users.org_id` column stays readable until its v2.0 physical drop.

Example:

```bash
# Create an organization (token: admin scope)
curl -X POST http://localhost:5555/api/admin/organizations \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"slug":"acme","name":"ACME Corp","logo_uri":"https://acme.example/logo.svg","primary_color":"#5b2fd1"}'
```

## 3. What this buys you today

- **Ownership bookkeeping**: which human belongs to which company, which
  client application belongs to which company — queryable via the admin API
  and SQL (membership tables; `users.org_id` is a deprecated read-only
  legacy column).
- **Branding catalog**: per-org logo and primary color for frontends that
  want to skin the login experience per tenant.
- **Organization context in the authorization chain (v1.4.0)**: the authorize
  endpoint accepts an optional `org_id` (id or slug) validated by the org
  context gate — requester must be a live member, the client must belong to
  that org or hold an active organization consent, and an org with
  `require_mfa` enforced rejects password sessions.
  The binding flows through the code-to-token chain, and tokens issued with
  the `org` scope carry **`org_ctx` claims** (userinfo / id_token) that drop
  immediately when membership ends.
- **Organization consents (v1.4.0)**: when a member authorizes an org-owned
  application, the grant is recorded on the **organization** (admin-level
  rows in `organization_consents`); owners/admins can review and revoke grants on
  the portal's "Org authorizations" page
  (`GET /api/me/organizations/{slug}/consents`,
  `DELETE /api/me/organizations/{slug}/consents/{clientId}`).
- **Consent request workflow (v1.4.0, #236)**: members who are not owners can
  file an organization-authorization **request**
  (`organization_consent_requests`); managers approve/reject from the
  portal, the requesting member can withdraw their own pending request, and
  an approved request becomes the org grant.
- **Consent-request e-mail notifications (P2-5a)**: filing a request notifies
  the organization's other owner/admin members; an approve or reject decision
  notifies the requester. Both are fire-and-forget side effects that start
  after the HTTP response: a refused or failed delivery never changes the
  filing or the decision. The templates (`org_consent_request_filed`,
  `org_consent_request_decided`; `en` and `zh-CN`) are editable through the
  admin e-mail-template API and carry no organization branding and no link
  (roadmap decision D8). Every dispatch writes one
  `org_consent_request_notification_sent` or
  `org_consent_request_notification_failed` audit event. To bound the mail
  relay, a filing reaches at most 20 managers and one requester triggers at
  most five "filed" notifications per organization per hour; a skipped
  notification changes nothing else — the request is still in the portal
  queue. Delivery needs SMTP to be configured; otherwise the Console
  e-mail service logs the message.
- **Owner succession (v1.4.0)**: an owner can nominate a successor
  (nominate → accept two-step confirmation), a soft-deleted owner's seat is
  auto-succeeded from a pending nomination, and the admin transfer-ownership
  endpoint above rescues orgs with no eligible successor.
- **Organization-anchored client credentials (v1.4.0)**: client_credentials
  tokens for org-owned applications carry the `org_id` claim (the subject
  stays the client id).
- **No migration cliff**: everything is optional and additive; deployments
  that don't care about orgs never touch it.

### 3.1. Consent decisions, retries and recovery

`POST /api/me/organizations/{slug}/consent-requests/{id}/approve` commits the
registered scope snapshot, the request decision and visible pending sibling
requests in one transaction. A successful response confirms the whole commit;
there is no background tail that still needs to materialize scopes. An empty
registered scope set still commits the decision. Rejection uses the same
serialization and rechecks the pending state before committing.

The transaction rechecks that the organization is live and the acting user is
still an owner/admin member. Organization lifecycle and per-organization
request decisions serialize; grants and pair revocation share the existing
`orgconsent:<org>:<client>` lock. Member removal/demotion and withdrawal cannot
turn a stale precheck into a new grant. The scope list is the snapshot read
inside this transaction, without a new global isolation promise for unrelated
client editing workflows. The organization-consent union and owner succession
policies remain unchanged; revocation affects future authorizations and does
not revoke already-issued tokens.

Repeating an approved request with any active grant is a 200 no-op. It never
adds scopes registered after the original decision. This also means a legacy
partially materialized grant is not silently expanded. For controlled repair,
a current manager must review the client's current scopes, explicitly revoke
the entire organization/client grant through the existing DELETE consent API,
and explicitly approve the old approved request again. With no active rows,
that reapproval restores the current scope snapshot without duplicate rows.
These are two separate operations: authorization can be absent between them,
and failure must be retried through the same current-manager checks.

A request whose client has been soft-deleted cannot be approved — it renders
as the same 404 as a missing or foreign request id (previously the approval
succeeded and wrote grants for the deleted client). Rejection and withdrawal
skip that client check, so such a request stays resolvable.

Database failures and unconfirmed commits return an error. Approve/reject,
application listing, consent-request withdrawal and pair revocation have a
ten-second local HTTP completion deadline and one
response sink, including parallel query failures. The actual steady deadline
is checked when completing; a delayed event-loop timer cannot let a late
success through. Hosts must run the Drogon event loop. This deadline does not
cancel or prove rollback of an in-flight database commit: the database may
still fully commit or roll back. Inspect persisted grants and use the existing
idempotent approval path to recover; do not infer rollback from a 500/timeout.
A late confirmed decision can still produce its audit event, but cannot send
a second HTTP response. Direct C++ repository consumers configure their own
DbClient timeouts; this HTTP deadline is not a new SDK-wide timeout guarantee.

## 4. What it does NOT do yet (roadmap)

Be explicit with stakeholders — these are **not** implemented:

1. **`issuer_override` is stored but not applied**: per-org issuer in the
   discovery document and in issued tokens is schema-ready, not runtime-live.
2. **No org-scoped filtering/isolation** on user or client listings; an
   admin sees across orgs.
3. **No org-scoped roles**: roles are global (RBAC), not per-org.
4. **Per-org rate limits and API keys don't exist yet** — but creation
   *quotas* do: self-service org creation is quota'd per user
   (`max_orgs_per_user`), org-owned client counts are quota'd
   (`max_org_apps`), and self-service *application* creation is rate limited
   (`creation_rate_limit_per_day`) (open-platform limits).

If you need hard tenant isolation today, run one fulla stack per tenant —
the Docker Compose / Helm paths make that cheap
([Deployment](../operate/deployment.md)).

## 5. Schema reference

The organization layer spans several migrations — the authoritative DDL lives
in [`apps/server/migrations/`](https://github.com/voidvec/fulla/tree/master/apps/server/migrations):

| Migration | Content |
|---|---|
| `V017__multi_tenant.sql` | `organizations` core table (indexed `users(org_id)`, `organizations(slug)`) |
| `V034` | `organization_members` / `organization_invitations` |
| `V036` | `organization_consents` + `organizations.require_mfa` + org columns on the authorization chain + dropped the dead `oauth2_clients.org_id` |
| `V037` | `organization_succession_nominations` |
| `V038` | `organization_consent_requests` |
| `V042` | `organizations.deleted_at` soft-delete marker + live-slug partial index (backs the admin DELETE cascade) |

`users.org_id` is a legacy read-only column slated for v2.0 physical removal.
Storage-layer details: [Data Persistence](../architecture/data-persistence.md).
