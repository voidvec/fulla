-- P2-2b: Webhook subscriptions, delivery tracking, and webhooks RBAC scopes.
--
-- webhook_subscriptions stores registered HTTPS webhook endpoints, HMAC-SHA256
-- signing secrets (generated server-side), event filters (JSON array of names
-- from audit_events::kAllEvents; empty array = subscribe to all events), and
-- enablement state.
--
-- webhook_deliveries stores per-delivery attempt state for asynchronous
-- dispatch, cross-instance claiming ('delivering'), and exponential-backoff
-- retries (1m / 5m / 30m, dead after 3 retries).
--
-- Note on ON DELETE CASCADE: deleting a subscription removes its
-- webhook_deliveries rows alongside it.
--
-- Idempotent (CREATE TABLE IF NOT EXISTS / CREATE INDEX IF NOT EXISTS /
-- ON CONFLICT DO NOTHING): db-reset replays the whole chain, and
-- SchemaManager::migrate runs inside a single transaction (no CONCURRENTLY).

CREATE TABLE IF NOT EXISTS webhook_subscriptions (
    id SERIAL PRIMARY KEY,
    endpoint_url VARCHAR(1024) NOT NULL,
    secret VARCHAR(128) NOT NULL,
    events JSONB NOT NULL DEFAULT '[]'::jsonb,
    description VARCHAR(256) NOT NULL DEFAULT '',
    enabled BOOLEAN NOT NULL DEFAULT TRUE,
    created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    updated_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    CONSTRAINT webhook_subscriptions_https_url CHECK (
        endpoint_url LIKE 'https://%'
    ),
    CONSTRAINT webhook_subscriptions_events_array CHECK (
        jsonb_typeof(events) = 'array'
    )
);

CREATE INDEX IF NOT EXISTS idx_webhook_subscriptions_enabled
    ON webhook_subscriptions (enabled) WHERE enabled;

CREATE TABLE IF NOT EXISTS webhook_deliveries (
    id BIGSERIAL PRIMARY KEY,
    subscription_id INTEGER NOT NULL
        REFERENCES webhook_subscriptions(id) ON DELETE CASCADE,
    event_action VARCHAR(128) NOT NULL,
    event_id VARCHAR(64) NOT NULL,
    payload JSONB NOT NULL,
    status VARCHAR(16) NOT NULL DEFAULT 'pending',
    attempt_count INTEGER NOT NULL DEFAULT 0,
    last_http_status INTEGER,
    last_error VARCHAR(512),
    next_attempt_at TIMESTAMPTZ,
    created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    updated_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    CONSTRAINT webhook_deliveries_status_valid CHECK (
        status IN ('pending', 'delivering', 'delivered', 'dead')
    )
);

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_due
    ON webhook_deliveries (next_attempt_at)
    WHERE status IN ('pending', 'delivering');

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_retention
    ON webhook_deliveries (updated_at)
    WHERE status IN ('delivered', 'dead');

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_subscription
    ON webhook_deliveries (subscription_id, created_at DESC);

-- Dedicated RBAC scopes & permissions for webhook management (do not reuse
-- roles:read/write, which would let a roles-only admin exfiltrate audit events).
INSERT INTO oauth2_scopes (name, description, description_zh, mapped_role, is_default, requires_admin_role) VALUES
    ('webhooks:read', 'View webhook subscriptions', '查看 Webhook 订阅', 'admin', FALSE, TRUE),
    ('webhooks:write', 'Create, update, rotate secrets, and delete webhook subscriptions', '管理 Webhook 订阅', 'admin', FALSE, TRUE)
ON CONFLICT (name) DO NOTHING;

INSERT INTO permissions (name, description) VALUES
    ('webhooks:read',  'View webhook subscriptions'),
    ('webhooks:write', 'Create, update, rotate secrets, and delete webhook subscriptions')
ON CONFLICT (name) DO NOTHING;

INSERT INTO role_permissions (role_id, permission_id)
SELECT r.id, p.id
FROM roles r, permissions p
WHERE r.name = 'admin'
  AND p.name IN ('webhooks:read', 'webhooks:write')
ON CONFLICT DO NOTHING;

COMMENT ON TABLE webhook_subscriptions IS
    'P2-2b webhook subscriptions for audit events (HTTPS + HMAC-SHA256)';
COMMENT ON COLUMN webhook_subscriptions.events IS
    'JSON array of audit_events::kAllEvents names; empty [] subscribes to all events';
COMMENT ON TABLE webhook_deliveries IS
    'P2-2b webhook delivery log and retry schedule (1m/5m/30m, dead after 3 retries; cascades on subscription deletion)';
