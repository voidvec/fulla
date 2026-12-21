#!/usr/bin/env python3
"""Backend environment wiring gate (#492).

A variable the backend reads is only configurable in a deployment surface if
that surface passes it into the container. `docker compose --env-file`
interpolates `${VAR}` but never injects the file into the container: a
variable reaches the process only when the service's `environment:` lists
it. v1.8.0 shipped four compliance variables that the server read and the
docs described, but neither compose nor Helm passed them, so an operator who
set them got silence (#492).

Four rules keep the surfaces in agreement:

  compose  Every FULLA_* variable read by production code is passed by the
           backend service of deploy/docker/docker-compose.prod.yml, or is
           waived below with a reason.
  template Every variable deploy/env/docker.env.example assigns is
           referenced by that compose file: the template never promises what
           compose does not consume.
  helm     Every variable compose passes to the backend is rendered by
           deploy/helm/fulla/templates/_helpers.tpl, or is waived below.
  numeric  A numeric config override is wired as `${VAR:-<integer>}`.
           ConfigManager::applyEnvOverrides writes an empty value through
           and parses it as 0: for a pool size that is a startup failure,
           for a provider tier it means "disabled".

"Read by production code" has the caliber of arch-guard rule R5 -- every
`libs/*/include`, `libs/*/src` and `apps/server/src` source with comments
stripped, scanned for `"FULLA_..."` string literals. The file list and the
comment stripper are borrowed from tools/arch-guard/arch_guard.py.

Pure source scan (no YAML parser, no external packages).

Exit codes:
  0  all checks pass
  1  wiring gap detected
  2  environment/parse error (missing files, implausible extraction counts)

Usage:
  check_env_wiring.py [--repo ROOT] [--selftest]
"""

from __future__ import annotations

import argparse
import importlib.util
import re
import sys
import tempfile
from enum import Enum
from pathlib import Path
from typing import Dict, List, NamedTuple, Optional, Set, Tuple

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parent.parent

ARCH_GUARD = Path("tools/arch-guard/arch_guard.py")
CONFIG_TYPES = Path("libs/common/include/fulla/common/config/ConfigTypes.h")
COMPOSE_PROD = Path("deploy/docker/docker-compose.prod.yml")
COMPOSE_HA = Path("deploy/docker/docker-compose.ha.yml")
ENV_TEMPLATE = Path("deploy/env/docker.env.example")
HELM_HELPERS = Path("deploy/helm/fulla/templates/_helpers.tpl")
BACKEND_SERVICE = "fulla-backend"

# Tracking issue for the variables that are read by the backend but not
# exposed through an official deployment surface yet.
PENDING_ISSUE = "#537"


class Kind(str, Enum):
    """Why a variable is deliberately not wired on a surface."""

    # Pre-1.3.0 spelling of a canonical name; the server still accepts it so
    # an upgraded deployment's env file keeps working.
    DEPRECATED_ALIAS = "deprecated-alias"
    # Deployment-topology selector. The single-node compose stack keeps the
    # in-memory defaults; docker-compose.ha.yml and Helm `ha.enabled` set it.
    TOPOLOGY = "topology-selector"
    # Known gap, tracked in PENDING_ISSUE.
    PENDING = "not-exposed-yet"
    # The surface offers the same setting through another mechanism.
    REPLACED = "replaced-on-this-surface"


