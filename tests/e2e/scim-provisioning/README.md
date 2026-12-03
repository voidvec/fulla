# SCIM 2.0 Joiner-Mover-Leaver E2E Drill (P2-6)

End-to-end provisioning drill simulating Microsoft Entra ID and Okta SCIM 2.0
clients against a live `fulla-server` instance.

## Covered Flow

1. **Discovery**: `GET /scim/v2/ServiceProviderConfig`, `/ResourceTypes`, `/Schemas`
2. **AuthZ Gate**:
   - Missing Bearer token -> `401`
   - Read-only `scim:read` token on `POST /scim/v2/Users` -> `403 insufficient_scope`
   - `client_credentials` token with `scim:read scim:write` -> allowed
3. **Joiner**: `POST /scim/v2/Users` -> `201 Created` + `Location`, duplicate -> `409 uniqueness`, filter lookup via `?filter=externalId eq "..."` and `?filter=userName eq "..."`
4. **Group Provisioning**: `POST /scim/v2/Groups`, `PATCH /scim/v2/Groups/{id}` (Entra `Add` op), verify `User.groups` back-reference
5. **Mover**: `PATCH /scim/v2/Users/{id}` (Entra capitalized `Replace` + `emails[type eq "work"].value`), `PATCH /scim/v2/Groups/{id}` (Okta `members[value eq "..."]` removal)
6. **Leaver**: `PATCH /scim/v2/Users/{id}` (`active: false`), re-enable (`active: true`), `DELETE /scim/v2/Users/{id}` (`204 No Content`), verify subsequent `GET` returns `404` and cleanup `DELETE /scim/v2/Groups/{id}`

## Usage

```powershell
.\tests\e2e\scim-provisioning\run-scim-drill.ps1 -BaseUrl http://127.0.0.1:5555 -AdminPassword <password>
```
