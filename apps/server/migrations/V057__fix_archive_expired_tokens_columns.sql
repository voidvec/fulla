-- V057: Fix archive_expired_tokens() column mismatch introduced in V056 (#597)
-- Additive and idempotent: CREATE OR REPLACE FUNCTION only.
--
-- V056 referenced nonexistent columns (created_at, last_used_at). The actual
-- schema of both oauth2_access_tokens and oauth2_access_tokens_archive (after
-- V002 + V036 + V054 + V056 alignment) has issued_at and no last_used_at.

CREATE OR REPLACE FUNCTION archive_expired_tokens(days_old INTEGER DEFAULT 30)
RETURNS INTEGER AS $$
DECLARE
    archived_count INTEGER;
    cutoff_time BIGINT;
BEGIN
    cutoff_time := EXTRACT(EPOCH FROM (CURRENT_TIMESTAMP - (days_old || ' days')::INTERVAL))::BIGINT;

    INSERT INTO oauth2_access_tokens_archive (
        token, client_id, user_id, scope, expires_at, revoked, issued_at,
        issuer, audience, not_before, introspect_count, revoked_at, revoked_by,
        org_id, actor_claim, exchanged_from_token_hash
    )
    SELECT
        token, client_id, user_id, scope, expires_at, revoked, issued_at,
        issuer, audience, not_before, introspect_count, revoked_at, revoked_by,
        org_id, actor_claim, exchanged_from_token_hash
    FROM oauth2_access_tokens
    WHERE expires_at < cutoff_time OR (revoked = true AND revoked_at < cutoff_time)
    ON CONFLICT DO NOTHING;

    GET DIAGNOSTICS archived_count = ROW_COUNT;

    DELETE FROM oauth2_access_tokens
    WHERE expires_at < cutoff_time OR (revoked = true AND revoked_at < cutoff_time);

    RETURN archived_count;
END;
$$ LANGUAGE plpgsql;