# Variables the backend reads that compose does not pass (each with a reason).
NOT_PASSED_BY_COMPOSE: Dict[str, Tuple[Kind, str]] = {
    "FULLA_VUE_CLIENT_SECRET": (Kind.DEPRECATED_ALIAS, "use FULLA_PORTAL_CLIENT_SECRET"),
    "FULLA_VUE_REDIRECT_URI": (Kind.DEPRECATED_ALIAS, "use FULLA_PORTAL_REDIRECT_URI"),
    "FULLA_HA_MODE": (Kind.TOPOLOGY, "single-node stack: HA off"),
    "FULLA_SESSION_STORE": (Kind.TOPOLOGY, "single-node stack: in-memory sessions"),
    "FULLA_SHARED_STATE_BACKEND": (Kind.TOPOLOGY, "single-node stack: in-memory state"),
    "FULLA_DB_POOL_SIZE": (Kind.PENDING, "config default 4"),
    "FULLA_REDIS_POOL_SIZE": (Kind.PENDING, "config default 4"),
    "FULLA_MFA_TOTP_ISSUER": (Kind.PENDING, 'config default "Fulla"'),
    "FULLA_BOOTSTRAP_ADMIN_EMAIL": (Kind.PENDING, "config default"),
    "FULLA_RATE_LIMIT_BACKEND": (Kind.PENDING, "HA sub-selector; inherits FULLA_SHARED_STATE_BACKEND"),
    "FULLA_CONSENT_CHALLENGE_BACKEND": (Kind.PENDING, "HA sub-selector; inherits FULLA_SHARED_STATE_BACKEND"),
    "FULLA_SESSION_STATE_BACKEND": (Kind.PENDING, "HA sub-selector; inherits FULLA_SHARED_STATE_BACKEND"),
    "FULLA_WEBAUTHN_CHALLENGE_BACKEND": (Kind.PENDING, "HA sub-selector; inherits FULLA_SHARED_STATE_BACKEND"),
    "FULLA_OPEN_PLATFORM_ENABLED": (Kind.PENDING, "numeric 1/0"),
    "FULLA_OPEN_PLATFORM_REQUIRE_ORG": (Kind.PENDING, "numeric 1/0"),
    "FULLA_OPEN_PLATFORM_MAX_APPS_PER_USER": (Kind.PENDING, "numeric"),
    "FULLA_OPEN_PLATFORM_MAX_ORG_APPS": (Kind.PENDING, "numeric"),
    "FULLA_OPEN_PLATFORM_MAX_ORGS_PER_USER": (Kind.PENDING, "numeric"),
    "FULLA_OPEN_PLATFORM_MAX_REDIRECT_URIS": (Kind.PENDING, "numeric"),
    "FULLA_OPEN_PLATFORM_CREATION_RATE_PER_DAY": (Kind.PENDING, "numeric"),
    "FULLA_VAULT_ADDR": (Kind.PENDING, "secrets backend"),
    "FULLA_VAULT_ROLE_ID": (Kind.PENDING, "secrets backend"),
    "FULLA_VAULT_SECRET_ID": (Kind.PENDING, "secrets backend"),
    "FULLA_VAULT_SECRET_ID_FILE": (Kind.PENDING, "secrets backend; needs a mounted file"),
    "FULLA_LOG_FORMAT": (Kind.PENDING, "observability"),
    "FULLA_OTEL_ENABLED": (Kind.PENDING, "observability"),
    "FULLA_OTEL_ENDPOINT": (Kind.PENDING, "observability"),
}

# Variables compose passes to the backend that the Helm chart does not
# render under that name (each with a reason).
NOT_RENDERED_BY_HELM: Dict[str, Tuple[Kind, str]] = {
    "FULLA_PORTAL_CLIENT_SECRET": (Kind.DEPRECATED_ALIAS, "rendered as FULLA_VUE_CLIENT_SECRET"),
    "FULLA_PORTAL_REDIRECT_URI": (Kind.DEPRECATED_ALIAS, "rendered as FULLA_VUE_REDIRECT_URI"),
    "FULLA_SIGNING_KEY": (Kind.REPLACED, "the key is mounted from backend.jwtKey.existingSecret"),
    "FULLA_OAUTH2_LOGIN_URL": (Kind.PENDING, "no values key yet"),
    "FULLA_OAUTH2_CONSENT_URL": (Kind.PENDING, "no values key yet"),
    "FULLA_EXTERNAL_TIER_DOMESTIC": (Kind.PENDING, "no values key yet"),
    "FULLA_EXTERNAL_TIER_INTERNATIONAL": (Kind.PENDING, "no values key yet"),
    "FULLA_WEBAUTHN_RP_ID": (Kind.PENDING, "no values key yet"),
    "FULLA_WEBAUTHN_RP_NAME": (Kind.PENDING, "no values key yet"),
    "FULLA_WEBAUTHN_RP_ORIGINS": (Kind.PENDING, "no values key yet"),
    "FULLA_ADMIN_CONSOLE_REDIRECT_URI": (Kind.PENDING, "no values key yet"),
}

# Extraction sanity floors so a regex or layout regression fails loudly.
MIN_READ_VARIABLES = 20
MIN_PASSED_VARIABLES = 10

