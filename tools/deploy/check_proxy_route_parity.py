#!/usr/bin/env python3
"""Proxy route prefix parity gate (#464).

Ensures every backend top-level HTTP route prefix registered via ADD_METHOD_TO
is routed to the backend in all four bundled reverse-proxy configurations:

  1. deploy/nginx/nginx.conf                  (compose production gateway)
  2. frontends/user/nginx.conf.template       (user SPA image)
  3. frontends/admin/nginx.conf.template      (admin console image)
  4. deploy/helm/fulla/templates/ingress.yaml (Helm Ingress)

Pure source scan (no compilation or external packages required).

Exit codes:
  0  all checks pass
  1  missing backend route prefix detected
  2  environment/parse error (missing files, implausible extraction counts)

Usage:
  check_proxy_route_parity.py [--repo ROOT] [--selftest]
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Set

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parent.parent

CONTROLLER_GLOBS = [
    "libs/drogon/include/fulla/drogon/controllers/*.h",
    "libs/drogon/src/**/*.cc",
    "apps/server/**/*.h",
    "apps/server/**/*.cc",
]

GATEWAY_NGINX = Path("deploy/nginx/nginx.conf")
USER_SPA_NGINX = Path("frontends/user/nginx.conf.template")
ADMIN_SPA_NGINX = Path("frontends/admin/nginx.conf.template")
HELM_INGRESS = Path("deploy/helm/fulla/templates/ingress.yaml")

# Backend top-level prefixes that are intentionally NOT proxied through the
# public gateway / SPA images / Helm ingress (each entry requires a reason).
NON_PROXIED_PREFIXES: Dict[str, str] = {
    # Self-documentation Swagger UI (/docs/api/, /docs/api/openapi.json);
    # intentionally not exposed publicly through the default gateway.
    "/docs": "self-documentation endpoint",
    # Server-rendered HTML fallback login page; shadowed by the SPA /login route.
    "/login": "SPA-shadowed fallback login page",
}

# Extraction sanity floor so a regex or layout regression fails loudly.
MIN_BACKEND_PREFIXES = 4

_ROUTE_RES = [
    re.compile(r'ADD_METHOD_TO\(\s*[^,]+,\s*"([^"]+)"\s*,\s*::drogon::(\w+)', re.S),
    re.compile(r'ADD_METHOD_TO\(\s*[^,]+,\s*"([^"]+)"\s*,\s*(Get|Post|Put|Delete|Patch)\b', re.S),
]

# Match `location <path> { ... }` (simple non-nested blocks used in our nginx files).
_NGINX_LOCATION_RE = re.compile(
    r"^\s*location\s+(?:=\s+)?(/[^\s{;]+)\s*\{([^}]*)\}",
    re.MULTILINE | re.S,
)

# Match Helm ingress backend path list: `{{- range $path := list "/api" ... }}`
_HELM_PATH_LIST_RE = re.compile(
    r"range\s+\$path\s*:=\s*list\s+([^\n}]+)",
)
_QUOTED_PATH_RE = re.compile(r'"(/[^"]*)"')


def _top_level_prefix(path: str) -> str:
    """Normalize a route or location path to its top-level segment (e.g. /scim/v2/Users -> /scim)."""
    parts = [p for p in path.strip().split("/") if p]
    return "/" + parts[0] if parts else "/"


def extract_backend_prefixes(repo: Path) -> Set[str]:
    """Extract all top-level route prefixes registered in C++ controllers."""
    prefixes: Set[str] = set()
    for pattern in CONTROLLER_GLOBS:
        for path in repo.glob(pattern):
            try:
                src = path.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            for rx in _ROUTE_RES:
                for match in rx.finditer(src):
                    route_path = match.group(1)
                    if route_path.startswith("/"):
                        prefixes.add(_top_level_prefix(route_path))
    return prefixes


def extract_nginx_backend_prefixes(conf_path: Path, upstream_marker: str) -> Set[str]:
    """Extract top-level location prefixes whose block proxies to the backend upstream."""
    src = conf_path.read_text(encoding="utf-8")
    # Strip full-line comments to avoid false matches in comments.
    stripped = re.sub(r"^\s*#.*$", "", src, flags=re.MULTILINE)
    prefixes: Set[str] = set()
    for match in _NGINX_LOCATION_RE.finditer(stripped):
        loc_path = match.group(1)
        body = match.group(2)
        if loc_path == "/":
            continue
        if "proxy_pass" in body and upstream_marker in body:
            prefixes.add(_top_level_prefix(loc_path))
    return prefixes


def extract_helm_backend_prefixes(ingress_path: Path) -> Set[str]:
    """Extract top-level backend prefixes from the Helm Ingress template."""
    src = ingress_path.read_text(encoding="utf-8")
    match = _HELM_PATH_LIST_RE.search(src)
    if not match:
        raise ValueError(f"backend path list not found in {ingress_path}")
    paths = _QUOTED_PATH_RE.findall(match.group(1))
    return {_top_level_prefix(p) for p in paths if p != "/"}


def check_repo(repo: Path) -> List[str]:
    """Return a list of violation messages (empty list means pass)."""
    backend_prefixes = extract_backend_prefixes(repo)
    required = backend_prefixes - set(NON_PROXIED_PREFIXES)
    if len(required) < MIN_BACKEND_PREFIXES:
        raise ValueError(
            f"implausibly few backend prefixes extracted ({len(required)} < {MIN_BACKEND_PREFIXES}): "
            f"{sorted(required)}"
        )

    targets = [
        (
            GATEWAY_NGINX,
            extract_nginx_backend_prefixes(repo / GATEWAY_NGINX, "fulla-backend"),
        ),
        (
            USER_SPA_NGINX,
            extract_nginx_backend_prefixes(repo / USER_SPA_NGINX, "FULLA_BACKEND_UPSTREAM"),
        ),
        (
            ADMIN_SPA_NGINX,
            extract_nginx_backend_prefixes(repo / ADMIN_SPA_NGINX, "FULLA_BACKEND_UPSTREAM"),
        ),
        (
            HELM_INGRESS,
            extract_helm_backend_prefixes(repo / HELM_INGRESS),
        ),
    ]

    errors: List[str] = []
    for rel_path, routed in targets:
        missing = sorted(required - routed)
        if missing:
            errors.append(
                f"{rel_path}: missing backend route prefix(es): {', '.join(missing)} "
                f"(routed: {', '.join(sorted(routed))})"
            )
    return errors


def _run_selftest() -> int:
    """Exercise parser and drift detection on synthetic fixtures."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        ctrl = root / "libs/drogon/include/fulla/drogon/controllers/TestController.h"
        ctrl.parent.mkdir(parents=True, exist_ok=True)
        ctrl.write_text(
            'ADD_METHOD_TO(T::a, "/api/v1/items", ::drogon::Get);\n'
            'ADD_METHOD_TO(T::b, "/oauth2/token", ::drogon::Post);\n'
            'ADD_METHOD_TO(T::c, "/.well-known/openid-configuration", ::drogon::Get);\n'
            'ADD_METHOD_TO(T::d, "/health/live", ::drogon::Get);\n'
            'ADD_METHOD_TO(T::e, "/scim/v2/Users", ::drogon::Get);\n'
            'ADD_METHOD_TO(T::f, "/docs/api/", ::drogon::Get);\n'
            'ADD_METHOD_TO(T::g, "/login", ::drogon::Get);\n',
            encoding="utf-8",
        )

        def write_configs(include_scim_in: Set[str], scim_to_frontend: bool = False) -> None:
            gw_scim = ""
            if "gateway" in include_scim_in:
                upstream = "http://fulla-frontend" if scim_to_frontend else "http://fulla-backend:5555"
                gw_scim = f"location /scim/ {{\n    set $u {upstream};\n    proxy_pass $u;\n}}\n"
            (root / GATEWAY_NGINX).parent.mkdir(parents=True, exist_ok=True)
            (root / GATEWAY_NGINX).write_text(
                "location /api/ { set $u http://fulla-backend:5555; proxy_pass $u; }\n"
                "location /oauth2/ { set $u http://fulla-backend:5555; proxy_pass $u; }\n"
                "location /.well-known/ { set $u http://fulla-backend:5555; proxy_pass $u; }\n"
                "location /health { set $u http://fulla-backend:5555; proxy_pass $u; }\n"
                + gw_scim
                + "location / { set $u http://fulla-frontend; proxy_pass $u; }\n",
                encoding="utf-8",
            )

            for key, rel in (("user", USER_SPA_NGINX), ("admin", ADMIN_SPA_NGINX)):
                spa_scim = (
                    "location /scim/ { proxy_pass ${FULLA_BACKEND_UPSTREAM}; }\n"
                    if key in include_scim_in
                    else ""
                )
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text(
                    "location /api/ { proxy_pass ${FULLA_BACKEND_UPSTREAM}; }\n"
                    "location /oauth2/ { proxy_pass ${FULLA_BACKEND_UPSTREAM}; }\n"
                    "location /.well-known/ { proxy_pass ${FULLA_BACKEND_UPSTREAM}; }\n"
                    "location /health { proxy_pass ${FULLA_BACKEND_UPSTREAM}; }\n"
                    + spa_scim,
                    encoding="utf-8",
                )

            helm_paths = '"/api" "/oauth2" "/.well-known" "/health"'
            if "helm" in include_scim_in:
                helm_paths += ' "/scim"'
            (root / HELM_INGRESS).parent.mkdir(parents=True, exist_ok=True)
            (root / HELM_INGRESS).write_text(
                f'{{{{- range $path := list {helm_paths} }}}}\n',
                encoding="utf-8",
            )

        # Case 1: all four configs route /scim -> pass.
        write_configs({"gateway", "user", "admin", "helm"})
        errs = check_repo(root)
        assert not errs, f"expected pass, got: {errs}"

        # Case 2: missing /scim in each config individually -> fail.
        for missing_target in ("gateway", "user", "admin", "helm"):
            write_configs({"gateway", "user", "admin", "helm"} - {missing_target})
            errs = check_repo(root)
            assert len(errs) == 1 and "/scim" in errs[0], (
                f"expected 1 /scim error for {missing_target}, got: {errs}"
            )

        # Case 3: gateway routes /scim/ to frontend instead of backend -> fail.
        write_configs({"gateway", "user", "admin", "helm"}, scim_to_frontend=True)
        errs = check_repo(root)
        assert len(errs) == 1 and "nginx.conf" in errs[0] and "/scim" in errs[0], (
            f"expected frontend-routed /scim to fail, got: {errs}"
        )

    print("[+] check_proxy_route_parity.py selftest passed")
    return 0


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description="Check proxy route prefix parity.")
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT, help="Repository root")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit tests")
    args = parser.parse_args(argv)

    if args.selftest:
        return _run_selftest()

    try:
        errors = check_repo(args.repo)
    except (OSError, ValueError) as exc:
        print(f"[-] proxy route parity check error: {exc}", file=sys.stderr)
        return 2

    if errors:
        print("[-] proxy route parity check failed:", file=sys.stderr)
        for err in errors:
            print(f"    - {err}", file=sys.stderr)
        return 1

    print("[+] proxy route parity check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
