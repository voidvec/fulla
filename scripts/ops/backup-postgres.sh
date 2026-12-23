#!/usr/bin/env bash
# Fulla P3-5 H2: Out-of-process logical PostgreSQL backup script.
#
# Produces a compressed pg_dump custom-format archive (-Fc), SHA256SUMS, and
# backup-manifest.json. Supports optional modern AEAD client encryption via `age`
# (never bare `openssl enc`) and upload to S3 / MinIO with server-side encryption.
#
# Note: Logical pg_dump snapshots are NOT continuous WAL/PITR archives.
# Bucket creation and IAM policies are managed out-of-band by the operator.

set -euo pipefail
umask 077

usage() {
  cat <<'EOF'
Usage: backup-postgres.sh [options]

Options:
  --output-dir DIR          Write backup bundle to local directory (default: temp dir)
  --s3-bucket BUCKET        Upload bundle to s3://BUCKET/<prefix>/<timestamp>/
  --s3-prefix PREFIX        S3 key prefix (default: fulla-backups)
  --s3-endpoint-url URL     Custom S3/MinIO endpoint URL
  --sse MODE                S3 server-side encryption: AES256 | aws:kms | "" (default: AES256)
  --sse-kms-key-id ID       KMS key ID when --sse aws:kms
  --age-recipient PUBKEY    Optional age recipient public key for client-side AEAD encryption
  --retention-count N       Retain newest N timestamped prefixes in S3 (0 = disabled)
  -h, --help                Show this help

Environment variables:
  PGHOST, PGPORT, PGUSER, PGDATABASE, PGPASSWORD (standard libpq; never logged)
  AWS_ACCESS_KEY_ID, AWS_SECRET_ACCESS_KEY, AWS_DEFAULT_REGION (for S3 upload)
EOF
}

OUTPUT_DIR=""
S3_BUCKET="${BACKUP_S3_BUCKET:-}"
S3_PREFIX="${BACKUP_S3_PREFIX:-fulla-backups}"
S3_ENDPOINT_URL="${BACKUP_S3_ENDPOINT_URL:-}"
S3_SSE="${BACKUP_S3_SSE:-AES256}"
S3_SSE_KMS_KEY_ID="${BACKUP_S3_SSE_KMS_KEY_ID:-}"
AGE_RECIPIENT="${BACKUP_AGE_RECIPIENT:-}"
RETENTION_COUNT="${BACKUP_RETENTION_COUNT:-0}"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --output-dir) OUTPUT_DIR="$2"; shift 2 ;;
    --s3-bucket) S3_BUCKET="$2"; shift 2 ;;
    --s3-prefix) S3_PREFIX="$2"; shift 2 ;;
    --s3-endpoint-url) S3_ENDPOINT_URL="$2"; shift 2 ;;
    --sse) S3_SSE="$2"; shift 2 ;;
    --sse-kms-key-id) S3_SSE_KMS_KEY_ID="$2"; shift 2 ;;
    --age-recipient) AGE_RECIPIENT="$2"; shift 2 ;;
    --retention-count) RETENTION_COUNT="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

: "${PGHOST:?PGHOST is required}"
: "${PGUSER:?PGUSER is required}"
: "${PGDATABASE:?PGDATABASE is required}"
PGPORT="${PGPORT:-5432}"

command -v pg_dump >/dev/null 2>&1 || { echo "ERROR: pg_dump not found" >&2; exit 1; }
command -v psql >/dev/null 2>&1 || { echo "ERROR: psql not found" >&2; exit 1; }
if [[ -n "${AGE_RECIPIENT}" ]]; then
  command -v age >/dev/null 2>&1 || { echo "ERROR: age CLI not found for --age-recipient" >&2; exit 1; }
fi
if [[ -n "${S3_BUCKET}" ]]; then
  command -v aws >/dev/null 2>&1 || { echo "ERROR: aws CLI not found for S3 upload" >&2; exit 1; }
fi

TS="$(date -u +%Y%m%dT%H%M%SZ)"
CLEANUP_TEMP=0
if [[ -n "${OUTPUT_DIR}" ]]; then
  WORK="${OUTPUT_DIR%/}/${TS}"
  mkdir -p "${WORK}"
else
  WORK="$(mktemp -d "${TMPDIR:-/tmp}/fulla-backup-${TS}-XXXXXX")"
  CLEANUP_TEMP=1
  trap 'rm -rf "${WORK}"' EXIT
fi

DUMP_FILE="${WORK}/fulla-${TS}.dump"
START_EPOCH="$(date +%s)"

echo "[backup] Starting logical pg_dump (-Fc) of database '${PGDATABASE}' on ${PGHOST}:${PGPORT}..."
pg_dump \
  --format=custom \
  --no-owner \
  --no-privileges \
  --compress=6 \
  -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${PGDATABASE}" \
  -f "${DUMP_FILE}"

SCHEMA_VER="$(psql -h "${PGHOST}" -p "${PGPORT}" -U "${PGUSER}" -d "${PGDATABASE}" -tAc \
  "SELECT COALESCE(MAX(version)::text, 'unknown') FROM schema_migrations;" 2>/dev/null | tr -d '[:space:]' || echo "unknown")"