RE_LITERAL = re.compile(r'"(FULLA_[A-Z0-9_]+)"')
# A row of FULLA_ENV_OVERRIDES: {"json.path", "FULLA_NAME", <isNumeric>}.
RE_OVERRIDE_ROW = re.compile(
    r'\{\s*"(?P<path>[^"]+)"\s*,\s*"(?P<var>FULLA_[A-Z0-9_]+)"\s*,\s*(?P<numeric>true|false)\b'
)
RE_COMPOSE_ENTRY = re.compile(r"^(?:-\s*)?([A-Za-z_][A-Za-z0-9_]*)\s*[=:]\s*(.*)$")
RE_INTERPOLATION = re.compile(r"^\$\{(?P<name>[A-Za-z_][A-Za-z0-9_]*)(?::?(?P<op>[-+?])(?P<rest>.*))?\}$")
RE_TEMPLATE_ASSIGN = re.compile(r"^([A-Z][A-Z0-9_]*)=")
RE_HELM_KEY = re.compile(r"^\s*(FULLA_[A-Z0-9_]+):", re.MULTILINE)
RE_ISSUE_REF = re.compile(r"#\d+")


class Violation(NamedTuple):
    rule: str
    message: str


def load_arch_guard(repo: Path):
    """Import tools/arch-guard/arch_guard.py (a hyphenated directory: not importable by name)."""
    path = repo / ARCH_GUARD
    if not path.is_file():
        raise FileNotFoundError(f"arch-guard not found: {path}")
    return _import_module(path)


