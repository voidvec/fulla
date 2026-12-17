-- Migration: V055__compliance_encryption_audit_chain
-- Purpose: P3-8 Compliance Persistence Integration (C2 + C3).
--          1. Widen users.mfa_secret from VARCHAR(64) to TEXT so AES-256-GCM
--             envelopes (enc:v1:<kid>:<base64url>, >= 89 chars) fit cleanly.
--          2. Add users.email_blind_index VARCHAR(64) with partial index for
--             deterministic HMAC-SHA256 email lookups.
--          3. Add per-stream tamper-evident hash-chain columns to audit_logs
--             and create audit_chain_checkpoints for RS256 signed anchors.

ALTER TABLE users
    ALTER COLUMN mfa_secret TYPE TEXT;

ALTER TABLE users
    ADD COLUMN IF NOT EXISTS email_blind_index VARCHAR(64) NULL;

CREATE INDEX IF NOT EXISTS idx_users_email_blind_index
    ON users (email_blind_index)
    WHERE email_blind_index IS NOT NULL;

ALTER TABLE audit_logs
    ADD COLUMN IF NOT EXISTS chain_stream_id VARCHAR(64) NULL,
    ADD COLUMN IF NOT EXISTS chain_sequence BIGINT NULL,
    ADD COLUMN IF NOT EXISTS chain_prev_hash VARCHAR(64) NULL,
    ADD COLUMN IF NOT EXISTS chain_event_hash VARCHAR(64) NULL;

CREATE TABLE IF NOT EXISTS audit_chain_checkpoints (
    id               BIGSERIAL PRIMARY KEY,
    stream_id        VARCHAR(64)  NOT NULL,
    up_to_sequence   BIGINT       NOT NULL CHECK (up_to_sequence > 0),
    head_hash        VARCHAR(64)  NOT NULL,
    key_id           VARCHAR(128) NOT NULL,
    signature_b64url TEXT         NOT NULL,
    created_at       TIMESTAMPTZ  NOT NULL DEFAULT NOW(),
    UNIQUE (stream_id, up_to_sequence)
);
