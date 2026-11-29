#!/usr/bin/env bash
# P2-4b: Two-replica + nginx (non-sticky round-robin) E2E smoke runner.
#
# Boots two fulla-server instances (ports 5556 / 5557) sharing Postgres, Redis
# (FULLA_SHARED_STATE_BACKEND=redis), and an ephemeral RSA signing key, places a
# real non-sticky nginx round-robin reverse proxy in front on port 5555, and
# runs tests/e2e/multi-replica/smoke.py against the proxy.
#
# Usage:
#   bash tests/e2e/multi-replica/run-e2e.sh

set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
cd "$REPO_ROOT"

PG_CONTAINER="${PG_CONTAINER:-fulla-model-pg}"
PG_PORT="${PG_PORT:-55432}"
REDIS_CONTAINER="${REDIS_CONTAINER:-fulla-diag-redis}"
REDIS_PORT="${REDIS_PORT:-56379}"
REDIS_PASS="${REDIS_PASS:-123456}"
NGINX_CONTAINER="${NGINX_CONTAINER:-fulla-nginx-e2e}"
NGINX_IMAGE="${NGINX_IMAGE:-nginx:stable-alpine}"
NGINX_PORT="${NGINX_PORT:-5555}"
REPLICA1_PORT="${REPLICA1_PORT:-5556}"
REPLICA2_PORT="${REPLICA2_PORT:-5557}"
RL_MAX_FAILURES="${FULLA_RATE_LIMIT_MAX_FAILURES:-4}"

if [[ -z "${FULLA_SERVER_BIN:-}" ]]; then
  for candidate in build/linux-release/apps/server/fulla-server \
                   build/linux-release/apps/server/Debug/fulla-server \
                   build/windows-msvc/apps/server/Release/fulla-server.exe; do
    if [[ -x "$candidate" ]]; then FULLA_SERVER_BIN="$candidate"; break; fi
  done
fi
if [[ -z "${FULLA_SERVER_BIN:-}" || ! -x "$FULLA_SERVER_BIN" ]]; then
  echo "FAIL: fulla-server binary not found (set FULLA_SERVER_BIN)"; exit 1
fi
FULLA_SERVER_BIN="$(cd "$(dirname "$FULLA_SERVER_BIN")" && pwd)/$(basename "$FULLA_SERVER_BIN")"

WORK="$(mktemp -d /tmp/fulla-multi-replica-e2e.XXXXXX)"
REPLICA1_PID=""
REPLICA2_PID=""
NGINX_PID=""

log()  { printf '\033[1;34m[multi-replica-e2e]\033[0m %s\n' "$*"; }
fail() { printf '\033[1;31m[multi-replica-e2e][FAIL]\033[0m %s\n' "$*" >&2; }
die()  { fail "$@"; cleanup; exit 1; }

cleanup() {
  for pid in "$REPLICA1_PID" "$REPLICA2_PID" "$NGINX_PID"; do
    if [[ -n "$pid" ]]; then
      kill "$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
    fi
  done
  docker rm -f "$NGINX_CONTAINER" >/dev/null 2>&1 || true
  if [[ -z "${KEEP_STACK:-}" ]]; then
    rm -rf "$WORK"
  else
    log "KEEP_STACK: logs kept in $WORK"
  fi
}
trap cleanup EXIT

