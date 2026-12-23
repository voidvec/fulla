#!/usr/bin/env python3
"""Offline tamper-evident audit hash-chain verifier (P3-8 C3).

Verifies an exported JSONL or JSON array of audit_logs rows produced by Fulla's
per-stream SHA-256 hash chain (libs/common/src/observability/AuditChain.cc),
and optionally verifies an RS256-signed external checkpoint anchor.

Usage:
    python3 scripts/ops/verify-audit-chain.py --input audit_stream.jsonl
    python3 scripts/ops/verify-audit-chain.py --input audit_stream.jsonl \
        --checkpoint checkpoint.json --public-key pub.pem
"""

from __future__ import annotations

import argparse
import base64
from datetime import datetime, timezone
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional

GENESIS_HASH = "0" * 64


def _lp(value: str) -> str:
    encoded = value.encode("utf-8")
    return f"{len(encoded)}:{value}|"


def _opt_str(entry: Dict[str, Any], *keys: str, default: str = "") -> str:
    for key in keys:
        if key in entry:
            val = entry[key]
            return default if val is None else str(val)
    return default


def _canonicalize_details(entry: Dict[str, Any]) -> str:
    if "details" in entry:
        raw = entry["details"]
        if raw is None:
            return "{}"
    elif "details_canonical_json" in entry:
        raw = entry["details_canonical_json"]
        if raw is None:
            return ""
    else:
        return ""

    if isinstance(raw, (dict, list, bool, int, float)):
        return json.dumps(raw, separators=(",", ":"), sort_keys=True, ensure_ascii=False)

    text = str(raw)
    if not text:
        return ""
    try:
        parsed = json.loads(text)
        if isinstance(parsed, (dict, list)):
            return json.dumps(parsed, separators=(",", ":"), sort_keys=True, ensure_ascii=False)
    except (ValueError, TypeError):
        pass
    return text


_PG_SHORT_TZ_RE = re.compile(r"([+-]\d{2})$")


def _normalize_timestamp(raw: str) -> str:
    """Normalize PostgreSQL / ISO-8601 timestamps to second-precision UTC Z."""
    if not raw:
        return ""
    candidate = raw.strip()
    if candidate.endswith("Z"):
        candidate = candidate[:-1] + "+00:00"
    else:
        candidate = _PG_SHORT_TZ_RE.sub(r"\1:00", candidate)
    try:
        dt = datetime.fromisoformat(candidate)
    except ValueError:
        return raw
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    else:
        dt = dt.astimezone(timezone.utc)
    return dt.replace(microsecond=0).strftime("%Y-%m-%dT%H:%M:%SZ")


def compute_event_hash(entry: Dict[str, Any]) -> str:
    canonical = (
        _lp("fulla-audit-chain-v1")
        + _lp(_opt_str(entry, "chain_stream_id", "stream_id"))
        + _lp(_opt_str(entry, "chain_sequence", "sequence", default="0"))
        + _lp(_opt_str(entry, "request_id", "event_id"))
        + _lp(_normalize_timestamp(_opt_str(entry, "timestamp", "timestamp_iso")))
        + _lp(_opt_str(entry, "actor_id"))
        + _lp(_opt_str(entry, "action"))
        + _lp(_opt_str(entry, "target_type"))
        + _lp(_opt_str(entry, "target_id"))
        + _lp(_opt_str(entry, "outcome"))
        + _lp(_canonicalize_details(entry))
        + _lp(_opt_str(entry, "chain_prev_hash", "prev_hash"))
    )
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def canonical_checkpoint_payload(cp: Dict[str, Any]) -> bytes:
    payload = (
        _lp("fulla-audit-checkpoint-v1")
        + _lp(str(cp["stream_id"]))
        + _lp(str(cp["up_to_sequence"]))
        + _lp(str(cp["head_hash"]))
        + _lp(str(cp["created_at"]))
        + _lp(str(cp["key_id"]))
    )
    return payload.encode("utf-8")


def verify_checkpoint_rs256(cp: Dict[str, Any], public_key_pem: bytes) -> bool:
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import padding, rsa
    except ImportError as exc:
        raise RuntimeError(
            "checkpoint signature verification requires the 'cryptography' Python package"
        ) from exc

    pub = serialization.load_pem_public_key(public_key_pem)
    if not isinstance(pub, rsa.RSAPublicKey) or pub.key_size < 2048:
        return False

    sig_b64 = str(cp.get("signature_b64url", ""))
    pad = "=" * ((4 - len(sig_b64) % 4) % 4)
    sig = base64.urlsafe_b64decode(sig_b64 + pad)
    try:
        pub.verify(sig, canonical_checkpoint_payload(cp), padding.PKCS1v15(), hashes.SHA256())
        return True
    except Exception:
        return False


def load_entries(path: Path) -> List[Dict[str, Any]]:
    text = path.read_text(encoding="utf-8").strip()
    if not text:
        return []
    if text.startswith("["):
        data = json.loads(text)
        if not isinstance(data, list):
            raise ValueError("JSON root must be an array of audit entries")
        return data
    return [json.loads(line) for line in text.splitlines() if line.strip()]


