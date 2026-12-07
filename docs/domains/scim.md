---
title: SCIM 2.0 Provisioning
description: SCIM 2.0 server (RFC 7643 / RFC 7644) for automated user and group provisioning from Microsoft Entra ID, Okta, and other identity providers.
---

# SCIM 2.0 Provisioning

Fulla implements a SCIM 2.0 service provider ([RFC 7643](https://datatracker.ietf.org/doc/html/rfc7643) / [RFC 7644](https://datatracker.ietf.org/doc/html/rfc7644)) under `/scim/v2/*` so external identity providers (Microsoft Entra ID, Okta, OneLogin, etc.) can automate joiner-mover-leaver user and group lifecycle management.

SCIM 2.0 is part of the open-source AGPL-3.0 core — no paid license is required.

> **Reverse-proxy routing**: The bundled Compose gateway (`deploy/nginx/nginx.conf`), SPA container images (`frontends/user/nginx.conf.template`, `frontends/admin/nginx.conf.template`), and Helm Ingress (`deploy/helm/fulla/templates/ingress.yaml`) route `/scim/*` directly to the backend. If you run a custom external reverse proxy in front of Fulla, make sure `/scim/*` forwards to the backend (preserving `Authorization`, `Host`, and `X-Forwarded-*` headers) rather than falling through to the SPA `index.html`.

---

## 1. Endpoints & Authorization

| Method | Path | Auth / Required Scope | Purpose |
| --- | --- | --- | --- |
| `GET` | `/scim/v2/ServiceProviderConfig` | Public | SCIM 2.0 service provider capabilities |
| `GET` | `/scim/v2/ResourceTypes` | Public | Supported resource types (`User`, `Group`) |
| `GET` | `/scim/v2/Schemas` | Public | Core `User` and `Group` schema definitions |
| `GET` | `/scim/v2/Users` | Bearer (`scim:read`) | List/filter users (`filter`, `startIndex`, `count`) |
| `POST` | `/scim/v2/Users` | Bearer (`scim:write`) | Provision a new user (`201 Created` + `Location`) |
| `GET` | `/scim/v2/Users/{id}` | Bearer (`scim:read`) | Retrieve a user by public subject ID |
| `PUT` | `/scim/v2/Users/{id}` | Bearer (`scim:write`) | Full replace of a user resource |
| `PATCH` | `/scim/v2/Users/{id}` | Bearer (`scim:write`) | Partial update (including `active: false` deprovisioning) |
| `DELETE` | `/scim/v2/Users/{id}` | Bearer (`scim:write`) | Soft-delete user and revoke active tokens (`204 No Content`) |
| `GET` | `/scim/v2/Groups` | Bearer (`scim:read`) | List/filter groups (`filter`, `startIndex`, `count`) |
| `POST` | `/scim/v2/Groups` | Bearer (`scim:write`) | Create a group (`201 Created` + `Location`) |
| `GET` | `/scim/v2/Groups/{id}` | Bearer (`scim:read`) | Retrieve a group and its `members` |
| `PUT` | `/scim/v2/Groups/{id}` | Bearer (`scim:write`) | Replace a group and its member list |
| `PATCH` | `/scim/v2/Groups/{id}` | Bearer (`scim:write`) | Add/remove/replace group members or `displayName` |
| `DELETE` | `/scim/v2/Groups/{id}` | Bearer (`scim:write`) | Delete a group (`204 No Content`) |

### OAuth 2.0 Scopes

- `scim:read` — Read-only access to `/scim/v2/Users` and `/scim/v2/Groups`.
- `scim:write` — Provision, update, deactivate, and delete users and groups (also implies read operations when paired with `scim:read`).
- Both scopes are admin-gated (`requires_admin_role = TRUE`) and granted to the `admin` role by default. For IdP provisioning clients, create a `CONFIDENTIAL` OAuth 2.0 client with `client_credentials` grant and allow `scim:read` / `scim:write` scopes.

---

## 2. Wire Format, Filtering & Patch Semantics

- **Media type**: Requests accept `application/scim+json` or `application/json`; responses return `application/scim+json; charset=utf-8`.
- **Pagination**: 1-based `startIndex` (default `1`) and `count` (default `100`, max `200`).
- **Filtering (`?filter=...`)**: Supports RFC 7644 §3.4.2.2 expressions (`eq`, `ne`, `co`, `sw`, `ew`, `pr`, `and`, `or`, `not`, parentheses) over core attributes including `userName`, `externalId`, `emails.value`, `emails[type eq "work"].value`, `active`, `displayName`, and `id`. Filter recursion depth is bounded to prevent DoS.
- **PATCH compatibility**:
  - Case-insensitive operation names (`add`/`Add`, `replace`/`Replace`, `remove`/`Remove`) for Microsoft Entra ID compatibility.
  - Value-filter path selectors such as `emails[type eq "work"].value` and `members[value eq "<userId>"]` for Entra ID and Okta compatibility.
- **Deprovisioning (Leaver)**:
  - Setting `active: false` via `PATCH` or `PUT`, or calling `DELETE /scim/v2/Users/{id}`, revokes the user's active tokens and prevents subsequent logins.
  - Re-enabling a deactivated user (`active: true`) restores login capability without losing group memberships.
- **Uniqueness & Errors**: Duplicate `userName`, `email`, or `externalId` returns HTTP `409 Conflict` with SCIM `scimType: "uniqueness"`. Missing resources return `404`; invalid filters or patch paths return `400` with RFC 7644 error payloads.

---

## 3. Audit Events

All SCIM write operations emit structured audit events (recorded in `audit_logs` and eligible for webhook subscriptions):

- `scim_user_created`, `scim_user_updated`, `scim_user_deprovisioned`, `scim_user_deleted`
- `scim_group_created`, `scim_group_updated`, `scim_group_deleted`

---

## 4. Verification Drill

The repository ships a joiner-mover-leaver E2E drill simulating Microsoft Entra ID and Okta clients:

```powershell
.\tests\e2e\scim-provisioning\run-scim-drill.ps1 -BaseUrl http://127.0.0.1:5555 -AdminPassword <password>
```
