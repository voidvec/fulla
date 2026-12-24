#!/usr/bin/env python3
"""Verify Conan dependency graph C++ standard ABI consistency (CR-2.2).

Ensures no C++ dependency node in the resolved Conan graph carries a stale
compiler.cppstd < 20 (e.g. 17 or gnu17), which would risk ODR violations
across `#ifdef __cpp_impl_coroutine` boundaries in Drogon/Trantor headers.

Pure-C packages (no `compiler.cppstd` setting) and build-only tool_requires
are ignored.

Usage:
    python tools/conan/check_cppstd_abi.py --graph <conan-graph.json> [--min-cppstd 20]
    python tools/conan/check_cppstd_abi.py --selftest
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

RE_STD_NUM = re.compile(r'(\d+)$')

# Packages with stable C++11/14 ABIs whose Conan Center prebuilt binaries are
# intentionally published at cppstd=14 and contain no `#ifdef __cpp_impl_coroutine`
# surface. Framework packages (drogon, trantor, etc.) are NEVER exempt.
STABLE_CPP14_EXEMPT = frozenset({"jsoncpp"})


def parse_cppstd_num(val: str) -> int | None:
    m = RE_STD_NUM.search(val.strip())
    return int(m.group(1)) if m else None


def check_graph(graph_data: dict, min_cppstd: int = 20) -> list[str]:
    nodes = graph_data.get("graph", {}).get("nodes", {})
    violations: list[str] = []
    for node_id, node in sorted(nodes.items(), key=lambda kv: int(kv[0]) if kv[0].isdigit() else kv[0]):
        if node.get("context") != "host":
            continue
        ref = node.get("ref") or node.get("name") or f"node-{node_id}"
        pkg_name = str(ref).split("/", 1)[0]
        if pkg_name in STABLE_CPP14_EXEMPT:
            continue
        settings = node.get("settings") or {}
        cppstd = settings.get("compiler.cppstd")
        if not cppstd:
            # Pure-C package or header-only without cppstd setting
            continue
        num = parse_cppstd_num(str(cppstd))
        if num is None or num < min_cppstd:
            violations.append(f"{ref}: compiler.cppstd={cppstd} (required >= {min_cppstd})")
    return violations


def run_selftest() -> int:
    good = {
        "graph": {
            "nodes": {
                "0": {"context": "host", "ref": "fulla/1.9.0", "settings": {"compiler.cppstd": "20"}},
                "1": {"context": "host", "ref": "drogon/1.9.14@fulla/patched", "settings": {"compiler.cppstd": "gnu20"}},
                "2": {"context": "host", "ref": "openssl/3.5.7", "settings": {"os": "Linux"}},
                "3": {"context": "build", "ref": "ninja/1.13.2", "settings": {"compiler.cppstd": "14"}},
            }
        }
    }
    assert check_graph(good, 20) == [], check_graph(good, 20)

    bad = {
        "graph": {
            "nodes": {
                "1": {"context": "host", "ref": "drogon/1.9.14@fulla/patched", "settings": {"compiler.cppstd": "17"}},
                "2": {"context": "host", "ref": "trantor/1.5.26", "settings": {"compiler.cppstd": "gnu17"}},
                "3": {"context": "host", "ref": "jsoncpp/1.9.5", "settings": {"compiler.cppstd": "14"}},
            }
        }
    }
    errs = check_graph(bad, 20)
    assert len(errs) == 2, errs
    print("check_cppstd_abi.py --selftest: OK")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--graph", type=Path, help="Path to `conan graph info --format=json` output")
    parser.add_argument("--min-cppstd", type=int, default=20)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()
    if not args.graph or not args.graph.is_file():
        print("ERROR: --graph <path> is required", file=sys.stderr)
        return 2

    data = json.loads(args.graph.read_text(encoding="utf-8"))
    violations = check_graph(data, args.min_cppstd)
    if violations:
        print("ERROR: C++ standard ABI mismatch detected in Conan dependency graph:", file=sys.stderr)
        for v in violations:
            print(f"  - {v}", file=sys.stderr)
        return 1
    print(f"check_cppstd_abi.py: OK (all host C++ packages have compiler.cppstd >= {args.min_cppstd})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
