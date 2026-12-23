-- V056: Audit hash-chain stream index, V016 archive schema alignment, and data hygiene (#560 / #562)
-- Additive and idempotent: safe to replay in single-transaction SchemaManager runs.

-- 1. Align oauth2_access_tokens_archive with columns added in V036 and V054,
--    and rewrite archive_expired_tokens() with an explicit column list so future
--    additive columns on oauth2_access_tokens cannot break periodic cleanup.
ALTER TABLE oauth2_access_tokens_archive
    ADD COLUMN IF NOT EXISTS org_id INTEGER,
    ADD COLUMN IF NOT EXISTS actor_claim TEXT,
    ADD COLUMN IF NOT EXISTS exchanged_from_token_hash VARCHAR(64);

CREATE OR REPLACE FUNCTION archive_expired_tokens(days_old INTEGER DEFAULT 30)
RETURNS INTEGER AS $$
DECLARE
    archived_count INTEGER;
    cutoff_time BIGINT;
BEGIN
    cutoff_time := EXTRACT(EPOCH FROM (CURRENT_TIMESTAMP - (days_old || ' days')::INTERVAL))::BIGINT;

    INSERT INTO oauth2_access_tokens_archive (
        token, client_id, user_id, scope, expires_at, created_at,
        revoked, revoked_at, last_used_at, introspect_count,
        org_id, actor_claim, exchanged_from_token_hash
    )
    SELECT
        token, client_id, user_id, scope, expires_at, created_at,
        revoked, revoked_at, last_used_at, introspect_count,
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

-- 2. Index audit_logs per-stream hash chain lookups for offline verification & export (#562).
CREATE INDEX IF NOT EXISTS idx_audit_logs_chain_stream_seq
    ON audit_logs (chain_stream_id, chain_sequence)
    WHERE chain_stream_id IS NOT NULL;

-- 3. Missing foreign-key & partial delivery indexes (#560).
CREATE INDEX IF NOT EXISTS idx_registration_invitations_created_by
    ON registration_invitations (created_by)
    WHERE created_by IS NOT NULL;

CREATE INDEX IF NOT EXISTS idx_scim_groups_org_id
    ON scim_groups (org_id)
    WHERE org_id IS NOT NULL;

CREATE INDEX IF NOT EXISTS idx_delegation_policies_org_id
    ON oauth2_delegation_policies (org_id)
    WHERE org_id IS NOT NULL;

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_delivering_updated
    ON webhook_deliveries (updated_at)
    WHERE status = 'delivering';

-- 4. Idempotent CHECK constraints for invitations and delegation policies (#560).
DO $$
BEGIN
    IF NOT EXISTS (
        SELECT 1 FROM pg_constraint WHERE conname = 'chk_registration_invitations_uses'
    ) THEN
        ALTER TABLE registration_invitations
            ADD CONSTRAINT chk_registration_invitations_uses
            CHECK (used_count <= max_uses) NOT VALID;
    END IF;

    IF NOT EXISTS (
        SELECT 1 FROM pg_constraint WHERE conname = 'chk_delegation_policies_subject_aud_array'
    ) THEN
        ALTER TABLE oauth2_delegation_policies
            ADD CONSTRAINT chk_delegation_policies_subject_aud_array
            CHECK (jsonb_typeof(allowed_subject_audiences) = 'array') NOT VALID;
    END IF;

    IF NOT EXISTS (
        SELECT 1 FROM pg_constraint WHERE conname = 'chk_delegation_policies_target_res_array'
    ) THEN
        ALTER TABLE oauth2_delegation_policies
            ADD CONSTRAINT chk_delegation_policies_target_res_array
            CHECK (jsonb_typeof(allowed_target_resources) = 'array') NOT VALID;
    END IF;
END $$;

-- 5. Fix Chinese scope descriptions for SCIM scopes seeded in V050.
UPDATE oauth2_scopes
SET description_zh = '通过 SCIM 2.0 读取用户与分组'
WHERE name = 'scim:read' AND (description_zh IS NULL OR description_zh = description);

UPDATE oauth2_scopes
SET description_zh = '通过 SCIM 2.0 创建、更新和停用用户与分组'
WHERE name = 'scim:write' AND (description_zh IS NULL OR description_zh = description);
