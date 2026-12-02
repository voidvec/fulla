#!/usr/bin/env bash
# P2-4b: Two-replica + nginx (non-sticky round-robin) E2E smoke runner.
#
# Boots two fulla-server instances (ports 5556 / 5557) sharing Postgres, Redis
# (FULLA_SHARED_STATE_BACKEND=redis), and an ephemeral RSA signing key, places a
# real non-sticky nginx round-robin reverse proxy in front on port 5555, and
# runs tests/e2e/multi-replica/smoke.py against the proxy.
#
# Usage (dedicated infrastructure and explicit data-loss acknowledgement required):
#   PG_CONTAINER=fulla-multi-replica-e2e-pg \
#   PG_DATABASE=fulla_multi_replica_e2e \
#   REDIS_CONTAINER=fulla-multi-replica-e2e-redis REDIS_DB=1 \
#   MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE='DROP DATABASE fulla_multi_replica_e2e ON fulla-multi-replica-e2e-pg; FLUSHDB 1 ON fulla-multi-replica-e2e-redis' \
#     bash tests/e2e/multi-replica/run-e2e.sh
#
# Validate the scope without starting containers or touching data:
#   bash tests/e2e/multi-replica/run-e2e.sh --validate

set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
cd "$REPO_ROOT"

# No shared-development defaults: these values must identify disposable E2E scope.
PG_CONTAINER="${PG_CONTAINER:-}"
PG_DATABASE="${PG_DATABASE:-}"
PG_PORT="${PG_PORT:-55432}"
REDIS_CONTAINER="${REDIS_CONTAINER:-}"
REDIS_DB="${REDIS_DB:-}"
REDIS_PORT="${REDIS_PORT:-56379}"
REDIS_PASS="${REDIS_PASS:-123456}"
DESTRUCTIVE_CONFIRM="${MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE:-}"
NGINX_CONTAINER="${NGINX_CONTAINER:-fulla-nginx-e2e}"
NGINX_IMAGE="${NGINX_IMAGE:-nginx:stable-alpine}"
NGINX_PORT="${NGINX_PORT:-5555}"
REPLICA1_PORT="${REPLICA1_PORT:-5556}"
REPLICA2_PORT="${REPLICA2_PORT:-5557}"
RL_MAX_FAILURES="${FULLA_RATE_LIMIT_MAX_FAILURES:-4}"

scope_fail() {
  printf '\033[1;31m[multi-replica-e2e][FAIL]\033[0m %s\n' "$*" >&2
  printf '%s\n' \
    "Refusing destructive setup. Use only containers dedicated to this E2E run and set:" \
    "  PG_CONTAINER=<dedicated-postgres-container>" \
    "  PG_DATABASE=fulla_multi_replica_e2e[_<ci-suffix>]" \
    "  REDIS_CONTAINER=<dedicated-redis-container>" \
    "  REDIS_DB=<1-15>" \
    "  MULTI_REPLICA_E2E_CONFIRM_DESTRUCTIVE='DROP DATABASE <PG_DATABASE> ON <PG_CONTAINER>; FLUSHDB <REDIS_DB> ON <REDIS_CONTAINER>'" \
    "The confirmation must exactly name the database/container and Redis DB to be destroyed." \
    "See tests/e2e/multi-replica/README.md for a complete invocation." >&2
  exit 1
}

