-- Migration: V052__rfc8707_resource_binding
-- Purpose: RFC 8707 end-to-end resource indicator binding across clients,
--          authorization codes, device codes, and refresh tokens.
--          Three-state approved_resources semantics:
--            NULL       = legacy pre-R2 grant (unbound)
--            '[]'       = post-R2 grant without explicit resource (client_id default only)
--            '["u",...]'= post-R2 grant bound to explicit normalized absolute URI set

ALTER TABLE oauth2_clients
    ADD COLUMN IF NOT EXISTS allowed_resources JSONB;

ALTER TABLE oauth2_codes
    ADD COLUMN IF NOT EXISTS approved_resources JSONB;

ALTER TABLE oauth2_refresh_tokens
    ADD COLUMN IF NOT EXISTS approved_resources JSONB;

ALTER TABLE oauth2_device_codes
    ADD COLUMN IF NOT EXISTS approved_resources JSONB;
