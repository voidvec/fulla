#!/usr/bin/env python3
"""Unified pre-release audit aggregator for fulla.

Runs all local, non-destructive static/governance/security/deployment/docs gates
across fulla's 9-dimension pre-release audit SOP and emits a structured summary
(text, markdown, or JSON) plus repository baseline metrics.

Design constraints:
- Python 3 standard library only (zero third-party packages).
- Pure ASCII console output (Windows cp936/GBK safe).
- Never mutates tracked repository files (read-only checks).
- Gracefully marks tool-dependent checks as SKIP when bash/node/gh is absent.

Exit codes:
  0  all executed required gates passed (WARN/SKIP allowed unless --strict)
  1  one or more required gates failed (or WARN/SKIP under --strict)
  2  usage or environment error

Usage:
  python tools/release-audit/run_audit_checks.py
  python tools/release-audit/run_audit_checks.py --format markdown --target-version v1.8.1
  python tools/release-audit/run_audit_checks.py --include-ci --format json --output report.json
  python tools/release-audit/run_audit_checks.py --selftest
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import asdict, dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parent.parent


@dataclass
class CheckResult:
    check_id: str
    dimension: str
    name: str
    status: str  # PASS | FAIL | WARN | SKIP
    required: bool
    duration_sec: float
    command: str
    summary: str
    output_tail: str = ""


def find_bash() -> Optional[str]:
    """Locate a working bash executable (prefers Git Bash over WSL shim on Windows)."""
    if os.name == "nt":
        candidates = [
            r"C:\Program Files\Git\bin\bash.exe",
            r"C:\Program Files\Git\usr\bin\bash.exe",
            r"C:\Program Files (x86)\Git\bin\bash.exe",
        ]
        for cand in candidates:
            if Path(cand).is_file():
                return cand
        found = shutil.which("bash")
        if found and "system32\\bash.exe" not in found.lower():
            return found
        return None
    return shutil.which("bash")


def find_node() -> Optional[str]:
    return shutil.which("node")


def find_gh() -> Optional[str]:
    return shutil.which("gh")


def run_subprocess(
    cmd: Sequence[str],
    cwd: Path,
    timeout: int = 120,
    env: Optional[Dict[str, str]] = None,
) -> Tuple[int, str, float]:
    """Execute a subprocess and return (returncode, combined_output, duration_sec)."""
    start = time.monotonic()
    merged_env = os.environ.copy()
    merged_env.setdefault("PYTHONIOENCODING", "utf-8")
    merged_env.setdefault("PYTHONUTF8", "1")
    if env:
        merged_env.update(env)
    try:
        proc = subprocess.run(
            list(cmd),
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            env=merged_env,
        )
        return proc.returncode, proc.stdout or "", time.monotonic() - start
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout.decode("utf-8", errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")
        return 124, f"{out}\n[TIMEOUT after {timeout}s]", time.monotonic() - start
    except OSError as exc:
        return 127, f"[OSERROR] {exc}", time.monotonic() - start


def tail_lines(text: str, limit: int = 12) -> str:
    lines = [ln.rstrip() for ln in text.splitlines() if ln.strip()]
    if len(lines) <= limit:
        return "\n".join(lines)
    return "\n".join(lines[-limit:])


def parse_version_cmake(repo: Path) -> Optional[str]:
    path = repo / "cmake" / "Version.cmake"
    if not path.is_file():
        return None
    content = path.read_text(encoding="utf-8", errors="replace")
    major = re.search(r"FULLA_(?:PROJECT_)?VERSION_MAJOR\s+(\d+)", content)
    minor = re.search(r"FULLA_(?:PROJECT_)?VERSION_MINOR\s+(\d+)", content)
    patch = re.search(r"FULLA_(?:PROJECT_)?VERSION_PATCH\s+(\d+)", content)
    if not (major and minor and patch):
        return None
    return f"{major.group(1)}.{minor.group(1)}.{patch.group(1)}"


def check_version_carriers(repo: Path) -> CheckResult:
    """Verify the six-point + Helm version carriers match cmake/Version.cmake."""
    start = time.monotonic()
    ssot = parse_version_cmake(repo)
    if not ssot:
        return CheckResult(
            check_id="version-carriers",
            dimension="D9-Contracts",
            name="Version Carrier Sync (SSoT vs 8 manifests)",
            status="FAIL",
            required=True,
            duration_sec=time.monotonic() - start,
            command="builtin:version_carriers",
            summary="Could not parse cmake/Version.cmake",
        )

    carriers: List[Tuple[str, Path, str]] = [
        ("CMakeLists.txt", repo / "CMakeLists.txt", r"project\s*\([^)]*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)"),
        ("conanfile.py", repo / "conanfile.py", r'version\s*=\s*"([0-9]+\.[0-9]+\.[0-9]+)"'),
        ("frontends/admin/package.json", repo / "frontends/admin/package.json", r'"version"\s*:\s*"([0-9]+\.[0-9]+\.[0-9]+)"'),
        ("frontends/user/package.json", repo / "frontends/user/package.json", r'"version"\s*:\s*"([0-9]+\.[0-9]+\.[0-9]+)"'),
        ("apps/server/openapi.yaml", repo / "apps/server/openapi.yaml", r"^\s*version:\s*['\"]?([0-9]+\.[0-9]+\.[0-9]+)['\"]?"),
        ("clients/python/pyproject.toml", repo / "clients/python/pyproject.toml", r'^\s*version\s*=\s*"([0-9]+\.[0-9]+\.[0-9]+)"'),
        ("clients/ts/package.json", repo / "clients/ts/package.json", r'"version"\s*:\s*"([0-9]+\.[0-9]+\.[0-9]+)"'),
        ("deploy/helm/fulla/Chart.yaml(version)", repo / "deploy/helm/fulla/Chart.yaml", r"^version:\s*([0-9]+\.[0-9]+\.[0-9]+)"),
        ("deploy/helm/fulla/Chart.yaml(appVersion)", repo / "deploy/helm/fulla/Chart.yaml", r'^appVersion:\s*"?([0-9]+\.[0-9]+\.[0-9]+)"?'),
    ]

    mismatches: List[str] = []
    checked = 0
    for label, path, pattern in carriers:
        if not path.is_file():
            mismatches.append(f"{label}: MISSING")
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        m = re.search(pattern, text, re.MULTILINE | re.DOTALL if "project" in pattern else re.MULTILINE)
        if not m:
            mismatches.append(f"{label}: UNPARSEABLE")
            continue
        checked += 1
        found = m.group(1)
        if found != ssot:
            mismatches.append(f"{label}: {found} != {ssot}")

    elapsed = time.monotonic() - start
    if mismatches:
        return CheckResult(
            check_id="version-carriers",
            dimension="D9-Contracts",
            name="Version Carrier Sync (SSoT vs 9 manifests)",
            status="FAIL",
            required=True,
            duration_sec=elapsed,
            command="builtin:version_carriers",
            summary=f"SSoT={ssot}; {len(mismatches)} mismatch(es)",
            output_tail="\n".join(mismatches),
        )
    return CheckResult(
        check_id="version-carriers",
        dimension="D9-Contracts",
        name="Version Carrier Sync (SSoT vs 9 manifests)",
        status="PASS",
        required=True,
        duration_sec=elapsed,
        command="builtin:version_carriers",
        summary=f"All {checked} manifests aligned at {ssot}",
    )


def check_orm_models_provenance(repo: Path) -> CheckResult:
    """Verify generated ORM model files under libs/storage-postgres retain drogon_ctl headers."""
    start = time.monotonic()
    model_dirs = [
        repo / "libs/storage-postgres/include/fulla/storage/postgres/models",
        repo / "libs/storage-postgres/src/models",
    ]
    checked = 0
    missing_marker: List[str] = []
    for d in model_dirs:
        if not d.is_dir():
            continue
        for f in sorted(d.iterdir()):
            if f.suffix not in (".h", ".cc"):
                continue
            checked += 1
            head = f.read_text(encoding="utf-8", errors="replace")[:600]
            if "drogon_ctl" not in head and "DO NOT EDIT" not in head:
                missing_marker.append(str(f.relative_to(repo)))

    elapsed = time.monotonic() - start
    if checked == 0:
        return CheckResult(
            check_id="orm-provenance",
            dimension="D3-Data",
            name="ORM Model Provenance (drogon_ctl generated headers)",
            status="WARN",
            required=False,
            duration_sec=elapsed,
            command="builtin:orm_provenance",
            summary="No ORM model files found under libs/storage-postgres/*/models",
        )
    if missing_marker:
        return CheckResult(
            check_id="orm-provenance",
            dimension="D3-Data",
            name="ORM Model Provenance (drogon_ctl generated headers)",
            status="WARN",
            required=False,
            duration_sec=elapsed,
            command="builtin:orm_provenance",
            summary=f"{len(missing_marker)}/{checked} ORM files missing drogon_ctl provenance marker",
            output_tail="\n".join(missing_marker[:12]),
        )
    return CheckResult(
        check_id="orm-provenance",
        dimension="D3-Data",
        name="ORM Model Provenance (drogon_ctl generated headers)",
        status="PASS",
        required=False,
        duration_sec=elapsed,
        command="builtin:orm_provenance",
        summary=f"All {checked} ORM model files carry drogon_ctl provenance marker",
    )


def check_audit_chain_verifier_syntax(repo: Path) -> CheckResult:
    """Compile-check scripts/ops/verify-audit-chain.py."""
    start = time.monotonic()
    target = repo / "scripts/ops/verify-audit-chain.py"
    if not target.is_file():
        return CheckResult(
            check_id="audit-chain-verifier",
            dimension="D6-Observability",
            name="Audit Hash-Chain Offline Verifier Syntax",
            status="FAIL",
            required=True,
            duration_sec=time.monotonic() - start,
            command="builtin:py_compile scripts/ops/verify-audit-chain.py",
            summary="scripts/ops/verify-audit-chain.py missing",
        )
    rc, out, dur = run_subprocess([sys.executable, "-m", "py_compile", str(target)], repo)
    return CheckResult(
        check_id="audit-chain-verifier",
        dimension="D6-Observability",
        name="Audit Hash-Chain Offline Verifier Syntax",
        status="PASS" if rc == 0 else "FAIL",
        required=True,
        duration_sec=dur,
        command="python -m py_compile scripts/ops/verify-audit-chain.py",
        summary="Syntax OK" if rc == 0 else f"py_compile failed (rc={rc})",
        output_tail="" if rc == 0 else tail_lines(out),
    )


def check_llms_txt_freshness(repo: Path, node_bin: Optional[str]) -> CheckResult:
    """Check whether website/static/llms*.txt are up to date without leaving repo mutations."""
    start = time.monotonic()
    script = repo / "scripts/gen-llms-txt.mjs"
    targets = [
        repo / "website/static/llms.txt",
        repo / "website/static/llms-full.txt",
    ]
    if not node_bin:
        return CheckResult(
            check_id="llms-txt-freshness",
            dimension="D9-Contracts",
            name="AI Docs Freshness (llms.txt / llms-full.txt)",
            status="SKIP",
            required=False,
            duration_sec=time.monotonic() - start,
            command="node scripts/gen-llms-txt.mjs (dry check)",
            summary="node not found in PATH",
        )
    if not script.is_file() or not all(p.is_file() for p in targets):
        return CheckResult(
            check_id="llms-txt-freshness",
            dimension="D9-Contracts",
            name="AI Docs Freshness (llms.txt / llms-full.txt)",
            status="WARN",
            required=False,
            duration_sec=time.monotonic() - start,
            command="node scripts/gen-llms-txt.mjs (dry check)",
            summary="gen-llms-txt.mjs or target files missing",
        )

    # Snapshot exact bytes before running, then restore to keep working tree untouched.
    before = {p: p.read_bytes() for p in targets}
    rc, out, dur = run_subprocess([node_bin, str(script)], repo, timeout=60)
    drifted: List[str] = []
    for p, orig in before.items():
        after = p.read_bytes() if p.is_file() else b""
        if after != orig:
            drifted.append(str(p.relative_to(repo)))
            p.write_bytes(orig)

    if rc != 0:
        return CheckResult(
            check_id="llms-txt-freshness",
            dimension="D9-Contracts",
            name="AI Docs Freshness (llms.txt / llms-full.txt)",
            status="FAIL",
            required=True,
            duration_sec=dur,
            command="node scripts/gen-llms-txt.mjs (non-mutating check)",
            summary=f"Generator failed (rc={rc})",
            output_tail=tail_lines(out),
        )
    if drifted:
        return CheckResult(
            check_id="llms-txt-freshness",
            dimension="D9-Contracts",
            name="AI Docs Freshness (llms.txt / llms-full.txt)",
            status="FAIL",
            required=True,
            duration_sec=dur,
            command="node scripts/gen-llms-txt.mjs (non-mutating check)",
            summary=f"Stale artifacts (restored): {', '.join(drifted)}; run node scripts/gen-llms-txt.mjs",
            output_tail="\n".join(drifted),
        )
    return CheckResult(
        check_id="llms-txt-freshness",
        dimension="D9-Contracts",
        name="AI Docs Freshness (llms.txt / llms-full.txt)",
        status="PASS",
        required=True,
        duration_sec=dur,
        command="node scripts/gen-llms-txt.mjs (non-mutating check)",
        summary="llms.txt and llms-full.txt match current docs/",
    )


def collect_repo_snapshot(repo: Path) -> Dict[str, object]:
    """Gather lightweight structural counts for the audit header."""
    snapshot: Dict[str, object] = {}
    snapshot["version_ssot"] = parse_version_cmake(repo) or "unknown"

    rc, out, _ = run_subprocess(["git", "rev-parse", "--short", "HEAD"], repo)
    snapshot["git_head"] = out.strip() if rc == 0 else "unknown"

    rc, out, _ = run_subprocess(["git", "branch", "--show-current"], repo)
    snapshot["git_branch"] = out.strip() if rc == 0 else "unknown"

    rc, out, _ = run_subprocess(["git", "describe", "--tags", "--abbrev=0", "--match", "v[0-9]*"], repo)
    latest_tag = out.strip() if rc == 0 else ""
    snapshot["latest_tag"] = latest_tag or "none"

    if latest_tag:
        rc, out, _ = run_subprocess(["git", "rev-list", "--count", f"{latest_tag}..HEAD"], repo)
        snapshot["commits_since_tag"] = int(out.strip()) if rc == 0 and out.strip().isdigit() else -1
    else:
        snapshot["commits_since_tag"] = -1

    mig_dir = repo / "apps/server/migrations"
    migrations = sorted(p.name for p in mig_dir.glob("V[0-9]*.sql")) if mig_dir.is_dir() else []
    snapshot["migration_count"] = len(migrations)
    snapshot["latest_migration"] = migrations[-1] if migrations else "none"

    ctrl_dir = repo / "libs/drogon/src/controllers"
    snapshot["controller_count"] = len(list(ctrl_dir.glob("*.cc"))) if ctrl_dir.is_dir() else 0

    adr_dir = repo / "docs/adr"
    snapshot["adr_count"] = len(list(adr_dir.glob("ADR-*.md"))) if adr_dir.is_dir() else 0

    openapi_path = repo / "apps/server/openapi.yaml"
    if openapi_path.is_file():
        text = openapi_path.read_text(encoding="utf-8", errors="replace")
        snapshot["openapi_operations_approx"] = len(
            re.findall(r"^\s{4}(get|post|put|patch|delete|head|options):\s*$", text, re.MULTILINE)
        )
    else:
        snapshot["openapi_operations_approx"] = 0

    test_dir = repo / "tests"
    snapshot["cpp_test_files"] = len(list(test_dir.rglob("*Test*.cc"))) if test_dir.is_dir() else 0

    admin_e2e = repo / "frontends/admin/tests/e2e"
    user_e2e = repo / "frontends/user/tests/e2e"
    snapshot["admin_e2e_specs"] = len(list(admin_e2e.rglob("*.spec.*"))) if admin_e2e.is_dir() else 0
    snapshot["user_e2e_specs"] = len(list(user_e2e.rglob("*.spec.*"))) if user_e2e.is_dir() else 0

    return snapshot


def collect_ci_snapshot(repo: Path) -> Dict[str, object]:
    """Query recent GitHub Actions runs and open issues via gh CLI if available."""
    gh = find_gh()
    if not gh:
        return {"available": False, "reason": "gh CLI not found"}
    result: Dict[str, object] = {"available": True}
    rc, out, _ = run_subprocess(
        [
            gh,
            "run",
            "list",
            "--branch",
            "master",
            "--limit",
            "15",
            "--json",
            "workflowName,status,conclusion,headSha,createdAt,url",
        ],
        repo,
        timeout=30,
    )
    if rc == 0:
        try:
            result["recent_master_runs"] = json.loads(out)
        except json.JSONDecodeError:
            result["recent_master_runs_error"] = tail_lines(out, 5)
    else:
        result["recent_master_runs_error"] = tail_lines(out, 5)

    rc, out, _ = run_subprocess(
        [
            gh,
            "issue",
            "list",
            "--state",
            "open",
            "--limit",
            "50",
            "--json",
            "number,title,labels,milestone,updatedAt",
        ],
        repo,
        timeout=30,
    )
    if rc == 0:
        try:
            result["open_issues"] = json.loads(out)
        except json.JSONDecodeError:
            result["open_issues_error"] = tail_lines(out, 5)
    else:
        result["open_issues_error"] = tail_lines(out, 5)
    return result


def build_command_checks(
    repo: Path,
    bash_bin: Optional[str],
    node_bin: Optional[str],
) -> List[Tuple[str, str, str, bool, Optional[List[str]], str]]:
    """Return list of (id, dimension, name, required, cmd_or_none, skip_reason)."""
    py = sys.executable

    def sh_cmd(rel_script: str, *extra: str) -> Tuple[Optional[List[str]], str]:
        if not bash_bin:
            return None, "bash not found (install Git for Windows or run in bash)"
        if not (repo / rel_script).is_file():
            return None, f"missing script: {rel_script}"
        return [bash_bin, rel_script, *extra], ""

    def py_cmd(rel_script: str, *extra: str) -> Tuple[Optional[List[str]], str]:
        if not (repo / rel_script).is_file():
            return None, f"missing script: {rel_script}"
        return [py, rel_script, *extra], ""

    def node_cmd(rel_script: str, *extra: str) -> Tuple[Optional[List[str]], str]:
        if not node_bin:
            return None, "node not found in PATH"
        if not (repo / rel_script).is_file():
            return None, f"missing script: {rel_script}"
        return [node_bin, rel_script, *extra], ""

    specs = [
        # D2 - Architecture
        ("arch-guard", "D2-Architecture", "Architecture Layering Guard (arch_guard)", True, *py_cmd("tools/arch-guard/arch_guard.py")),
        ("double-move-guard", "D2-Architecture", "Async Lambda Double-Move Guard", True, *py_cmd("tools/arch-guard/double_move_guard.py")),
        # D3 - Data Architecture
        ("migration-check", "D3-Data", "DB Migration Hygiene & Checksum Immutability", True, *py_cmd("tools/migration-check/migration_check.py")),
        # D4 - Quality & Engineering
        ("drogon-macro-bool", "D4-Quality", "Drogon CHECK/REQUIRE Boolean Macro Guard", True, *py_cmd("tools/test/scripts/drogon_macro_bool_check.py", "tests")),
        ("test-naming", "D4-Quality", "Test Naming Convention Validator", True, *sh_cmd("tools/test/scripts/naming_validator.sh", "tests")),
        ("ui-sync", "D4-Quality", "Dual-Frontend Shared UI Component Sync", True, *node_cmd("scripts/check-ui-sync.mjs")),
        ("frontend-size", "D4-Quality", "Frontend Bundle Size Gate", False, *node_cmd("scripts/check-frontend-size.mjs")),
        ("api-test-parity", "D4-Quality", "Endpoint Test Script Parity (.ps1 vs .sh)", False, *py_cmd("tools/api-test-coverage-check.py")),
        # D5 - Security
        ("dependency-eol", "D5-Security", "C++ Dependency EOL Scan (conan.lock)", True, *py_cmd("tools/security/dependency_eol_check.py")),
        ("secret-hygiene", "D5-Security", "Secret & Sensitive-File Hygiene", True, *sh_cmd("scripts/security-check.sh")),
        # D6 - Observability & Audit
        ("audit-event-guard", "D6-Observability", "Audit Event Registry & Emitter Guard", True, *py_cmd("tools/arch-guard/audit_event_guard.py")),
        # D8 - Deployment & Ops
        ("env-wiring", "D8-Deployment", "Backend Env Var Wiring (Compose / Helm / Template)", True, *py_cmd("tools/deploy/check_env_wiring.py")),
        ("proxy-route-parity", "D8-Deployment", "Reverse-Proxy Route Prefix Parity", True, *py_cmd("tools/deploy/check_proxy_route_parity.py")),
        ("manage-parity", "D8-Deployment", "manage.sh / manage.ps1 Command Parity", True, *sh_cmd("tools/manage-parity-check.sh")),
        ("dockerignore-sync", "D8-Deployment", "Root vs deploy/docker .dockerignore Sync", True, *sh_cmd("tools/check-dockerignore-sync.sh")),
        # D9 - Contracts, Ecosystem & Docs
        ("spec-governance", "D9-Contracts", "OpenAPI 3-Layer Spec Governance & Version Sync", True, *py_cmd("tools/openapi-governance/check_spec_governance.py")),
        ("sdk-drift", "D9-Contracts", "Generated Thin Client SDK Drift Check", True, *py_cmd("tools/clients/regen_clients.py", "--check")),
        ("api-diff", "D9-Contracts", "C++ Public Header SemVer Guard (api_diff)", True, *py_cmd("tools/api-diff/api_diff.py")),
        ("doc-links", "D9-Contracts", "Tracked Markdown Relative Link Integrity", True, *sh_cmd("scripts/check-doc-links.sh")),
        ("zh-mirror-consistency", "D9-Contracts", "Docs EN vs zh-CN Structural Parity", True, *node_cmd("scripts/check-zh-mirror-consistency.mjs")),
    ]
    return specs


def execute_all_checks(repo: Path) -> List[CheckResult]:
    bash_bin = find_bash()
    node_bin = find_node()
    results: List[CheckResult] = []

    for check_id, dim, name, required, cmd, skip_reason in build_command_checks(repo, bash_bin, node_bin):
        if cmd is None:
            results.append(
                CheckResult(
                    check_id=check_id,
                    dimension=dim,
                    name=name,
                    status="SKIP",
                    required=required,
                    duration_sec=0.0,
                    command="(skipped)",
                    summary=skip_reason,
                )
            )
            continue
        cmd_display = " ".join(
            Path(c).name if i == 0 else c for i, c in enumerate(cmd)
        )
        rc, out, dur = run_subprocess(cmd, repo)
        if rc == 0:
            status = "PASS"
            last = tail_lines(out, 1) or "OK"
            summary = last[:140]
            tail = ""
        else:
            status = "FAIL" if required else "WARN"
            last = tail_lines(out, 1) or f"exit code {rc}"
            summary = f"rc={rc}: {last[:120]}"
            tail = tail_lines(out, 15)
        results.append(
            CheckResult(
                check_id=check_id,
                dimension=dim,
                name=name,
                status=status,
                required=required,
                duration_sec=dur,
                command=cmd_display,
                summary=summary,
                output_tail=tail,
            )
        )

    # Built-in checks
    results.append(check_orm_models_provenance(repo))
    results.append(check_audit_chain_verifier_syntax(repo))
    results.append(check_version_carriers(repo))
    results.append(check_llms_txt_freshness(repo, node_bin))

    # Sort deterministically by dimension then check_id
    results.sort(key=lambda r: (r.dimension, r.check_id))
    return results


def summarize_counts(results: Sequence[CheckResult]) -> Dict[str, int]:
    counts = {"PASS": 0, "FAIL": 0, "WARN": 0, "SKIP": 0, "TOTAL": len(results)}
    for r in results:
        counts[r.status] = counts.get(r.status, 0) + 1
    return counts


def format_text(
    target_version: str,
    snapshot: Dict[str, object],
    results: Sequence[CheckResult],
    ci_data: Optional[Dict[str, object]],
) -> str:
    counts = summarize_counts(results)
    lines = [
        "=" * 76,
        f"fulla Pre-Release Audit Checks  |  Target: {target_version}",
        f"HEAD: {snapshot.get('git_head')} ({snapshot.get('git_branch')})  |  "
        f"Version SSoT: {snapshot.get('version_ssot')}  |  "
        f"Latest tag: {snapshot.get('latest_tag')} (+{snapshot.get('commits_since_tag')} commits)",
        f"Scale: {snapshot.get('migration_count')} migrations (latest {snapshot.get('latest_migration')}), "
        f"{snapshot.get('controller_count')} controllers, ~{snapshot.get('openapi_operations_approx')} OpenAPI ops, "
        f"{snapshot.get('adr_count')} ADRs, {snapshot.get('cpp_test_files')} C++ test files, "
        f"{snapshot.get('admin_e2e_specs')}+{snapshot.get('user_e2e_specs')} E2E specs",
        "=" * 76,
    ]
    for r in results:
        req = "REQ" if r.required else "OPT"
        lines.append(
            f"[{r.status:<4}] ({req}) {r.dimension:<16} {r.check_id:<22} "
            f"({r.duration_sec:4.1f}s) {r.summary}"
        )
        if r.output_tail and r.status in ("FAIL", "WARN"):
            for tl in r.output_tail.splitlines():
                lines.append(f"         | {tl}")
    lines.append("-" * 76)
    lines.append(
        f"SUMMARY: PASS={counts['PASS']}  FAIL={counts['FAIL']}  "
        f"WARN={counts['WARN']}  SKIP={counts['SKIP']}  TOTAL={counts['TOTAL']}"
    )
    if ci_data is not None:
        lines.append("-" * 76)
        if not ci_data.get("available"):
            lines.append(f"CI SNAPSHOT: unavailable ({ci_data.get('reason')})")
        else:
            runs = ci_data.get("recent_master_runs", [])
            issues = ci_data.get("open_issues", [])
            lines.append(f"CI SNAPSHOT: {len(runs)} recent master workflow runs, {len(issues)} open issues")
    return "\n".join(lines) + "\n"


def format_markdown(
    target_version: str,
    snapshot: Dict[str, object],
    results: Sequence[CheckResult],
    ci_data: Optional[Dict[str, object]],
) -> str:
    counts = summarize_counts(results)
    now = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    lines = [
        f"## Automated Release-Audit Gate Snapshot ({target_version})",
        "",
        f"- **Generated**: {now}",
        f"- **Git HEAD**: `{snapshot.get('git_head')}` on `{snapshot.get('git_branch')}` "
        f"(latest tag `{snapshot.get('latest_tag')}`, +{snapshot.get('commits_since_tag')} commits)",
        f"- **Version SSoT**: `{snapshot.get('version_ssot')}`",
        f"- **Codebase Scale**: {snapshot.get('migration_count')} migrations (`{snapshot.get('latest_migration')}`), "
        f"{snapshot.get('controller_count')} controllers, ~{snapshot.get('openapi_operations_approx')} OpenAPI operations, "
        f"{snapshot.get('adr_count')} ADRs, {snapshot.get('cpp_test_files')} C++ test files, "
        f"{snapshot.get('admin_e2e_specs')} admin + {snapshot.get('user_e2e_specs')} user E2E specs",
        f"- **Gate Verdict**: PASS={counts['PASS']} / FAIL={counts['FAIL']} / WARN={counts['WARN']} / SKIP={counts['SKIP']} (Total {counts['TOTAL']})",
        "",
        "| Dimension | Check | Level | Status | Duration | Summary |",
        "|---|---|---|---|---:|---|",
    ]
    for r in results:
        req = "Required" if r.required else "Advisory"
        safe_summary = r.summary.replace("|", "\\|")
        lines.append(
            f"| {r.dimension} | `{r.check_id}` ({r.name}) | {req} | **{r.status}** | {r.duration_sec:.1f}s | {safe_summary} |"
        )

    failures = [r for r in results if r.status in ("FAIL", "WARN") and r.output_tail]
    if failures:
        lines.extend(["", "### Diagnostic Tails (FAIL / WARN)", ""])
        for r in failures:
            lines.append(f"#### `{r.check_id}` ({r.status})")
            lines.append("```text")
            lines.append(r.output_tail)
            lines.append("```")
            lines.append("")

    if ci_data is not None and ci_data.get("available"):
        runs = ci_data.get("recent_master_runs", [])
        if isinstance(runs, list) and runs:
            lines.extend(["", "### Recent `master` CI Workflow Runs", ""])
            lines.append("| Workflow | Status | Conclusion | Head SHA | Created |")
            lines.append("|---|---|---|---|---|")
            seen = set()
            for run in runs:
                wf = run.get("workflowName", "")
                if wf in seen:
                    continue
                seen.add(wf)
                lines.append(
                    f"| {wf} | {run.get('status', '')} | {run.get('conclusion', '')} | "
                    f"`{str(run.get('headSha', ''))[:8]}` | {run.get('createdAt', '')} |"
                )
    return "\n".join(lines) + "\n"


def run_selftest() -> int:
    """Verify internal helpers on synthetic fixtures without touching the real repo."""
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        (root / "cmake").mkdir()
        (root / "cmake/Version.cmake").write_text(
            "set(FULLA_PROJECT_VERSION_MAJOR 1)\n"
            "set(FULLA_PROJECT_VERSION_MINOR 8)\n"
            "set(FULLA_PROJECT_VERSION_PATCH 1)\n",
            encoding="utf-8",
        )
        assert parse_version_cmake(root) == "1.8.1", "Failed to parse Version.cmake"

        # Verify mismatch detection when manifests are absent or drifted
        res = check_version_carriers(root)
        assert res.status == "FAIL", f"Expected FAIL on missing manifests, got {res.status}"

        # Populate all 9 manifests at matching version
        (root / "CMakeLists.txt").write_text("project(fulla VERSION 1.8.1 LANGUAGES CXX)\n", encoding="utf-8")
        (root / "conanfile.py").write_text('version = "1.8.1"\n', encoding="utf-8")
        for rel, body in [
            ("frontends/admin/package.json", '{"version": "1.8.1"}'),
            ("frontends/user/package.json", '{"version": "1.8.1"}'),
            ("apps/server/openapi.yaml", "openapi: 3.0.3\ninfo:\n  version: 1.8.1\n"),
            ("clients/python/pyproject.toml", '[project]\nversion = "1.8.1"\n'),
            ("clients/ts/package.json", '{"version": "1.8.1"}'),
            ("deploy/helm/fulla/Chart.yaml", 'version: 1.8.1\nappVersion: "1.8.1"\n'),
        ]:
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(body, encoding="utf-8")

        res_ok = check_version_carriers(root)
        assert res_ok.status == "PASS", f"Expected PASS, got {res_ok}"

        # Drift one carrier and assert FAIL
        (root / "clients/ts/package.json").write_text('{"version": "1.8.0"}', encoding="utf-8")
        res_drift = check_version_carriers(root)
        assert res_drift.status == "FAIL" and "clients/ts/package.json" in res_drift.output_tail

        # ORM provenance check
        orm_dir = root / "libs/storage-postgres/src/models"
        orm_dir.mkdir(parents=True)
        (orm_dir / "Users.cc").write_text("// generated by drogon_ctl\n", encoding="utf-8")
        orm_ok = check_orm_models_provenance(root)
        assert orm_ok.status == "PASS", f"Expected ORM PASS, got {orm_ok}"

        (orm_dir / "Custom.cc").write_text("// hand edited\n", encoding="utf-8")
        orm_warn = check_orm_models_provenance(root)
        assert orm_warn.status == "WARN" and "Custom.cc" in orm_warn.output_tail

    print("[PASS] release-audit selftest succeeded")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="fulla pre-release audit automated gate aggregator")
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT, help="Repository root path")
    parser.add_argument("--target-version", default="next-release", help="Target release version label (e.g. v1.8.1)")
    parser.add_argument("--format", choices=("text", "markdown", "json"), default="text", help="Output format")
    parser.add_argument("--output", type=Path, default=None, help="Optional file path to write formatted output")
    parser.add_argument("--include-ci", action="store_true", help="Include GitHub Actions / open issue snapshot via gh CLI")
    parser.add_argument("--strict", action="store_true", help="Fail on WARN or SKIP in addition to FAIL")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests and exit")
    args = parser.parse_args(argv)

    if args.selftest:
        return run_selftest()

    repo = args.repo.resolve()
    if not (repo / "CMakeLists.txt").is_file():
        print(f"[ERROR] Invalid repo root: {repo}", file=sys.stderr)
        return 2

    snapshot = collect_repo_snapshot(repo)
    results = execute_all_checks(repo)
    ci_data = collect_ci_snapshot(repo) if args.include_ci else None

    if args.format == "json":
        payload = {
            "target_version": args.target_version,
            "generated_at_utc": datetime.now(timezone.utc).isoformat(),
            "snapshot": snapshot,
            "summary": summarize_counts(results),
            "checks": [asdict(r) for r in results],
            "ci": ci_data,
        }
        rendered = json.dumps(payload, indent=2, ensure_ascii=False) + "\n"
    elif args.format == "markdown":
        rendered = format_markdown(args.target_version, snapshot, results, ci_data)
    else:
        rendered = format_text(args.target_version, snapshot, results, ci_data)

    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(rendered, encoding="utf-8")
    else:
        sys.stdout.write(rendered)

    counts = summarize_counts(results)
    if counts["FAIL"] > 0:
        return 1
    if args.strict and (counts["WARN"] > 0 or counts["SKIP"] > 0):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