def verify_stream(
    entries: List[Dict[str, Any]],
    checkpoint: Optional[Dict[str, Any]] = None,
    public_key_pem: Optional[bytes] = None,
    allow_window: bool = False,
) -> None:
    if checkpoint is not None:
        if allow_window:
            raise ValueError("--checkpoint cannot be combined with --allow-window")
        if not public_key_pem:
            raise ValueError("checkpoint provided without --public-key (fail-closed)")
        if not verify_checkpoint_rs256(checkpoint, public_key_pem):
            raise ValueError("checkpoint RS256 signature verification failed")

    if not entries:
        if checkpoint and int(checkpoint.get("up_to_sequence", 0)) > 0:
            raise ValueError("tail truncation: stream is empty but checkpoint expects entries")
        return

    stream_id = str(entries[0].get("chain_stream_id", entries[0].get("stream_id", "")))
    if not stream_id:
        raise ValueError("entry 0 has empty stream_id")

    first_seq = int(entries[0].get("chain_sequence", entries[0].get("sequence", 0)))
    if allow_window:
        if first_seq < 1:
            raise ValueError(f"invalid starting sequence in window: {first_seq}")
        expected_prev = str(entries[0].get("chain_prev_hash", entries[0].get("prev_hash", "")))
        expected_seq = first_seq
    else:
        expected_prev = GENESIS_HASH
        expected_seq = 1

    for idx, entry in enumerate(entries):
        cur_stream = str(entry.get("chain_stream_id", entry.get("stream_id", "")))
        cur_seq = int(entry.get("chain_sequence", entry.get("sequence", 0)))
        cur_prev = str(entry.get("chain_prev_hash", entry.get("prev_hash", "")))
        cur_hash = str(entry.get("chain_event_hash", entry.get("event_hash", "")))

        if cur_stream != stream_id:
            raise ValueError(f"cross-stream mixing at index {idx}: {cur_stream!r} != {stream_id!r}")
        if cur_seq != expected_seq:
            raise ValueError(f"sequence gap/reorder at index {idx}: expected {expected_seq}, got {cur_seq}")
        if cur_prev != expected_prev:
            raise ValueError(f"prev_hash mismatch at index {idx}")
        recomputed = compute_event_hash(entry)
        if cur_hash != recomputed:
            raise ValueError(f"event_hash tamper detected at index {idx}")

        expected_prev = cur_hash
        expected_seq += 1

    if checkpoint is not None:
        if str(checkpoint["stream_id"]) != stream_id:
            raise ValueError("checkpoint stream_id mismatch")
        up_to = int(checkpoint["up_to_sequence"])
        if up_to <= 0 or up_to > len(entries):
            raise ValueError(f"tail truncation detected: len={len(entries)} < checkpoint={up_to}")
        anchored_hash = str(
            entries[up_to - 1].get("chain_event_hash", entries[up_to - 1].get("event_hash", ""))
        )
        if anchored_hash != str(checkpoint["head_hash"]):
            raise ValueError(f"checkpoint head_hash mismatch at sequence {up_to}")


def verify_grouped_streams(
    entries: List[Dict[str, Any]],
    allow_window: bool = False,
) -> int:
    grouped: Dict[str, List[Dict[str, Any]]] = {}
    for idx, entry in enumerate(entries):
        stream_id = str(entry.get("chain_stream_id", entry.get("stream_id", "")))
        if not stream_id:
            raise ValueError(f"entry {idx} has empty stream_id")
        grouped.setdefault(stream_id, []).append(entry)
    for stream_id, stream_entries in grouped.items():
        stream_entries.sort(key=lambda e: int(e.get("chain_sequence", e.get("sequence", 0))))
        try:
            verify_stream(stream_entries, allow_window=allow_window)
        except ValueError as exc:
            raise ValueError(f"stream {stream_id!r}: {exc}") from exc
    return len(grouped)


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify Fulla tamper-evident audit hash chain.")
    parser.add_argument("--input", required=True, type=Path, help="JSONL or JSON array of audit rows")
    parser.add_argument("--checkpoint", type=Path, default=None, help="Optional signed checkpoint JSON")
    parser.add_argument("--public-key", type=Path, default=None, help="RSA public key PEM for checkpoint")
    parser.add_argument(
        "--group-by-stream",
        action="store_true",
        help="Group multi-replica exports by stream_id and verify each stream independently",
    )
    parser.add_argument(
        "--allow-window",
        action="store_true",
        help="Allow windowed exports whose starting sequence is > 1",
    )
    args = parser.parse_args()

    try:
        entries = load_entries(args.input)
        cp = json.loads(args.checkpoint.read_text(encoding="utf-8")) if args.checkpoint else None
        pub = args.public_key.read_bytes() if args.public_key else None
        if args.group_by_stream:
            if cp is not None:
                raise ValueError("--checkpoint requires a single-stream export (omit --group-by-stream)")
            stream_count = verify_grouped_streams(entries, allow_window=args.allow_window)
            print(f"[PASS] Verified {len(entries)} audit chain entries across {stream_count} stream(s).")
            return 0
        verify_stream(entries, cp, pub, allow_window=args.allow_window)
    except Exception as exc:
        print(f"[FAIL] {exc}", file=sys.stderr)
        return 1

    print(f"[PASS] Verified {len(entries)} audit chain entries cleanly.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