validate_destructive_scope() {
  [[ -n "$PG_CONTAINER" ]] || scope_fail "PG_CONTAINER is required"
  [[ -n "$REDIS_CONTAINER" ]] || scope_fail "REDIS_CONTAINER is required"
  [[ "$PG_CONTAINER" =~ ^[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] \
    || scope_fail "PG_CONTAINER is not a valid Docker container name: $PG_CONTAINER"
  [[ "$REDIS_CONTAINER" =~ ^[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] \
    || scope_fail "REDIS_CONTAINER is not a valid Docker container name: $REDIS_CONTAINER"
  [[ "$PG_DATABASE" =~ ^fulla_multi_replica_e2e(_[a-z0-9]+)*$ ]] \
    || scope_fail "PG_DATABASE must use the reserved fulla_multi_replica_e2e[_<suffix>] namespace"
  [[ "$REDIS_DB" =~ ^([1-9]|1[0-5])$ ]] \
    || scope_fail "REDIS_DB must be a dedicated logical DB from 1 to 15 (DB 0 is never flushed)"

  local expected="DROP DATABASE $PG_DATABASE ON $PG_CONTAINER; FLUSHDB $REDIS_DB ON $REDIS_CONTAINER"
  [[ "$DESTRUCTIVE_CONFIRM" == "$expected" ]] \
    || scope_fail "destructive confirmation does not match the requested scope; expected: $expected"
}

if [[ "${1:-}" == "--validate" ]]; then
  validate_destructive_scope
  printf '[multi-replica-e2e] scope validated; no containers or data were touched\n'
  exit 0
fi
if [[ "$#" -ne 0 ]]; then
  printf 'Usage: bash tests/e2e/multi-replica/run-e2e.sh [--validate]\n' >&2
  exit 2
fi
validate_destructive_scope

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
die()  { fail "$@"; dump_diagnostics; cleanup; exit 1; }

# Return 0 if nothing is listening on the given TCP port (loopback).
port_free() {
  local port="$1"
  if command -v python3 >/dev/null 2>&1; then
    python3 - "$port" <<'PY'
import socket, sys
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
try:
    s.bind(("127.0.0.1", int(sys.argv[1])))
except OSError:
    sys.exit(1)
finally:
    s.close()
sys.exit(0)
PY
    return $?
  fi
  ! curl -fsS "http://127.0.0.1:$port/" >/dev/null 2>&1
}

pick_free_port() {
  local start="$1"
  local port="$start"
  for _ in $(seq 1 50); do
    if port_free "$port"; then printf '%s' "$port"; return 0; fi
    port=$((port + 1))
  done
  printf '%s' "$start"
}

# Preserve nginx/container evidence before cleanup tears it down.
dump_diagnostics() {
  if [[ -n "${WORK:-}" && -d "$WORK" ]]; then
    log "diagnostics: work dir $WORK"
    for r in replica1 replica2; do
      [[ -f "$WORK/$r/server.log" ]] && { echo "--- $r server.log (tail) ---" >&2; tail -n 40 "$WORK/$r/server.log" >&2; }
    done
    [[ -f "$WORK/nginx.log" ]] && { echo "--- nginx.log (tail) ---" >&2; tail -n 40 "$WORK/nginx.log" >&2; }
    [[ -f "$WORK/access.log" ]] && { echo "--- access.log (tail) ---" >&2; tail -n 20 "$WORK/access.log" >&2; }
  fi
  if command -v docker >/dev/null 2>&1 && docker inspect "$NGINX_CONTAINER" >/dev/null 2>&1; then
    echo "--- docker logs $NGINX_CONTAINER ---" >&2
    docker logs --tail 60 "$NGINX_CONTAINER" >&2 2>&1 || true
    echo "--- docker inspect (State/Mounts/NetworkSettings) ---" >&2
    docker inspect --format '{{json .State}} {{json .Mounts}} {{json .NetworkSettings.Ports}}' "$NGINX_CONTAINER" >&2 2>&1 || true
  fi
}

cleanup() {
  for pid in "$REPLICA1_PID" "$REPLICA2_PID" "$NGINX_PID"; do
    if [[ -n "$pid" ]]; then
      kill "$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
    fi
  done
  if [[ -z "${KEEP_STACK:-}" ]]; then
    docker rm -f "$NGINX_CONTAINER" >/dev/null 2>&1 || true
    rm -rf "$WORK"
  else
    log "KEEP_STACK: logs kept in $WORK (nginx container $NGINX_CONTAINER left running)"
  fi
}
trap cleanup EXIT

ensure_infra() {
  docker exec "$PG_CONTAINER" pg_isready -U fulla_user -d postgres >/dev/null 2>&1 \
    || die "postgres container $PG_CONTAINER not reachable"
  docker exec "$REDIS_CONTAINER" redis-cli -a "$REDIS_PASS" -n "$REDIS_DB" ping >/dev/null 2>&1 \
    || die "redis container $REDIS_CONTAINER DB $REDIS_DB not reachable"

  # PG_DATABASE is restricted to the reserved E2E namespace above, so it is safe
  # to quote as an identifier. Redis FLUSHDB is scoped to the nonzero REDIS_DB.
  if ! docker exec -i "$PG_CONTAINER" psql -U fulla_user -d postgres -q -v ON_ERROR_STOP=1 >/dev/null 2>&1 <<SQL
DROP DATABASE IF EXISTS "$PG_DATABASE";
CREATE DATABASE "$PG_DATABASE";
SQL
  then
    die "recreate dedicated database $PG_DATABASE failed on $PG_CONTAINER"
  fi
  for f in apps/server/migrations/V*.sql apps/server/seed/*.sql; do
    docker exec -i "$PG_CONTAINER" psql -U fulla_user -d "$PG_DATABASE" -q -v ON_ERROR_STOP=1 < "$f" >/dev/null 2>&1 \
      || die "apply failed: $f"
  done
  docker exec "$REDIS_CONTAINER" redis-cli -a "$REDIS_PASS" -n "$REDIS_DB" FLUSHDB >/dev/null 2>&1 \
    || die "redis FLUSHDB failed for dedicated DB $REDIS_DB on $REDIS_CONTAINER"
  log "infra ready (pg:$PG_CONTAINER/$PG_DATABASE redis:$REDIS_CONTAINER/$REDIS_DB)"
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
  python3 - "$dir/config.json" "$port" "$PG_PORT" "$REDIS_PORT" "$REDIS_PASS" "$NGINX_PORT" "$RL_MAX_FAILURES" "$PG_DATABASE" "$REDIS_DB" <<'PY'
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
pg_database = sys.argv[8]
redis_db = int(sys.argv[9])
cfg = json.loads(p.read_text(encoding="utf-8"))
cfg["listeners"][0]["port"] = port
cfg["db_clients"][0]["port"] = pg_port
cfg["db_clients"][0]["dbname"] = pg_database
cfg["redis_clients"][0]["port"] = redis_port
cfg["redis_clients"][0]["passwd"] = redis_pass
cfg["redis_clients"][0]["db"] = redis_db
cc = cfg.setdefault("custom_config", {})
cc["shared_state"] = {"backend": "redis"}
cc.setdefault("session", {})["store"] = "redis"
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
    FULLA_SESSION_STORE=redis \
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

  if command -v nginx >/dev/null 2>&1; then
    # Native nginx: work dir and replicas are reachable as-is on loopback.
    sed \
      -e "s|__WORK_DIR__|$WORK|g" \
      -e "s|__REPLICA1__|127.0.0.1:$REPLICA1_PORT|g" \
      -e "s|__REPLICA2__|127.0.0.1:$REPLICA2_PORT|g" \
      -e "s|__NGINX_PORT__|$NGINX_PORT|g" \
      tests/e2e/multi-replica/nginx.conf.template > "$WORK/nginx.conf"
    nginx -c "$WORK/nginx.conf" -g "daemon off;" > "$WORK/nginx.log" 2>&1 &
    NGINX_PID=$!
  else
    # Docker nginx (bridge network; --network host is unavailable on Docker
    # Desktop 4.34+). The container reaches the host-bound replicas via
    # host.docker.internal, and its work dir is mounted at /work. MSYS path
    # conversion is disabled and bind sources are passed as Windows-style
    # paths so Git Bash does not mangle them.
    local win_work win_conf
    win_work="$(cygpath -m "$WORK")"
    sed \
      -e "s|__WORK_DIR__|/work|g" \
      -e "s|__REPLICA1__|host.docker.internal:$REPLICA1_PORT|g" \
      -e "s|__REPLICA2__|host.docker.internal:$REPLICA2_PORT|g" \
      -e "s|__NGINX_PORT__|$NGINX_PORT|g" \
      tests/e2e/multi-replica/nginx.conf.template > "$WORK/nginx.conf"
    win_conf="$(cygpath -m "$WORK/nginx.conf")"
    docker rm -f "$NGINX_CONTAINER" >/dev/null 2>&1 || true
    MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' docker run -d --name "$NGINX_CONTAINER" \
      -p "127.0.0.1:$NGINX_PORT:$NGINX_PORT" \
      --mount "type=bind,source=$win_conf,target=/etc/nginx/nginx.conf,readonly" \
      --mount "type=bind,source=$win_work,target=/work" \
      "$NGINX_IMAGE" nginx -g "daemon off;" > "$WORK/nginx-run.log" 2>&1
    local rc=$?
    if [[ "$rc" -ne 0 ]]; then
      cat "$WORK/nginx-run.log" >&2 || true
      die "failed to start nginx container (rc=$rc)"
    fi
  fi

  # Require a real proxied response (X-Upstream-Addr), not just any 200 on the
  # port -- a stale non-nginx process could otherwise satisfy a bare health GET.
  for _ in $(seq 1 20); do
    local hdr
    hdr="$(curl -fsS -D - -o /dev/null "http://127.0.0.1:$NGINX_PORT/health" 2>/dev/null)"
    if [[ -n "$hdr" ]] && grep -qi '^X-Upstream-Addr:' <<<"$hdr"; then
      log "nginx non-sticky proxy up on :$NGINX_PORT"
      return 0
    fi
    sleep 1
  done
  die "nginx proxy failed to become reachable on :$NGINX_PORT"
}

# Pick a free proxy port up front: the issuer URL baked into each replica
# config and the smoke driver's FULLA_BASE_URL must agree, and a stale process
# may already hold the default port.
NGINX_PORT="$(pick_free_port "$NGINX_PORT")"
log "using nginx proxy port $NGINX_PORT"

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
  dump_diagnostics
  exit "$rc"
fi
log "P2-4b multi-replica E2E completed cleanly"
