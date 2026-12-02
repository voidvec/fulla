-- Migration: V049__par_and_private_key_jwt
-- Purpose: Add RFC 7523 private_key_jwt (client JWKS) and RFC 9126 PAR
--          (pushed authorization request persistence & per-client policy).

ALTER TABLE oauth2_clients
    ADD COLUMN IF NOT EXISTS jwks JSONB,
    ADD COLUMN IF NOT EXISTS require_pushed_authorization_requests BOOLEAN NOT NULL DEFAULT FALSE;

CREATE TABLE IF NOT EXISTS oauth2_pushed_authorization_requests (
    request_uri_hash VARCHAR(64) PRIMARY KEY,
    client_id VARCHAR(255) NOT NULL REFERENCES oauth2_clients(client_id) ON DELETE CASCADE,
    payload_json JSONB NOT NULL,
    expires_at BIGINT NOT NULL,
    consumed BOOLEAN NOT NULL DEFAULT FALSE,
    created_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE INDEX IF NOT EXISTS idx_oauth2_par_expires_at
    ON oauth2_pushed_authorization_requests(expires_at);
CREATE INDEX IF NOT EXISTS idx_oauth2_par_client_id
    ON oauth2_pushed_authorization_requests(client_id);
