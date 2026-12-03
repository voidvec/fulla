-- Migration: V051__client_assertion_jtis
-- Purpose: Shared Postgres-backed single-use JTI replay protection table for
--          RFC 7523 private_key_jwt assertions (multi-replica fallback when
--          Redis is not configured).

CREATE TABLE IF NOT EXISTS oauth2_client_assertion_jtis (
    client_id VARCHAR(255) NOT NULL,
    jti VARCHAR(255) NOT NULL,
    expires_at BIGINT NOT NULL,
    created_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (client_id, jti)
);

CREATE INDEX IF NOT EXISTS idx_oauth2_client_assertion_jtis_expires_at
    ON oauth2_client_assertion_jtis(expires_at);