def _import_module(path: Path):
    spec = importlib.util.spec_from_file_location("fulla_arch_guard", path)
    if spec is None or spec.loader is None:
        raise ValueError(f"cannot import {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def read_variables(arch, repo: Path) -> Tuple[Dict[str, List[str]], Set[str]]:
    """Return ({variable: ["file:line", ...]}, {numeric override variables}).

    Every `"FULLA_..."` literal in production source counts as a read: the
    override table in ConfigTypes.h is the reader for its rows, and the other
    sites read through ConfigManager::getEnv / getProcessEnv.
    """
    sites: Dict[str, List[str]] = {}
    for path in arch.iter_env_read_files(repo):
        cleaned = arch.strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        rel = path.relative_to(repo).as_posix()
        for lineno, line in enumerate(cleaned.splitlines(), start=1):
            for match in RE_LITERAL.finditer(line):
                sites.setdefault(match.group(1), []).append(f"{rel}:{lineno}")

    numeric: Set[str] = set()
    types_rel = CONFIG_TYPES.as_posix()
    types_clean = arch.strip_comments((repo / CONFIG_TYPES).read_text(encoding="utf-8"))
    for match in RE_OVERRIDE_ROW.finditer(types_clean):
        sites.setdefault(match.group("var"), []).append(types_rel)
        if match.group("numeric") == "true":
            numeric.add(match.group("var"))
    return sites, numeric


def override_paths(arch, repo: Path) -> Dict[str, Set[str]]:
    """Return {variable: {config paths it overrides}} from FULLA_ENV_OVERRIDES."""
    cleaned = arch.strip_comments((repo / CONFIG_TYPES).read_text(encoding="utf-8"))
    table: Dict[str, Set[str]] = {}
    for match in RE_OVERRIDE_ROW.finditer(cleaned):
        table.setdefault(match.group("var"), set()).add(match.group("path"))
    return table


def compose_environment(text: str, service: str) -> Dict[str, str]:
    """Return {variable: raw value} from a service's `environment:` block.

    Handles both entry spellings (`- VAR=${VAR}` and `VAR: ${VAR}`). Values
    are the raw right-hand side; interpolation is parsed by the caller.
    """
    entries: Dict[str, str] = {}
    services_indent: Optional[int] = None
    in_service = False
    found = False
    env_indent: Optional[int] = None
    for raw in text.splitlines():
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if services_indent is None:
            if stripped == "services:":
                services_indent = indent
            continue
        if indent <= services_indent:
            break
        if indent == services_indent + 2:
            in_service = stripped == f"{service}:"
            found = found or in_service
            env_indent = None
            continue
        if not in_service:
            continue
        if env_indent is None:
            if stripped.split(":", 1)[0].strip() == "environment":
                env_indent = indent
            continue
        if indent <= env_indent:
            env_indent = None
            continue
        match = RE_COMPOSE_ENTRY.match(stripped)
        if match:
            entries[match.group(1)] = match.group(2).strip()
    if not found:
        raise ValueError(f"service {service!r} not found")
    return entries


def compose_interpolation(value: str) -> Tuple[bool, str, str]:
    """Classify a raw compose value.

    Returns (is_interpolation, operator, default_text). A plain constant such
    as `production` or `"redis"` is not an interpolation.
    """
    match = RE_INTERPOLATION.match(value.strip().strip("'\""))
    if not match:
        return False, "", ""
    return True, match.group("op") or "", match.group("rest") or ""


def check_repo(
    repo: Path,
    compose_waivers: Dict[str, Tuple[Kind, str]],
    helm_waivers: Dict[str, Tuple[Kind, str]],
    min_read: int = MIN_READ_VARIABLES,
    min_passed: int = MIN_PASSED_VARIABLES,
    arch=None,
) -> List[Violation]:
    """Return the wiring violations for `repo` (an empty list means pass).

    `arch` is the already-imported arch-guard module when the caller has one
    (the selftest scans a fixture tree but borrows the real module).
    """
    if arch is None:
        arch = load_arch_guard(repo)
    sites, numeric = read_variables(arch, repo)
    passed = compose_environment((repo / COMPOSE_PROD).read_text(encoding="utf-8"), BACKEND_SERVICE)
    if len(sites) < min_read or len(passed) < min_passed:
        raise ValueError(
            f"implausibly little extracted (read {len(sites)}, passed {len(passed)}); "
            "a regex or file layout change broke the scan"
        )
    paths = override_paths(arch, repo)

    errors: List[Violation] = []
    pending_used = any(kind == Kind.PENDING for kind, _ in compose_waivers.values()) or any(
        kind == Kind.PENDING for kind, _ in helm_waivers.values()
    )
    if pending_used and not RE_ISSUE_REF.fullmatch(PENDING_ISSUE):
        errors.append(Violation("compose", f"PENDING_ISSUE must reference the tracking issue, found {PENDING_ISSUE!r}"))

    # -- compose ------------------------------------------------------------
    for var in sorted(sites):
        if var in passed or var in compose_waivers:
            continue
        errors.append(Violation("compose", f"{var} is read ({sites[var][0]}) but {COMPOSE_PROD} does not pass it to {BACKEND_SERVICE}"))

    for var, (kind, _) in sorted(compose_waivers.items()):
        if var not in sites:
            errors.append(Violation("compose", f"stale waiver: {var} is no longer read by production code"))
            continue
        if var in passed:
            errors.append(Violation("compose", f"stale waiver: {var} is passed by compose"))
            continue
        if kind == Kind.DEPRECATED_ALIAS:
            canonical = [other for other, other_paths in paths.items() if other != var and paths.get(var) and other_paths & paths[var]]
            if not canonical or not any(c in passed for c in canonical):
                errors.append(Violation("compose", f"waiver for {var} claims a deprecated alias, but no canonical variable sharing its config path is passed by compose"))
        elif kind == Kind.TOPOLOGY:
            evidence = (repo / COMPOSE_HA).read_text(encoding="utf-8") + (repo / HELM_HELPERS).read_text(encoding="utf-8")
            if f'"{var}"' not in evidence and f"{var}:" not in evidence:
                errors.append(Violation("compose", f"waiver for {var} claims a topology selector, but neither {COMPOSE_HA} nor {HELM_HELPERS} sets it"))

    # -- template -----------------------------------------------------------
    compose_text = (repo / COMPOSE_PROD).read_text(encoding="utf-8")
    for line in (repo / ENV_TEMPLATE).read_text(encoding="utf-8").splitlines():
        match = RE_TEMPLATE_ASSIGN.match(line)
        if not match:
            continue
        name = match.group(1)
        if not re.search(r"\$\{" + re.escape(name) + r"[}:?+\-]", compose_text):
            errors.append(Violation("template", f"{ENV_TEMPLATE} assigns {name} but {COMPOSE_PROD} never references it"))

    # -- helm ---------------------------------------------------------------
    helm_text = (repo / HELM_HELPERS).read_text(encoding="utf-8")
    rendered = set(RE_HELM_KEY.findall(helm_text))
    for var in sorted(passed):
        if var.startswith("FULLA_") and var not in rendered and var not in helm_waivers:
            errors.append(Violation("helm", f"{var} is passed by compose but {HELM_HELPERS} does not render it"))
    for var, (kind, _) in sorted(helm_waivers.items()):
        if var in rendered:
            errors.append(Violation("helm", f"stale waiver: {var} is rendered by Helm"))
        elif var not in passed:
            errors.append(Violation("helm", f"stale waiver: {var} is no longer passed by compose"))
        elif kind == Kind.DEPRECATED_ALIAS:
            aliases = [other for other, other_paths in paths.items() if other != var and paths.get(var) and other_paths & paths[var]]
            if not any(alias in rendered for alias in aliases):
                errors.append(Violation("helm", f"waiver for {var} claims a deprecated alias, but Helm renders no variable sharing its config path"))

    # -- numeric ------------------------------------------------------------
    for var in sorted(numeric):
        if var not in passed:
            continue
        is_interp, op, default = compose_interpolation(passed[var])
        if not is_interp or op != "-" or not re.fullmatch(r"-?\d+", default):
            errors.append(Violation("numeric", f"{var} is a numeric override and must be wired as ${{{var}:-<integer>}}; found `{passed[var]}` (an empty value parses as 0)"))

    return errors


def _run_selftest() -> int:
    """Exercise every rule on a synthetic repository."""
    arch = load_arch_guard(REPO_DEFAULT)

    def write(rel: str, text: str) -> None:
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    compose_waivers: Dict[str, Tuple[Kind, str]] = {
        "FULLA_VUE_CLIENT_SECRET": (Kind.DEPRECATED_ALIAS, "use FULLA_PORTAL_CLIENT_SECRET"),
        "FULLA_HA_MODE": (Kind.TOPOLOGY, "single-node stack"),
        "FULLA_OTEL_ENDPOINT": (Kind.PENDING, "observability"),
        "FULLA_GONE": (Kind.PENDING, "removed from the code"),
    }
    helm_waivers: Dict[str, Tuple[Kind, str]] = {}

    def compose_text(pool_line: str) -> str:
        return (
            "services:\n"
            "  nginx:\n"
            "    environment:\n"
            "      - FULLA_DATA_ENCRYPTION_KEYS=not-the-backend-service\n"
            "  fulla-backend:\n"
            "    environment:\n"
            "      # a comment inside the block\n"
            "      - FULLA_ISSUER=${FULLA_ISSUER}\n"
            f"      - {pool_line}\n"
            "      - FULLA_PORTAL_CLIENT_SECRET=${FULLA_PORTAL_CLIENT_SECRET:?required}\n"
            "      - FULLA_DATA_ENCRYPTION_KEYS=${FULLA_DATA_ENCRYPTION_KEYS:-}\n"
            "    volumes:\n"
            "      - keys:/app/keys\n"
        )

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(
            "libs/common/include/fulla/common/config/ConfigTypes.h",
            '{ {"db_clients.0.number_of_connections", "FULLA_DB_POOL_SIZE", true},\n'
            '   {"custom_config.metadata.issuer", "FULLA_ISSUER", false},\n'
            '   {"plugins.p.secret", "FULLA_PORTAL_CLIENT_SECRET", false},\n'
            '   {"plugins.p.secret", "FULLA_VUE_CLIENT_SECRET", false} }\n',
        )
        write(
            "libs/drogon/src/reader.cc",
            '#include <cstddef>\n'
            '// "FULLA_ONLY_IN_A_COMMENT" must not count as a read\n'
            'const char *a() { return getProcessEnv("FULLA_DATA_ENCRYPTION_KEYS"); }\n'
            'const char *b() { return getProcessEnv("FULLA_HA_MODE"); }\n'
            'const char *c() { return getEnv("FULLA_OTEL_ENDPOINT"); }\n',
        )
        write("libs/drogon/test/Fixture.cc", 'const char *t() { return getEnv("FULLA_TEST_TREE_ONLY"); }\n')
        write("apps/server/src/main.cc", 'const char *m() { return getProcessEnv("FULLA_ISSUER"); }\n')
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-}"))
        write(COMPOSE_HA.as_posix(), "services:\n  fulla-backend-1:\n    environment:\n      FULLA_HA_MODE: \"true\"\n")
        write(ENV_TEMPLATE.as_posix(), "FULLA_ISSUER=https://auth.example.com\nFULLA_DEAD=\n")
        helm_helpers = '{{- define "x" -}}\nFULLA_ISSUER: {{ .Values.issuer | quote }}\nFULLA_DB_POOL_SIZE: {{ .Values.backend.dbPoolSize | toString | quote }}\n%s{{- end }}\n'
        write(HELM_HELPERS.as_posix(), helm_helpers % "")

        def check(compose: Dict[str, Tuple[Kind, str]], helm: Dict[str, Tuple[Kind, str]]) -> List[Violation]:
            return check_repo(root, compose, helm, min_read=0, min_passed=0, arch=arch)

        helm_pending = {"FULLA_DATA_ENCRYPTION_KEYS": (Kind.PENDING, "tracked"), "FULLA_PORTAL_CLIENT_SECRET": (Kind.PENDING, "tracked")}
        live_waivers = {k: v for k, v in compose_waivers.items() if k != "FULLA_GONE"}

        # Case 1: one violation per rule, plus the stale waiver.
        sites, numeric = read_variables(arch, root)
        assert set(sites) == {"FULLA_DB_POOL_SIZE", "FULLA_ISSUER", "FULLA_PORTAL_CLIENT_SECRET", "FULLA_VUE_CLIENT_SECRET", "FULLA_DATA_ENCRYPTION_KEYS", "FULLA_HA_MODE", "FULLA_OTEL_ENDPOINT"}, sites
        assert numeric == {"FULLA_DB_POOL_SIZE"}, numeric
        errors = check(compose_waivers, helm_waivers)
        rules = sorted(v.rule for v in errors)
        assert rules == ["compose", "helm", "helm", "numeric", "template"], errors
        assert any("FULLA_GONE" in v.message for v in errors if v.rule == "compose"), errors
        assert {v.message.split(" is passed")[0] for v in errors if v.rule == "helm"} == {"FULLA_DATA_ENCRYPTION_KEYS", "FULLA_PORTAL_CLIENT_SECRET"}, errors
        assert any("FULLA_DEAD" in v.message for v in errors if v.rule == "template"), errors

        # Case 2: integer default, Helm waivers, clean template -> pass.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}"))
        write(ENV_TEMPLATE.as_posix(), "FULLA_ISSUER=https://auth.example.com\n")
        errors = check(live_waivers, helm_pending)
        assert not errors, errors

        # Case 3: the canonical name of an aliased variable stops being
        # passed -> the alias waiver and the Helm waiver both go stale.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}").replace("      - FULLA_PORTAL_CLIENT_SECRET=${FULLA_PORTAL_CLIENT_SECRET:?required}\n", ""))
        errors = check(live_waivers, helm_pending)
        assert any(v.rule == "compose" and "deprecated alias" in v.message for v in errors), errors
        assert any(v.rule == "helm" and "stale" in v.message and "FULLA_PORTAL_CLIENT_SECRET" in v.message for v in errors), errors

        # Case 4: Helm renders the variable under its deprecated alias -> the
        # waiver holds only while that alias is really rendered.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}"))
        helm_alias = {"FULLA_DATA_ENCRYPTION_KEYS": (Kind.PENDING, "tracked"), "FULLA_PORTAL_CLIENT_SECRET": (Kind.DEPRECATED_ALIAS, "rendered as FULLA_VUE_CLIENT_SECRET")}
        write(HELM_HELPERS.as_posix(), helm_helpers % "FULLA_VUE_CLIENT_SECRET: {{ .Values.secret | quote }}\n")
        errors = check(live_waivers, helm_alias)
        assert not errors, errors
        write(HELM_HELPERS.as_posix(), helm_helpers % "")
        errors = check(live_waivers, helm_alias)
        assert any(v.rule == "helm" and "deprecated alias" in v.message for v in errors), errors

    print("[+] check_env_wiring.py selftest passed")
    return 0


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description="Check backend environment variable wiring.")
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT, help="Repository root")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit tests")
    args = parser.parse_args(argv)

    if args.selftest:
        return _run_selftest()

    try:
        errors = check_repo(args.repo, NOT_PASSED_BY_COMPOSE, NOT_RENDERED_BY_HELM)
    except (OSError, ValueError) as exc:
        print(f"[-] env wiring check error: {exc}", file=sys.stderr)
        return 2

    if errors:
        print("[-] env wiring check failed:", file=sys.stderr)
        for err in errors:
            print(f"    - [{err.rule}] {err.message}", file=sys.stderr)
        return 1

    print("[+] env wiring check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
