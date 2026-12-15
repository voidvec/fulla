#!/usr/bin/env bash
# Fulla P3-5 H3: Isolated empty-database PostgreSQL restore & verification drill.
#
# Safety invariants:
#   1. NEVER drops or wipes an existing database, volume, or Redis instance.
#   2. Refuses to restore unless the target database's `public` schema has 0 tables.
#   3. Verifies SHA256SUMS before running pg_restore --single-transaction --exit-on-error.
#   4. Reports verified schema_migrations version, core table row counts, and measured RTO.

set -euo pipefail

usage() {
  cat <<'EOF'
Usage: restore-postgres.sh --target-db DB (--from-dir DIR | --from-s3 S3_URI) [options]

Options:
  --target-db DB            Target EMPTY PostgreSQL database name (required)
  --from-dir DIR            Local backup bundle directory containing SHA256SUMS & dump
  --from-s3 S3_URI          S3 prefix URI (e.g. s3://bucket/fulla-backups/20261215T020000Z)
  --s3-endpoint-url URL     Custom S3/MinIO endpoint URL
  --age-identity FILE       Optional age private identity file for decrypting .dump.age
  -h, --help                Show this help

Environment variables:
  PGHOST, PGPORT, PGUSER, PGPASSWORD (standard libpq; never logged)
EOF
}

TARGET_DB=""
FROM_DIR=""
FROM_S3=""
S3_ENDPOINT_URL="${BACKUP_S3_ENDPOINT_URL:-}"
AGE_IDENTITY="${BACKUP_AGE_IDENTITY_FILE:-}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --target-db) TARGET_DB="$2"; shift 2 ;;
    --from-dir) FROM_DIR="$2"; shift 2 ;;
    --from-s3) FROM_S3="$2"; shift 2 ;;
    --s3-endpoint-url) S3_ENDPOINT_URL="$2"; shift 2 ;;
    --age-identity) AGE_IDENTITY="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

: "${TARGET_DB:?--target-db is required}"
: "${PGHOST:?PGHOST is required}"
: "${PGUSER:?PGUSER is required}"
PGPORT="${PGPORT:-5432}"

if [[ -n "${FROM_DIR}" && -n "${FROM_S3}" ]] || [[ -z "${FROM_DIR}" && -z "${FROM_S3}" ]]; then
  echo "ERROR: specify exactly one of --from-dir or --from-s3" >&2
  exit 2
fi

command -v psql >/dev/null 2>&1 || { echo "ERROR: psql not found" >&2; exit 1; }
command -v pg_restore >/dev/null 2>&1 || { echo "ERROR: pg_restore not found" >&2; exit 1; }

# 1. Verify connectivity and ownership of target database.
DB_OWNER="$(psql -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${TARGET_DB}" -tAc \
  "SELECT pg_catalog.pg_get_userbyid(datdba) FROM pg_catalog.pg_database WHERE datname = current_database();" \
  | tr -d '[:space:]')"
if [[ -z "${DB_OWNER}" ]]; then
  echo "ERROR: unable to inspect target database '${TARGET_DB}'" >&2
  exit 1
fi
echo "[restore] Connected to target database '${TARGET_DB}' (owner=${DB_OWNER}, caller=${PGUSER})"

# 2. Hard safety gate: target database MUST be empty (0 user tables in public schema).
TABLE_COUNT="$(psql -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${TARGET_DB}" -tAc \
  "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = 'public' AND table_type = 'BASE TABLE';" \
  | tr -d '[:space:]')"
if [[ "${TABLE_COUNT}" != "0" ]]; then
  echo "ERROR: refusing to restore into non-empty database '${TARGET_DB}' (${TABLE_COUNT} tables in public schema)." >&2
  echo "       Create an isolated empty database first; this script never drops existing data." >&2
  exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/fulla-restore-XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

if [[ -n "${FROM_S3}" ]]; then
  command -v aws >/dev/null 2>&1 || { echo "ERROR: aws CLI not found for --from-s3" >&2; exit 1; }
  AWS_ARGS=()
  [[ -n "${S3_ENDPOINT_URL}" ]] && AWS_ARGS+=(--endpoint-url "${S3_ENDPOINT_URL}")
  aws "${AWS_ARGS[@]}" s3 cp --recursive "${FROM_S3%/}/" "${WORK}/"
else
  cp -a "${FROM_DIR%/}/." "${WORK}/"
fi

if [[ ! -f "${WORK}/SHA256SUMS" ]]; then
  echo "ERROR: SHA256SUMS missing from backup bundle" >&2
  exit 1
fi

# 3. Verify integrity before touching PostgreSQL.
echo "[restore] Verifying SHA-256 checksums..."
if command -v sha256sum >/dev/null 2>&1; then
  (cd "${WORK}" && sha256sum -c SHA256SUMS)
elif command -v shasum >/dev/null 2>&1; then
  (cd "${WORK}" && shasum -a 256 -c SHA256SUMS)
else
  echo "ERROR: neither sha256sum nor shasum found" >&2
  exit 1
fi

ARTIFACT_NAME="$(awk '{print $2}' "${WORK}/SHA256SUMS" | head -n 1 | sed 's/^\*//')"
DUMP_PATH="${WORK}/${ARTIFACT_NAME}"
if [[ ! -f "${DUMP_PATH}" ]]; then
  echo "ERROR: dump artifact '${ARTIFACT_NAME}' not found" >&2
  exit 1
fi

if [[ "${ARTIFACT_NAME}" == *.age ]]; then
  : "${AGE_IDENTITY:?--age-identity is required to decrypt ${ARTIFACT_NAME}}"
  command -v age >/dev/null 2>&1 || { echo "ERROR: age CLI not found" >&2; exit 1; }
  PLAIN_DUMP="${WORK}/decrypted.dump"
  age -d -i "${AGE_IDENTITY}" -o "${PLAIN_DUMP}" "${DUMP_PATH}"
  DUMP_PATH="${PLAIN_DUMP}"
fi

# 4. Atomic restore into empty target database.
START_EPOCH="$(date +%s)"
echo "[restore] Restoring ${ARTIFACT_NAME} into empty database '${TARGET_DB}'..."
pg_restore \
  --no-owner \
  --no-privileges \
  --exit-on-error \
  --single-transaction \
  -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${TARGET_DB}" \
  "${DUMP_PATH}"
END_EPOCH="$(date +%s)"
RTO_SEC="$((END_EPOCH - START_EPOCH))"

# 5. Post-restore verification of schema & core tables.
SCHEMA_VER="$(psql -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${TARGET_DB}" -tAc \
  "SELECT COALESCE(MAX(version)::text, 'unknown') FROM schema_migrations;" | tr -d '[:space:]')"
ROW_SUMMARY="$(psql -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${TARGET_DB}" -tAc \
  "SELECT 'users=' || (SELECT COUNT(*) FROM users)
       || ' clients=' || (SELECT COUNT(*) FROM oauth2_clients)
       || ' access_tokens=' || (SELECT COUNT(*) FROM oauth2_access_tokens)
       || ' refresh_tokens=' || (SELECT COUNT(*) FROM oauth2_refresh_tokens)
       || ' audit_logs=' || (SELECT COUNT(*) FROM audit_logs);")"

echo "[restore] SUCCESS: database='${TARGET_DB}' schema_version='${SCHEMA_VER}' measured_rto_seconds=${RTO_SEC}"
echo "[restore] Row counts: ${ROW_SUMMARY}"
echo "[restore] IMPORTANT: Point restored replicas at a FRESH/EMPTY Redis namespace to prevent stale cache or revoked-session resurrection."
