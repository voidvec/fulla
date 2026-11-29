-- P2-2b: Webhook subscriptions and delivery tracking.
--
-- webhook_subscriptions stores registered HTTPS webhook endpoints, HMAC-SHA256
-- signing secrets (generated server-side), event filters (JSON array of names
-- from audit_events::kAllEvents; empty array = subscribe to all events), and
-- enablement state.
--
-- webhook_deliveries stores per-delivery attempt state for asynchronous
-- dispatch and exponential-backoff retries (1m / 5m / 30m, dead after 3
-- retries).
--
-- Idempotent (CREATE TABLE IF NOT EXISTS / CREATE INDEX IF NOT EXISTS):
-- db-reset replays the whole chain, and SchemaManager::migrate runs inside a
-- single transaction (no CONCURRENTLY).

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
        status IN ('pending', 'delivered', 'dead')
    )
);

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_due
    ON webhook_deliveries (next_attempt_at) WHERE status = 'pending';

CREATE INDEX IF NOT EXISTS idx_webhook_deliveries_subscription
    ON webhook_deliveries (subscription_id, created_at DESC);

COMMENT ON TABLE webhook_subscriptions IS
    'P2-2b webhook subscriptions for audit events (HTTPS + HMAC-SHA256)';
COMMENT ON COLUMN webhook_subscriptions.events IS
    'JSON array of audit_events::kAllEvents names; empty [] subscribes to all events';
COMMENT ON TABLE webhook_deliveries IS
    'P2-2b webhook delivery log and retry schedule (1m/5m/30m, dead after 3 retries)';
