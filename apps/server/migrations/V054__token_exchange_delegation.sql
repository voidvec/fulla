-- Migration: V054__token_exchange_delegation
-- Purpose: RFC 8693 Token Exchange (v1.8.0 P3-4 D1 + D2 schema foundation).
--          - Create oauth2_delegation_policies table (fail-closed explicit delegation rules).
--          - Add oauth2_access_tokens.actor_claim (D2 single-hop act claim JSON)
--            and exchanged_from_token_hash (SHA-256 hash of subject token for audit lineage).

CREATE TABLE IF NOT EXISTS oauth2_delegation_policies (
    id                        BIGSERIAL PRIMARY KEY,
    actor_client_id           VARCHAR(255) NOT NULL REFERENCES oauth2_clients(client_id) ON DELETE CASCADE,
    allowed_subject_audiences JSONB        NOT NULL DEFAULT '[]'::jsonb,
    allowed_target_resources  JSONB        NOT NULL DEFAULT '[]'::jsonb,
    allowed_scopes            TEXT         NOT NULL DEFAULT '',
    max_ttl_seconds           INTEGER      NOT NULL DEFAULT 300 CHECK (max_ttl_seconds > 0 AND max_ttl_seconds <= 3600),
    org_id                    INTEGER      NULL REFERENCES organizations(id) ON DELETE CASCADE,
    delegation_mode           VARCHAR(32)  NOT NULL DEFAULT 'delegation' CHECK (delegation_mode IN ('delegation')),
    enabled                   BOOLEAN      NOT NULL DEFAULT TRUE,
    description               TEXT         NOT NULL DEFAULT '',
    created_at                TIMESTAMPTZ  NOT NULL DEFAULT NOW(),
    updated_at                TIMESTAMPTZ  NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_oauth2_delegation_policies_actor
    ON oauth2_delegation_policies (actor_client_id)
    WHERE enabled = TRUE;

ALTER TABLE oauth2_access_tokens
    ADD COLUMN IF NOT EXISTS actor_claim TEXT NULL,
    ADD COLUMN IF NOT EXISTS exchanged_from_token_hash VARCHAR(128) NULL;

CREATE INDEX IF NOT EXISTS idx_oauth2_access_tokens_exchanged_from
    ON oauth2_access_tokens (exchanged_from_token_hash)
    WHERE exchanged_from_token_hash IS NOT NULL;