ensure_infra() {
  docker exec "$PG_CONTAINER" pg_isready -U fulla_user -d fulla_db >/dev/null 2>&1 \
    || die "postgres container $PG_CONTAINER not reachable"
  docker exec "$REDIS_CONTAINER" redis-cli -a "$REDIS_PASS" ping >/dev/null 2>&1 \
    || die "redis container $REDIS_CONTAINER not reachable"

  docker exec -i "$PG_CONTAINER" psql -U fulla_user -d postgres -q \
    -c "DROP DATABASE IF EXISTS fulla_db" -c "CREATE DATABASE fulla_db" >/dev/null 2>&1
  for f in apps/server/migrations/V*.sql apps/server/seed/*.sql; do
    docker exec -i "$PG_CONTAINER" psql -U fulla_user -d fulla_db -q -v ON_ERROR_STOP=1 < "$f" >/dev/null 2>&1 \
      || die "apply failed: $f"
  done
  docker exec "$REDIS_CONTAINER" redis-cli -a "$REDIS_PASS" FLUSHDB >/dev/null 2>&1 \
    || die "redis FLUSHDB failed"
  log "infra ready (pg:$PG_PORT redis:$REDIS_PORT)"
}

generate_signing_key() {
  openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 \
    -out "$WORK/jwt-private.pem" >/dev/null 2>&1 \
    || die "openssl genpkey failed"
  chmod 600 "$WORK/jwt-private.pem"
}

write_replica_config() {
  local dir="$1"
  local port="$2"
  mkdir -p "$dir/logs"
  cp apps/server/config/config.json "$dir/config.json"
  python3 - "$dir/config.json" "$port" "$PG_PORT" "$REDIS_PORT" "$REDIS_PASS" "$NGINX_PORT" "$RL_MAX_FAILURES" <<'PY'
import json, pathlib, sys
p = pathlib.Path(sys.argv[1])
port, pg_port, redis_port, redis_pass, nginx_port, rl_max = (
    int(sys.argv[2]),
    int(sys.argv[3]),
    int(sys.argv[4]),
    sys.argv[5],
    int(sys.argv[6]),
    int(sys.argv[7]),
)
cfg = json.loads(p.read_text(encoding="utf-8"))
cfg["listeners"][0]["port"] = port
cfg["db_clients"][0]["port"] = pg_port
cfg["redis_clients"][0]["port"] = redis_port
cfg["redis_clients"][0]["passwd"] = redis_pass
cc = cfg.setdefault("custom_config", {})
cc["shared_state"] = {"backend": "redis"}
cc.setdefault("oauth2", {})["issuer"] = f"http://127.0.0.1:{nginx_port}"
cc.setdefault("auth", {})["rate_limit"] = {
    "max_failures": rl_max,
    "window_seconds": 60,
}
p.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
PY
}

start_replica() {
  local idx="$1"
  local port="$2"
  local dir="$WORK/replica$idx"
  write_replica_config "$dir" "$port"
  (
    cd "$dir"
    FULLA_JWT_KEY_PATH="$WORK/jwt-private.pem" \
    FULLA_SHARED_STATE_BACKEND=redis \
      "$FULLA_SERVER_BIN" > "$dir/server.log" 2>&1
  ) &
  local pid=$!
  if [[ "$idx" -eq 1 ]]; then REPLICA1_PID="$pid"; else REPLICA2_PID="$pid"; fi

  for _ in $(seq 1 30); do
    curl -fsS "http://127.0.0.1:$port/health" >/dev/null 2>&1 && {
      log "replica $idx up on :$port (pid=$pid)"
      return 0
    }
    sleep 1
  done
  tail -n 50 "$dir/server.log" >&2 || true
  die "replica $idx failed to become healthy on :$port"
}

start_nginx() {
  mkdir -p "$WORK/nginx-client-body" "$WORK/nginx-proxy" "$WORK/nginx-fastcgi" \
           "$WORK/nginx-uwsgi" "$WORK/nginx-scgi"
  sed \
    -e "s|__WORK_DIR__|$WORK|g" \
    -e "s|__REPLICA1__|127.0.0.1:$REPLICA1_PORT|g" \
    -e "s|__REPLICA2__|127.0.0.1:$REPLICA2_PORT|g" \
    -e "s|__NGINX_PORT__|$NGINX_PORT|g" \
    tests/e2e/multi-replica/nginx.conf.template > "$WORK/nginx.conf"

  if command -v nginx >/dev/null 2>&1; then
    nginx -c "$WORK/nginx.conf" -g "daemon off;" > "$WORK/nginx.log" 2>&1 &
    NGINX_PID=$!
  else
    docker rm -f "$NGINX_CONTAINER" >/dev/null 2>&1 || true
    docker run -d --name "$NGINX_CONTAINER" --network host \
      -v "$WORK/nginx.conf:/etc/nginx/nginx.conf:ro" \
      -v "$WORK:$WORK" \
      "$NGINX_IMAGE" nginx -g "daemon off;" >/dev/null 2>&1 \
      || die "failed to start nginx container"
  fi

  for _ in $(seq 1 15); do
    curl -fsS "http://127.0.0.1:$NGINX_PORT/health" >/dev/null 2>&1 && {
      log "nginx non-sticky proxy up on :$NGINX_PORT"
      return 0
    }
    sleep 1
  done
  die "nginx proxy failed to become reachable on :$NGINX_PORT"
}

ensure_infra
generate_signing_key
start_replica 1 "$REPLICA1_PORT"
start_replica 2 "$REPLICA2_PORT"
start_nginx

FULLA_BASE_URL="http://127.0.0.1:$NGINX_PORT" \
FULLA_RATE_LIMIT_MAX_FAILURES="$RL_MAX_FAILURES" \
  python3 tests/e2e/multi-replica/smoke.py
rc=$?
if [[ "$rc" -ne 0 ]]; then
  echo "--- replica1 log ---" >&2; tail -n 80 "$WORK/replica1/server.log" >&2 || true
  echo "--- replica2 log ---" >&2; tail -n 80 "$WORK/replica2/server.log" >&2 || true
  exit "$rc"
fi
log "P2-4b multi-replica E2E completed cleanly"
