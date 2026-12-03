-- Migration: V050__scim_provisioning
-- Purpose: P2-6 SCIM 2.0 server (/scim/v2/Users & /scim/v2/Groups).
--   1. Add scim_external_id and updated_at to users.
--   2. Create scim_groups and scim_group_members tables.
--   3. Seed scim:read / scim:write resource scopes and admin RBAC permissions.

ALTER TABLE users
    ADD COLUMN IF NOT EXISTS scim_external_id VARCHAR(255),
    ADD COLUMN IF NOT EXISTS updated_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP;

CREATE UNIQUE INDEX IF NOT EXISTS idx_users_scim_external_id_active
    ON users (scim_external_id)
    WHERE scim_external_id IS NOT NULL AND deleted_at IS NULL;

CREATE TABLE IF NOT EXISTS scim_groups (
    id SERIAL PRIMARY KEY,
    public_id VARCHAR(36) NOT NULL UNIQUE,
    display_name VARCHAR(255) NOT NULL UNIQUE,
    external_id VARCHAR(255),
    org_id INTEGER REFERENCES organizations(id) ON DELETE CASCADE,
    created_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP,
    updated_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE UNIQUE INDEX IF NOT EXISTS idx_scim_groups_external_id
    ON scim_groups (external_id)
    WHERE external_id IS NOT NULL;

CREATE TABLE IF NOT EXISTS scim_group_members (
    id SERIAL PRIMARY KEY,
    group_id INTEGER NOT NULL REFERENCES scim_groups(id) ON DELETE CASCADE,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    created_at TIMESTAMP WITH TIME ZONE NOT NULL DEFAULT CURRENT_TIMESTAMP,
    CONSTRAINT uq_scim_group_members_group_user UNIQUE (group_id, user_id)
);

CREATE INDEX IF NOT EXISTS idx_scim_group_members_user_id
    ON scim_group_members (user_id);

INSERT INTO oauth2_scopes (name, description, description_zh, mapped_role, is_default, requires_admin_role) VALUES
    ('scim:read', 'Read users and groups via SCIM 2.0', 'Read users and groups via SCIM 2.0', 'admin', FALSE, TRUE),
    ('scim:write', 'Provision, update, and deprovision users and groups via SCIM 2.0', 'Provision, update, and deprovision users and groups via SCIM 2.0', 'admin', FALSE, TRUE)
ON CONFLICT (name) DO NOTHING;

INSERT INTO permissions (name, description) VALUES
    ('scim:read', 'Read users and groups via SCIM 2.0'),
    ('scim:write', 'Provision, update, and deprovision users and groups via SCIM 2.0')
ON CONFLICT (name) DO NOTHING;

INSERT INTO role_permissions (role_id, permission_id)
SELECT r.id, p.id
FROM roles r, permissions p
WHERE r.name = 'admin'
  AND p.name IN ('scim:read', 'scim:write')
ON CONFLICT DO NOTHING;

COMMENT ON TABLE scim_groups IS
    'P2-6 SCIM 2.0 directory groups (/scim/v2/Groups)';
COMMENT ON TABLE scim_group_members IS
    'P2-6 SCIM 2.0 group membership join table';
