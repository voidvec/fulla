#!/usr/bin/env python3
"""Validate DR-0.3 machine-readable coroutine migration inventory.

Checks:
  1. JSON schema & required top-level / per-entry fields.
  2. Every listed file exists in the repository.
  3. Every listed DROGON_TEST case name exists in tests/ or libs/*/test/.
  4. Pilot 0 and Pilot 1 entries are present and valid.
  5. Every wave in (W1, W2, W3, W4) is represented.

Usage:
    python tools/migration-inventory/validate_inventory.py [--root <repo-root>] [--selftest]
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

RE_DROGON_TEST = re.compile(r'DROGON_TEST\s*\(\s*([A-Za-z0-9_]+)\s*\)')
VALID_WAVES = {"W1", "W2", "W3", "W4"}
VALID_STATUSES = {"pending", "value_refactored", "dual_mode", "sunset"}
REQUIRED_ENTRY_KEYS = {
    "id",
    "file",
    "class_hint",
    "layer",
    "wave",
    "status",
    "frozen_callback_lines",
    "test_cases",
}


def collect_drogon_tests(root: Path) -> set[str]:
    names: set[str] = set()
    for base in (root / "tests", root / "libs"):
        if not base.is_dir():
            continue
        for p in base.rglob("*.cc"):
            rel = p.relative_to(root).as_posix()
            if base.name == "libs" and "/test/" not in f"/{rel}":
                continue
            text = p.read_text(encoding="utf-8", errors="replace")
            for m in RE_DROGON_TEST.finditer(text):
                names.add(m.group(1))
    return names


def validate_data(doc: dict, root: Path, known_tests: set[str]) -> list[str]:
    errors: list[str] = []
    if doc.get("schema_version") != 1:
        errors.append(f"unsupported schema_version: {doc.get('schema_version')!r}")
    entries = doc.get("entries")
    if not isinstance(entries, list) or not entries:
        return errors + ["entries must be a non-empty list"]

    seen_ids: set[str] = set()
    seen_files: set[str] = set()
    waves_seen: set[str] = set()
    pilots_seen: set[str] = set()

    for idx, entry in enumerate(entries):
        missing = REQUIRED_ENTRY_KEYS - set(entry.keys())
        if missing:
            errors.append(f"entry[{idx}] missing keys: {sorted(missing)}")
            continue
        eid = entry["id"]
        if eid in seen_ids:
            errors.append(f"duplicate id: {eid}")
        seen_ids.add(eid)

        rel = entry["file"]
        if rel in seen_files:
            errors.append(f"duplicate file: {rel}")
        seen_files.add(rel)

        if not (root / rel).is_file():
            errors.append(f"{eid}: file not found: {rel}")

        wave = entry["wave"]
        if wave not in VALID_WAVES:
            errors.append(f"{eid}: invalid wave {wave!r}")
        else:
            waves_seen.add(wave)

        if entry["status"] not in VALID_STATUSES:
            errors.append(f"{eid}: invalid status {entry['status']!r}")

        if not isinstance(entry["frozen_callback_lines"], int) or entry["frozen_callback_lines"] <= 0:
            errors.append(f"{eid}: frozen_callback_lines must be positive int")

        tcs = entry["test_cases"]
        if not isinstance(tcs, list) or not tcs:
            errors.append(f"{eid}: must list at least one DROGON_TEST case")
        else:
            for tc in tcs:
                if tc not in known_tests:
                    errors.append(f"{eid}: unknown DROGON_TEST case {tc!r}")

        if entry.get("pilot_role"):
            pilots_seen.add(entry["pilot_role"])

    for w in sorted(VALID_WAVES - waves_seen):
        errors.append(f"wave {w} has no entries")
    for pr in ("pilot-0-mechanism", "pilot-1-value"):
        if pr not in pilots_seen:
            errors.append(f"missing required pilot_role: {pr}")
    return errors


def run_selftest() -> int:
    import tempfile

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "libs" / "drogon" / "src").mkdir(parents=True)
        (root / "libs" / "drogon" / "src" / "A.cc").write_text("// ok\n", encoding="utf-8")
        known = {"Test_A"}
        bad_doc = {
            "schema_version": 1,
            "entries": [
                {
                    "id": "W1-A",
                    "file": "libs/drogon/src/Missing.cc",
                    "class_hint": "A",
                    "layer": "adapter-drogon",
                    "wave": "W1",
                    "status": "pending",
                    "frozen_callback_lines": 10,
                    "test_cases": ["Test_NonExistent"],
                }
            ],
        }
        errs = validate_data(bad_doc, root, known)
        assert any("file not found" in e for e in errs), errs
        assert any("unknown DROGON_TEST" in e for e in errs), errs
        assert any("missing required pilot_role" in e for e in errs), errs
    print("validate_inventory.py selftest: OK")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--inventory", type=Path, default=None)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()

    inv_path = args.inventory or (args.root / "tools" / "migration-inventory" / "coroutine-migration-inventory.json")
    doc = json.loads(inv_path.read_text(encoding="utf-8"))
    known = collect_drogon_tests(args.root)
    errs = validate_data(doc, args.root, known)
    if errs:
        for e in errs:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1
    print(f"validate_inventory.py: OK ({len(doc['entries'])} entries, {len(known)} DROGON_TEST cases indexed)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
