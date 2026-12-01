-- V048 (P2-5c, roadmap M10/I18 adjacent): system-level invite-only
-- registration.
--
-- registration_invitations stores admin-issued invite codes that gate
-- /api/register when custom_config.registration.invite_only is true. The
-- raw code exists only in the admin response (delivered out-of-band); the
-- table stores the SHA-256 hex of the code -- a database dump cannot be
-- redeemed (the organization-invitation hash-at-rest precedent).
--
--   code_hash    unique; the redemption key.
--   email        optional bound address (normalized, lower-cased): when set,
--                only a registration with exactly that address may redeem.
--   max_uses     1 = single-use (default); N = reusable up to N times.
--   used_count   consumed uses; a conditional UPDATE ... RETURNING (the
--                documented exemption) arbitrates concurrent redemptions.
--   revoked_at   admin revocation; set once.
--   expires_at   hard validity bound checked at redemption.
--
-- created_by follows the organization_invitations precedent (CASCADE on the
-- issuing user). last_used_by stays a PLAIN column: drogon_ctl names its
-- relation helpers after the target table, so two FKs to users would both
-- emit getUsers() and fail to compile -- and the attribution is
-- informational only (resolved from the unique registration address at
-- audit time).
--
-- Idempotent (IF NOT EXISTS): db-reset replays the whole chain and
-- SchemaManager::migrate runs inside a single transaction (no CONCURRENTLY).

CREATE TABLE IF NOT EXISTS registration_invitations (
    id SERIAL PRIMARY KEY,
    code_hash VARCHAR(64) NOT NULL,
    created_by INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    email VARCHAR(254),
    max_uses INTEGER NOT NULL DEFAULT 1,
    used_count INTEGER NOT NULL DEFAULT 0,
    expires_at TIMESTAMPTZ NOT NULL,
    revoked_at TIMESTAMPTZ,
    used_at TIMESTAMPTZ,
    last_used_by INTEGER,
    created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    CONSTRAINT registration_invitations_max_uses CHECK (max_uses >= 1),
    CONSTRAINT registration_invitations_used_count CHECK (used_count >= 0),
    CONSTRAINT uq_registration_invitations_code UNIQUE (code_hash)
);

CREATE INDEX IF NOT EXISTS idx_registration_invitations_open
    ON registration_invitations (expires_at) WHERE revoked_at IS NULL;
