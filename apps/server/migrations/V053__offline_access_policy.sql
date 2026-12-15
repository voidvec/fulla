-- Migration: V053__offline_access_policy
-- Purpose: OIDC Core 1.0 §11 offline_access scope & refresh-token issuance policy.
--          - Seed `offline_access` into oauth2_scopes (EN + zh-CN descriptions).
--          - Add oauth2_clients.offline_access_policy ('legacy' | 'strict', default 'legacy').
--          - Add oauth2_codes.offline_granted BOOLEAN (NULL = legacy pre-R3, FALSE = no RT, TRUE = RT granted).

INSERT INTO oauth2_scopes (name, description, description_zh, is_default, requires_admin_role)
VALUES (
    'offline_access',
    'Maintain offline access to your data when you are not actively using the application',
    '在您未主动使用应用时保持对您数据的离线访问权限',
    FALSE,
    FALSE
)
ON CONFLICT (name) DO NOTHING;

ALTER TABLE oauth2_clients
    ADD COLUMN IF NOT EXISTS offline_access_policy VARCHAR(16) NOT NULL DEFAULT 'legacy'
    CHECK (offline_access_policy IN ('legacy', 'strict'));

ALTER TABLE oauth2_codes
    ADD COLUMN IF NOT EXISTS offline_granted BOOLEAN;