ARTIFACT="${DUMP_FILE}"
ENCRYPTION_DESC="none"
if [[ -n "${S3_BUCKET}" && -n "${S3_SSE}" ]]; then
  ENCRYPTION_DESC="s3-sse:${S3_SSE}"
fi

if [[ -n "${AGE_RECIPIENT}" ]]; then
  ENC_FILE="${DUMP_FILE}.age"
  age -r "${AGE_RECIPIENT}" -o "${ENC_FILE}" "${DUMP_FILE}"
  rm -f "${DUMP_FILE}"
  ARTIFACT="${ENC_FILE}"
  if [[ "${ENCRYPTION_DESC}" == "none" ]]; then
    ENCRYPTION_DESC="age"
  else
    ENCRYPTION_DESC="${ENCRYPTION_DESC}+age"
  fi
fi

ARTIFACT_NAME="$(basename "${ARTIFACT}")"
if command -v sha256sum >/dev/null 2>&1; then
  (cd "${WORK}" && sha256sum "${ARTIFACT_NAME}" > SHA256SUMS)
elif command -v shasum >/dev/null 2>&1; then
  (cd "${WORK}" && shasum -a 256 "${ARTIFACT_NAME}" > SHA256SUMS)
else
  echo "ERROR: neither sha256sum nor shasum found" >&2
  exit 1
fi

SHA256_VAL="$(awk '{print $1}' "${WORK}/SHA256SUMS")"
SIZE_BYTES="$(wc -c < "${ARTIFACT}" | tr -d '[:space:]')"
END_EPOCH="$(date +%s)"
DURATION_SEC="$((END_EPOCH - START_EPOCH))"

cat > "${WORK}/backup-manifest.json" <<EOF
{
  "timestamp_utc": "${TS}",
  "database": "${PGDATABASE}",
  "schema_version": "${SCHEMA_VER}",
  "format": "pg_dump_custom",
  "encryption": "${ENCRYPTION_DESC}",
  "artifact": "${ARTIFACT_NAME}",
  "size_bytes": ${SIZE_BYTES},
  "sha256": "${SHA256_VAL}",
  "duration_seconds": ${DURATION_SEC}
}
EOF

# Include backup-manifest.json in SHA256SUMS so manifest tampering is also detected (#560).
if command -v sha256sum >/dev/null 2>&1; then
  (cd "${WORK}" && sha256sum backup-manifest.json >> SHA256SUMS)
else
  (cd "${WORK}" && shasum -a 256 backup-manifest.json >> SHA256SUMS)
fi

echo "[backup] Bundle created at ${WORK} (schema=${SCHEMA_VER}, size=${SIZE_BYTES}B, sha256=${SHA256_VAL:0:16}..., elapsed=${DURATION_SEC}s)"

if [[ -n "${S3_BUCKET}" ]]; then
  AWS_ARGS=()
  [[ -n "${S3_ENDPOINT_URL}" ]] && AWS_ARGS+=(--endpoint-url "${S3_ENDPOINT_URL}")
  SSE_ARGS=()
  if [[ "${S3_SSE}" == "aws:kms" && -n "${S3_SSE_KMS_KEY_ID}" ]]; then
    SSE_ARGS=(--sse aws:kms --sse-kms-key-id "${S3_SSE_KMS_KEY_ID}")
  elif [[ -n "${S3_SSE}" ]]; then
    SSE_ARGS=(--sse "${S3_SSE}")
  fi

  DEST="s3://${S3_BUCKET}/${S3_PREFIX%/}/${TS}"
  aws "${AWS_ARGS[@]}" s3 cp "${ARTIFACT}" "${DEST}/${ARTIFACT_NAME}" "${SSE_ARGS[@]}"
  aws "${AWS_ARGS[@]}" s3 cp "${WORK}/SHA256SUMS" "${DEST}/SHA256SUMS" "${SSE_ARGS[@]}"
  aws "${AWS_ARGS[@]}" s3 cp "${WORK}/backup-manifest.json" "${DEST}/backup-manifest.json" "${SSE_ARGS[@]}"
  echo "[backup] Uploaded to ${DEST}"

  if [[ "${RETENTION_COUNT}" =~ ^[0-9]+$ && "${RETENTION_COUNT}" -gt 0 ]]; then
    mapfile -t PREFIXES < <(
      aws "${AWS_ARGS[@]}" s3 ls "s3://${S3_BUCKET}/${S3_PREFIX%/}/" \
        | awk '$1 == "PRE" { gsub("/", "", $2); print $2 }' \
        | grep -E '^[0-9]{8}T[0-9]{6}Z$' \
        | sort
    )
    TOTAL="${#PREFIXES[@]}"
    if [[ "${TOTAL}" -gt "${RETENTION_COUNT}" ]]; then
      PRUNE_N="$((TOTAL - RETENTION_COUNT))"
      for ((i = 0; i < PRUNE_N; i++)); do
        OLD_TS="${PREFIXES[$i]}"
        echo "[backup] Pruning expired backup prefix: s3://${S3_BUCKET}/${S3_PREFIX%/}/${OLD_TS}/"
        aws "${AWS_ARGS[@]}" s3 rm --recursive "s3://${S3_BUCKET}/${S3_PREFIX%/}/${OLD_TS}/"
      done
    fi
  fi
fi

if [[ "${CLEANUP_TEMP}" -eq 0 ]]; then
  echo "[backup] Local backup retained at: ${WORK}"
fi
