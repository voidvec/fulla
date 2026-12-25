#!/usr/bin/env python3
"""coro-guard: static safety checks for C++20 coroutine usage (CR-2.4 / CR-2.5).

Checks production C++ sources (libs/*/include, libs/*/src, apps/server/src):
  C1  (#2640 & dangling-await guard):
      - Forbids `const auto &x = co_await ...` / `auto &x = co_await ...`
      - Forbids `for (auto &x : co_await ...)`
      - Forbids direct member access on temporary `co_await` result (`(co_await ...).foo` / `co_await ...->`)
      - Forbids deferred awaiting of coroutine tasks (`auto t = ...Coro(`) to prevent
        local-reference parameter dangling before suspension ("call-and-await immediately").
  C2  (No co_await while holding an RAII mutex lock):
      - Scans brace blocks containing `std::lock_guard`, `std::unique_lock`, or
        `std::shared_lock` and flags any `co_await` inside the same lexical scope.
      - Scope boundary: manual `.lock()` / cross-function locks are covered by
        the TSan CI leg.
  C3  (Migration inventory reconciliation):
      - Verifies `tools/migration-inventory/coroutine-migration-inventory.json`
        is valid; if all entries are `sunset` (empty active inventory), forbids
        any remaining `CoroSwitch` / `migrated_routes_enabled` references in
        production code.

Usage:
    python tools/coro-guard/coro_guard.py [--root <repo-root>] [--selftest]
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import List, NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "arch-guard"))
from arch_guard import SOURCE_SUFFIXES, strip_comments  # type: ignore


class Violation(NamedTuple):
    rule: str
    path: Path
    line: int
    text: str


RE_REF_CO_AWAIT = re.compile(r'\b(?:const\s+)?auto\s*&\s*[A-Za-z_][A-Za-z0-9_]*\s*=\s*co_await\b')
RE_RANGE_FOR_CO_AWAIT = re.compile(r'\bfor\s*\([^:]*&\s*[A-Za-z_][A-Za-z0-9_]*\s*:\s*co_await\b')
RE_MEMBER_ON_CO_AWAIT = re.compile(r'\(\s*co_await\b[^;\n]*\)\s*(?:\.|->)')
RE_DEFERRED_CORO_TASK = re.compile(r'\bauto\s+[A-Za-z_][A-Za-z0-9_]*\s*=\s*[^;\n]*Coro\s*\(')
RE_RAII_LOCK = re.compile(r'\bstd::(?:lock_guard|unique_lock|shared_lock|scoped_lock)\b')
RE_CO_AWAIT = re.compile(r'\bco_await\b')
RE_CORO_SWITCH = re.compile(r'\bCoroSwitch\b|\bmigrated_routes_enabled\b')
RE_DISPATCH_CORO = re.compile(r'\bdispatchCoro\s*\(')


def scan_source_text(cleaned: str, rel: Path) -> List[Violation]:
    violations: List[Violation] = []
    lines = cleaned.splitlines()

    # C1: dangling / deferred co_await shapes
    for lineno, line in enumerate(lines, start=1):
        if RE_REF_CO_AWAIT.search(line):
            violations.append(Violation("C1 (do not bind co_await result to reference)", rel, lineno, line.strip()))
        if RE_RANGE_FOR_CO_AWAIT.search(line):
            violations.append(Violation("C1 (do not range-for directly over co_await)", rel, lineno, line.strip()))
        if RE_MEMBER_ON_CO_AWAIT.search(line):
            violations.append(Violation("C1 (do not dereference co_await temporary inline)", rel, lineno, line.strip()))
        if RE_DEFERRED_CORO_TASK.search(line) and "co_await" not in line:
            violations.append(Violation("C1 (call and co_await *Coro() immediately; do not defer)", rel, lineno, line.strip()))

    # C2: lexical RAII lock scope containing co_await
    brace_depth = 0
    lock_depths: List[int] = []
    for lineno, line in enumerate(lines, start=1):
        if RE_RAII_LOCK.search(line):
            lock_depths.append(brace_depth)
        if lock_depths and RE_CO_AWAIT.search(line):
            violations.append(Violation("C2 (co_await inside RAII mutex lock scope)", rel, lineno, line.strip()))
        for ch in line:
            if ch == "{":
                brace_depth += 1
            elif ch == "}":
                brace_depth = max(0, brace_depth - 1)
                while lock_depths and lock_depths[-1] >= brace_depth:
                    lock_depths.pop()
    return violations


def iter_production_files(root: Path) -> List[Path]:
    out: List[Path] = []
    libs = root / "libs"
    if libs.is_dir():
        for lib_dir in sorted(p for p in libs.iterdir() if p.is_dir()):
            for sub in ("include", "src"):
                sub_dir = lib_dir / sub
                if not sub_dir.is_dir():
                    continue
                for p in sorted(sub_dir.rglob("*")):
                    if not (p.is_file() and p.suffix in SOURCE_SUFFIXES):
                        continue
                    rel_parts = p.relative_to(sub_dir).parts
                    if any(part in ("test", "testing", "models") for part in rel_parts):
                        continue
                    out.append(p)
    app_src = root / "apps" / "server" / "src"
    if app_src.is_dir():
        for p in sorted(app_src.rglob("*")):
            if p.is_file() and p.suffix in SOURCE_SUFFIXES:
                out.append(p)
    return out


def run_selftest() -> int:
    bad_c1 = """
    void f() {
        const auto &r = co_await db->execSqlCoro("SELECT 1");
        for (auto &v : co_await fetchItems()) {}
        auto x = (co_await fetchUser()).id;
        auto t = repo->findUserCoro(localId);
    }
    """
    v1 = scan_source_text(strip_comments(bad_c1), Path("BadC1.cc"))
    assert len(v1) == 4, f"Expected 4 C1 violations, got {v1}"

    bad_c2 = """
    void g() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto r = co_await doWorkCoro();
        }
    }
    """
    v2 = scan_source_text(strip_comments(bad_c2), Path("BadC2.cc"))
    assert len(v2) == 1 and v2[0].rule.startswith("C2"), f"Expected 1 C2 violation, got {v2}"

    good = """
    void ok() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            snapshot = state_;
        }
        auto r = co_await repo->findUserCoro(snapshot);
        for (auto &v : r) {}
    }
    """
    vg = scan_source_text(strip_comments(good), Path("Good.cc"))
    assert vg == [], f"Expected 0 violations on clean code, got {vg}"

    # C3 selftest: inventory reconciliation helpers
    import tempfile
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        (tmp / "libs/drogon/src/controllers").mkdir(parents=True)
        (tmp / "tools/migration-inventory").mkdir(parents=True)
        src_rel = "libs/drogon/src/controllers/DemoController.cc"
        (tmp / src_rel).write_text("void f() { dispatchCoro(req, cb, &Demo::c, this); }\n", encoding="utf-8")
        inv_file = tmp / "tools/migration-inventory/coroutine-migration-inventory.json"
        # Missing .coro.cc twin -> must fail C3
        inv_file.write_text(json.dumps({"entries": [{
            "id": "W1-Demo", "file": src_rel, "status": "dual_mode", "frozen_callback_lines": 5
        }]}), encoding="utf-8")
        c3_missing = check_c3_inventory(tmp, [tmp / src_rel])
        assert any("missing *.coro.cc" in v.rule for v in c3_missing), f"Expected missing twin violation, got {c3_missing}"

        # Present .coro.cc twin + line cap satisfied -> 0 violations
        (tmp / "libs/drogon/src/controllers/DemoController.coro.cc").write_text("// coro\n", encoding="utf-8")
        c3_ok = check_c3_inventory(tmp, [tmp / src_rel])
        assert c3_ok == [], f"Expected 0 C3 violations, got {c3_ok}"

        # Callback twin line count exceeded frozen_callback_lines -> must fail C3
        (tmp / src_rel).write_text("void f() { dispatchCoro(req, cb, &Demo::c, this); }\n" * 6, encoding="utf-8")
        c3_cap = check_c3_inventory(tmp, [tmp / src_rel])
        assert any("frozen_callback_lines" in v.rule for v in c3_cap), f"Expected line cap violation, got {c3_cap}"

    print("coro_guard.py --selftest: OK (C1 x4, C2, C3 x3, clean code verified)")
    return 0


def check_c3_inventory(root: Path, files: List[Path]) -> List[Violation]:
    violations: List[Violation] = []
    inv_path = root / "tools" / "migration-inventory" / "coroutine-migration-inventory.json"
    if not inv_path.is_file():
        return violations

    inv = json.loads(inv_path.read_text(encoding="utf-8"))
    entries = inv.get("entries", [])
    dual_mode_files: set[str] = set()

    for entry in entries:
        if entry.get("status") == "dual_mode":
            rel = entry["file"]
            dual_mode_files.add(rel)
            src = root / rel
            coro_twin = src.with_suffix(".coro.cc")
            if not coro_twin.is_file():
                violations.append(
                    Violation(
                        "C3 (dual_mode entry missing *.coro.cc twin)",
                        Path(rel),
                        1,
                        f"expected {coro_twin.relative_to(root).as_posix()}",
                    )
                )
            if src.is_file():
                raw_lines = src.read_text(encoding="utf-8", errors="replace").splitlines()
                cap = entry.get("frozen_callback_lines")
                if isinstance(cap, int) and len(raw_lines) > cap:
                    violations.append(
                        Violation(
                            f"C3 (dual_mode callback twin exceeded frozen_callback_lines {cap})",
                            Path(rel),
                            len(raw_lines),
                            f"actual={len(raw_lines)} > frozen={cap}",
                        )
                    )
                cleaned = strip_comments("\n".join(raw_lines))
                if not RE_DISPATCH_CORO.search(cleaned):
                    violations.append(
                        Violation(
                            "C3 (dual_mode entry missing dispatchCoro call)",
                            Path(rel),
                            1,
                            "expected dispatchCoro(...) in callback twin",
                        )
                    )

    for p in files:
        rel = p.relative_to(root).as_posix()
        if rel.endswith("CoroTrampoline.h"):
            continue
        cleaned = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        for lineno, line in enumerate(cleaned.splitlines(), start=1):
            if RE_DISPATCH_CORO.search(line) and rel not in dual_mode_files:
                violations.append(
                    Violation(
                        "C3 (dispatchCoro call in file not marked dual_mode in inventory)",
                        p.relative_to(root),
                        lineno,
                        line.strip(),
                    )
                )

    active = [e for e in entries if e.get("status") != "sunset"]
    if not active:
        for p in files:
            cleaned = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
            for lineno, line in enumerate(cleaned.splitlines(), start=1):
                if RE_CORO_SWITCH.search(line):
                    violations.append(
                        Violation(
                            "C3 (inventory empty: remove residual CoroSwitch)",
                            p.relative_to(root),
                            lineno,
                            line.strip(),
                        )
                    )
    return violations


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    if args.selftest:
        return run_selftest()

    root = args.root.resolve()
    files = iter_production_files(root)
    violations: List[Violation] = []
    for p in files:
        cleaned = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        violations.extend(scan_source_text(cleaned, p.relative_to(root)))

    # C3: inventory reconciliation (dual_mode coro twins, dispatchCoro, line cap, sunset)
    violations.extend(check_c3_inventory(root, files))

    if violations:
        print("[ERROR] coro-guard violations detected:", file=sys.stderr)
        for v in violations:
            print(f"  {v.rule}: {v.path}:{v.line}: {v.text}", file=sys.stderr)
        return 1

    print(f"[PASS] coro-guard: OK ({len(files)} production files scanned, 0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
