#!/usr/bin/env bash
# export-signatures.sh - Export CLA signature records from the cla-signatures branch.
#
# Usage: scripts/cla/export-signatures.sh [DEST_DIR]
#   DEST_DIR defaults to ./cla-signature-backups. Each run writes a UTC-timestamped
#   subdirectory:
#
#     cla.json      - raw signature record, verbatim from signatures/version1/cla.json
#     signatures.md - human-readable index (who signed, when, which PR/comment)
#     CLA.md        - snapshot of the CLA text the signatures refer to
#     RESTORE.md    - provenance and forward-only restore instructions
#
# The script is read-only against the repository: it fetches origin/cla-signatures
# but never writes to any branch. The branch is append-only (ruleset: no deletion,
# no force-push), so restoration always moves the branch forward - see RESTORE.md.

set -euo pipefail

if ! ROOT="$(git rev-parse --show-toplevel 2>/dev/null)"; then
    echo "error: run this script from inside the repository" >&2
    exit 1
fi
DEST_BASE="${1:-$PWD/cla-signature-backups}"
REF="origin/cla-signatures"
SIGNATURES_PATH="signatures/version1/cla.json"

# Derive "owner/repo" from the origin URL (ssh/https/scp-style) for links.
url="$(git remote get-url origin)"
slug="${url##*/}"
slug="${slug%.git}"
owner_dir="${url%/*}"
owner_dir="${owner_dir##*:}"
owner_dir="${owner_dir##*/}"
SLUG="$owner_dir/$slug"

if ! git fetch origin cla-signatures >/dev/null 2>&1; then
    echo "warn: could not fetch; using the last fetched state of $REF" >&2
fi
if ! git rev-parse --verify --quiet "$REF^{commit}" >/dev/null; then
    echo "error: $REF not found - has the signatures branch been created?" >&2
    exit 1
fi
if ! git cat-file -e "$REF:$SIGNATURES_PATH" 2>/dev/null; then
    echo "error: $SIGNATURES_PATH not found on $REF" >&2
    exit 1
fi

TS="$(date -u +%Y%m%dT%H%M%SZ)"
DEST="$DEST_BASE/$TS"
REF_OID="$(git rev-parse --short "$REF")"
mkdir -p "$DEST"

git show "$REF:$SIGNATURES_PATH" > "$DEST/cla.json"

# Snapshot the CLA text the signatures refer to: prefer the copy on the
# signatures branch, then the default branch, then the working tree.
if ! git show "$REF:CLA.md" > "$DEST/CLA.md" 2>/dev/null; then
    if ! git show origin/master:CLA.md > "$DEST/CLA.md" 2>/dev/null; then
        cp "$ROOT/CLA.md" "$DEST/CLA.md"
    fi
fi

if command -v python >/dev/null 2>&1; then
    python -I - "$DEST" "$SLUG" <<'PY'
import json, pathlib, sys
dest, slug = pathlib.Path(sys.argv[1]), sys.argv[2]
data = json.loads((dest / "cla.json").read_text(encoding="utf-8"))
sigs = data.get("signedContributors")
if not isinstance(sigs, list):
    raise SystemExit("error: unexpected cla.json structure (no signedContributors[])")
rows = []
for s in sigs:
    name = s.get("name", "?")
    at = s.get("created_at", "?")
    no, cid = s.get("pullRequestNo"), s.get("comment_id")
    pr = f"[#{no}](https://github.com/{slug}/pull/{no})" if no else "-"
    link = f"[comment](https://github.com/{slug}/pull/{no}#issuecomment-{cid})" if (no and cid) else "-"
    rows.append(f"| @{name} | {at} | {pr} | {link} |")
lines = [
    "# CLA signatures (backup)",
    "",
    "Source: " + slug + " branch cla-signatures, file signatures/version1/cla.json.",
    "",
    str(len(sigs)) + " signature(s).",
    "",
    "| Account | Signed at | PR | Signature comment |",
    "|---|---|---|---|",
] + rows
(dest / "signatures.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
print(str(len(sigs)) + " signature(s) exported")
PY
else
    echo "warn: python not found - signatures.md skipped (cla.json is still complete)" >&2
fi

# RESTORE.md is generated, not tracked; keep it free of backticks (unquoted
# heredoc below expands $VARS, so any stray ` would execute as a command).
cat > "$DEST/RESTORE.md" <<EOF
# CLA signature backup - $TS

Taken from $SLUG ref $REF at commit $REF_OID.

| File | Contents |
|---|---|
| cla.json | Raw record, verbatim from $SIGNATURES_PATH |
| signatures.md | Readable index (needs python at backup time) |
| CLA.md | Snapshot of the CLA text these signatures refer to |

The cla-signatures branch is append-only (ruleset: no deletion, no
force-push). Restore therefore always moves the branch forward:

    # inspect the backup first
    python -m json.tool cla.json

    # if the record on the branch is damaged or the branch was recreated:
    git fetch origin
    git worktree add ../cla-signatures-restore "$REF_OID"
    cp cla.json "../cla-signatures-restore/$SIGNATURES_PATH"
    git -C ../cla-signatures-restore commit -am "restore CLA signatures from backup $TS"
    git -C ../cla-signatures-restore push origin HEAD:cla-signatures

Only fast-forward pushes are accepted; if the branch head has moved past
$REF_OID, merge or re-apply the records instead of overwriting.
EOF

echo "backup written to $DEST"
ls -1 "$DEST"
