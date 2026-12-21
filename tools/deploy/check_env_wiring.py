#!/usr/bin/env python3
"""Backend environment wiring gate (#492).

A variable the backend reads is only configurable in a deployment surface if
that surface passes it into the container. `docker compose --env-file`
interpolates `${VAR}` but never injects the file into the container: a
variable reaches the process only when the service's `environment:` lists
it. v1.8.0 shipped four compliance variables that the server read and the
docs described, but neither compose nor Helm passed them, so an operator who
set them got silence (#492).

Seven rules keep the surfaces in agreement:

  compose  Every FULLA_* variable read by production code is passed by the
           backend service of deploy/docker/docker-compose.prod.yml, or is
           waived below with a reason.
  template Every variable deploy/env/docker.env.example assigns is
           referenced by that compose file: the template never promises what
           compose does not consume.
  helm     Every variable compose passes to the backend is rendered by
           deploy/helm/fulla/templates/_helpers.tpl, or is waived below.
  helm-secret  No credential lands in the chart's ConfigMap
           (fulla.backendConfigData), and the migration hook's Secret --
           which stays in etcd until the next install/upgrade -- renders
           exactly MIGRATION_SECRETS, the set the compose `migrate` service
           gets.
  migrate  Every compose `migrate` service carries a signing-key source that
           cannot resolve to an empty value. `--migrate-only` runs
           ConfigManager::validate() before touching the schema, and
           production refuses a configuration without one.
  ha       The docker-compose.ha.yml replicas pass no variable the backend
           does not read, wire numeric overrides like the single-node file,
           and all carry the compliance keys: each replica must decrypt
           what the others encrypted.
  numeric  A numeric config override is wired as `${VAR:-<integer>}` or as
           an integer literal. ConfigManager::applyEnvOverrides writes an
           empty value through and parses it as 0: for a pool size that is
           a startup failure, for a provider tier it means "disabled".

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
MIGRATION_JOB = Path("deploy/helm/fulla/templates/migration-job.yaml")
BACKEND_SERVICE = "fulla-backend"
MIGRATE_SERVICE = "migrate"

HELM_CONFIG_DEFINE = "fulla.backendConfigData"
HELM_MIGRATION_DEFINE = "fulla.migrationSecretData"
HELM_SECRET_DEFINE = "fulla.backendSecretData"

# What the migration hook's Secret may carry: the credentials the compose
# `migrate` service gets as well. (The chart emits the portal secret under
# its pre-rename spelling until #544.)
MIGRATION_SECRETS: Set[str] = {
    "FULLA_DB_PASSWORD",
    "FULLA_REDIS_PASSWORD",
    "FULLA_VUE_CLIENT_SECRET",
}

# Names that look like credentials wherever they are rendered. Suffix-based,
# so a new secret has to be named like one to be caught.
RE_SECRET_NAME = re.compile(r"_(KEY|KEYS|SECRET|SECRETS|PASSWORD)$")

# A declared source satisfies ConfigManager::validate() in production; the
# key file and the inline PEM are the two the compose files can provide.
SIGNING_KEY_SOURCES = ("FULLA_JWT_KEY_PATH", "FULLA_SIGNING_KEY")

# Read once per start and shared by every replica: a replica without the
# ring cannot decrypt what another one encrypted, and one without the blind
# index key cannot find users the others indexed.
SHARED_BY_REPLICAS: Set[str] = {
    "FULLA_DATA_ENCRYPTION_KEYS",
    "FULLA_DATA_ENCRYPTION_ACTIVE_KID",
    "FULLA_EMAIL_BLIND_INDEX_KEY",
    "FULLA_AUDIT_CHAIN_STREAM_ID",
}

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
RE_HELM_ACTION = re.compile(r"\{\{-?\s*(?P<body>.*?)\s*-?\}\}", re.DOTALL)
RE_HELM_DEFINE = re.compile(r'define\s+"(?P<name>[^"]+)"')
RE_YAML_ALIAS = re.compile(r"\*([A-Za-z0-9_]+)")
RE_INTEGER = re.compile(r"-?\d+")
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


def strip_inline_comment(value: str) -> str:
    """Drop a trailing `# comment`, honoring quotes (`${VAR:?a #1}` keeps its #)."""
    quote = ""
    for index, char in enumerate(value):
        if quote:
            if char == quote:
                quote = ""
        elif char in "'\"":
            quote = char
        elif char == "#" and (index == 0 or value[index - 1].isspace()):
            return value[:index].rstrip()
    return value.rstrip()


def compose_services(text: str) -> List[str]:
    """Return the service names declared under the top-level `services:`."""
    names: List[str] = []
    services_indent: Optional[int] = None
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
            names.append(stripped.split(":", 1)[0].strip())
    return names


def compose_environment(text: str, service: str) -> Dict[str, str]:
    """Return {variable: raw value} from a service's `environment:` block.

    Handles both entry spellings (`- VAR=${VAR}` and `VAR: ${VAR}`), trailing
    inline comments, and an alias to a YAML anchor (`environment:
    *ha_backend_env`), which resolves to the anchored block. Values are the
    raw right-hand side; interpolation is parsed by the caller.
    """
    lines = text.splitlines()
    entries: Dict[str, str] = {}
    services_indent: Optional[int] = None
    in_service = False
    found = False
    env_indent: Optional[int] = None
    from_alias = False
    index = 0
    while index < len(lines):
        raw = lines[index]
        index += 1
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if env_indent is not None:
            if indent <= env_indent:
                if from_alias:
                    break
                env_indent = None
                continue
            match = RE_COMPOSE_ENTRY.match(stripped)
            if match:
                entries[match.group(1)] = strip_inline_comment(match.group(2))
            continue
        if services_indent is None:
            if stripped == "services:":
                services_indent = indent
            continue
        if indent <= services_indent:
            break
        if indent == services_indent + 2:
            in_service = stripped == f"{service}:"
            found = found or in_service
            continue
        if not in_service:
            continue
        key, _, value = stripped.partition(":")
        if key.strip() != "environment":
            continue
        alias = RE_YAML_ALIAS.fullmatch(value.strip())
        if not alias:
            env_indent = indent
            continue
        anchor = re.compile(r"&" + re.escape(alias.group(1)) + r"(?=\s|$)")
        for other, candidate in enumerate(lines):
            if anchor.search(candidate):
                env_indent = len(candidate) - len(candidate.lstrip(" "))
                from_alias = True
                index = other + 1
                break
        else:
            raise ValueError(f"environment alias *{alias.group(1)} of service {service!r} has no anchor")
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


def helm_defines(text: str) -> Dict[str, str]:
    """Return {name: body} of the chart's `define` blocks.

    Tracks the nested if/range/with blocks so a body is not cut short at an
    inner `end`. The body keeps the literal text between the actions, which
    is where the rendered keys are.
    """
    defines: Dict[str, str] = {}
    name: Optional[str] = None
    depth = 0
    parts: List[str] = []
    cursor = 0
    for action in RE_HELM_ACTION.finditer(text):
        if name is not None:
            parts.append(text[cursor:action.start()])
        cursor = action.end()
        code = action.group("body").strip()
        if code.startswith("/*"):
            continue
        words = code.split()
        if name is None:
            match = RE_HELM_DEFINE.fullmatch(code)
            if match:
                name, depth, parts = match.group("name"), 1, []
            continue
        if words[0] in ("if", "range", "with", "block", "define"):
            depth += 1
        elif words[0] == "end":
            depth -= 1
            if depth == 0:
                defines[name] = "".join(parts)
                name = None
    return defines


def numeric_wiring(var: str, value: str, surface: str) -> Optional[Violation]:
    """Return a violation when a numeric override can reach the config empty.

    `${VAR:-<integer>}` and an integer literal are the only safe spellings.
    """
    if RE_INTEGER.fullmatch(value.strip().strip("'\"")):
        return None
    is_interp, op, default = compose_interpolation(value)
    if not is_interp or op != "-" or not RE_INTEGER.fullmatch(default):
        return Violation(
            "numeric",
            f"{var} is a numeric override and {surface} must wire it as ${{{var}:-<integer>}} "
            f"or an integer literal; found `{value}` (an empty value parses as 0)",
        )
    return None


def signing_source_is_declared(env: Dict[str, str]) -> bool:
    """Return whether `env` carries a signing-key source that cannot be empty.

    validate() counts an env key or path only when it is non-empty, and the
    shipped config.prod.json declares neither a key path nor a keystore, so
    a wiring that can resolve to "" leaves production validation nothing.
    """
    for source in SIGNING_KEY_SOURCES:
        value = env.get(source, "").strip()
        if not value.startswith("$"):
            if value.strip("'\""):
                return True  # a literal path
            continue
        is_interp, op, default = compose_interpolation(value)
        if not is_interp:
            continue
        if op == "?" or (op == "-" and default.strip().strip("'\"")):
            return True  # ${VAR:?message} refuses empty; ${VAR:-<default>} has one
    return False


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
    compose_text = (repo / COMPOSE_PROD).read_text(encoding="utf-8")
    ha_text = (repo / COMPOSE_HA).read_text(encoding="utf-8")
    helm_text = (repo / HELM_HELPERS).read_text(encoding="utf-8")
    passed = compose_environment(compose_text, BACKEND_SERVICE)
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
            evidence = ha_text + helm_text
            if f'"{var}"' not in evidence and f"{var}:" not in evidence:
                errors.append(Violation("compose", f"waiver for {var} claims a topology selector, but neither {COMPOSE_HA} nor {HELM_HELPERS} sets it"))

    # -- template -----------------------------------------------------------
    for line in (repo / ENV_TEMPLATE).read_text(encoding="utf-8").splitlines():
        match = RE_TEMPLATE_ASSIGN.match(line)
        if not match:
            continue
        name = match.group(1)
        if not re.search(r"\$\{" + re.escape(name) + r"[}:?+\-]", compose_text):
            errors.append(Violation("template", f"{ENV_TEMPLATE} assigns {name} but {COMPOSE_PROD} never references it"))

    # -- helm ---------------------------------------------------------------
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

    # -- helm-secret --------------------------------------------------------
    defines = helm_defines(helm_text)
    for define in (HELM_CONFIG_DEFINE, HELM_MIGRATION_DEFINE, HELM_SECRET_DEFINE):
        if define not in defines:
            raise ValueError(f"{HELM_HELPERS} no longer defines {define!r}")
    for var in RE_HELM_KEY.findall(defines[HELM_CONFIG_DEFINE]):
        if RE_SECRET_NAME.search(var):
            errors.append(Violation("helm-secret", f"{var} looks like a credential but {HELM_CONFIG_DEFINE} renders it into the ConfigMap; it belongs in {HELM_SECRET_DEFINE}"))
    migration_keys = set(RE_HELM_KEY.findall(defines[HELM_MIGRATION_DEFINE]))
    if migration_keys != MIGRATION_SECRETS:
        errors.append(Violation("helm-secret", f"{HELM_MIGRATION_DEFINE} renders {sorted(migration_keys)} but must render exactly {sorted(MIGRATION_SECRETS)}: the migration hook's Secret is retained until the next install/upgrade"))
    job_text = (repo / MIGRATION_JOB).read_text(encoding="utf-8")
    if f'include "{HELM_SECRET_DEFINE}"' in job_text or f'include "{HELM_MIGRATION_DEFINE}"' not in job_text:
        errors.append(Violation("helm-secret", f"{MIGRATION_JOB} must mount the hook Secret from {HELM_MIGRATION_DEFINE} only, not from {HELM_SECRET_DEFINE}"))

    # -- migrate ------------------------------------------------------------
    for path, text in ((COMPOSE_PROD, compose_text), (COMPOSE_HA, ha_text)):
        migrate_env = compose_environment(text, MIGRATE_SERVICE)
        if not signing_source_is_declared(migrate_env):
            errors.append(Violation("migrate", f"{path.as_posix()} wires none of {' / '.join(SIGNING_KEY_SOURCES)} to {MIGRATE_SERVICE} with a non-empty value: --migrate-only runs ConfigManager::validate(), which refuses production without a signing-key source (the shipped config declares none)"))

    # -- ha -----------------------------------------------------------------
    replicas = [service for service in compose_services(ha_text) if service.startswith(BACKEND_SERVICE)]
    if not replicas:
        raise ValueError(f"no {BACKEND_SERVICE}* service found in {COMPOSE_HA}")
    for service in replicas:
        replica_env = compose_environment(ha_text, service)
        for var, value in sorted(replica_env.items()):
            if var in numeric:
                violation = numeric_wiring(var, value, f"{COMPOSE_HA} ({service})")
                if violation:
                    errors.append(violation)
            elif var.startswith("FULLA_") and var not in sites:
                errors.append(Violation("ha", f"{COMPOSE_HA} passes {var} to {service} but no production code reads it"))
        missing = SHARED_BY_REPLICAS - replica_env.keys()
        if missing:
            errors.append(Violation("ha", f"{COMPOSE_HA} does not pass {sorted(missing)} to {service}; every replica needs the same compliance keys"))

    # -- numeric ------------------------------------------------------------
    for var in sorted(numeric):
        if var not in passed:
            continue
        violation = numeric_wiring(var, passed[var], COMPOSE_PROD.as_posix())
        if violation:
            errors.append(violation)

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
        "FULLA_VUE_REDIRECT_URI": (Kind.DEPRECATED_ALIAS, "use FULLA_PORTAL_REDIRECT_URI"),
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
            "      - FULLA_PORTAL_REDIRECT_URI=${FULLA_PORTAL_REDIRECT_URI}\n"
            "      - FULLA_PORTAL_CLIENT_SECRET=${FULLA_PORTAL_CLIENT_SECRET:?required}\n"
            "      - FULLA_DATA_ENCRYPTION_KEYS=${FULLA_DATA_ENCRYPTION_KEYS:-}\n"
            "      - FULLA_DATA_ENCRYPTION_ACTIVE_KID=${FULLA_DATA_ENCRYPTION_ACTIVE_KID:-}\n"
            "      - FULLA_EMAIL_BLIND_INDEX_KEY=${FULLA_EMAIL_BLIND_INDEX_KEY:-}\n"
            "      - FULLA_AUDIT_CHAIN_STREAM_ID=${FULLA_AUDIT_CHAIN_STREAM_ID:-}\n"
            "    volumes:\n"
            "      - keys:/app/keys\n"
            "  migrate:\n"
            "    environment:\n"
            "      - FULLA_DB_PASSWORD=${FULLA_DB_PASSWORD}\n"
            "      - FULLA_REDIS_PASSWORD=${FULLA_REDIS_PASSWORD}\n"
            "      - FULLA_PORTAL_CLIENT_SECRET=${FULLA_PORTAL_CLIENT_SECRET}\n"
            "      - FULLA_JWT_KEY_PATH=${FULLA_JWT_KEY_PATH:-/app/keys/signing.pem}\n"
        )

    ha_shared = (
        "        FULLA_DATA_ENCRYPTION_KEYS: ${FULLA_DATA_ENCRYPTION_KEYS:-}\n"
        "        FULLA_DATA_ENCRYPTION_ACTIVE_KID: ${FULLA_DATA_ENCRYPTION_ACTIVE_KID:-}\n"
        "        FULLA_EMAIL_BLIND_INDEX_KEY: ${FULLA_EMAIL_BLIND_INDEX_KEY:-}\n"
        "        FULLA_AUDIT_CHAIN_STREAM_ID: ${FULLA_AUDIT_CHAIN_STREAM_ID:-}\n"
    )

    def ha_text(replica_extra: str = ha_shared, migrate_line: str = "        FULLA_JWT_KEY_PATH: /app/keys/signing.pem\n") -> str:
        return (
            "services:\n"
            "  migrate:\n"
            "    environment:\n"
            "      FULLA_ENV: development\n"
            f"{migrate_line}"
            "  fulla-backend-1:\n"
            "    environment: &ha_backend_env\n"
            "      FULLA_HA_MODE: \"true\"\n"
            "      FULLA_DB_POOL_SIZE: \"4\"\n"
            f"{replica_extra}"
            "    volumes:\n"
            "      - keys:/app/keys\n"
            "  fulla-backend-2:\n"
            "    environment: *ha_backend_env\n"
        )

    def helm_text(config_extra: str = "", migration_extra: str = "") -> str:
        return (
            '{{- define "fulla.backendConfigData" -}}\n'
            "FULLA_ISSUER: {{ .Values.issuer | quote }}\n"
            "FULLA_DB_POOL_SIZE: {{ .Values.backend.dbPoolSize | toString | quote }}\n"
            "FULLA_PORTAL_REDIRECT_URI: {{ .Values.backend.portalRedirectUri | quote }}\n"
            "FULLA_DATA_ENCRYPTION_ACTIVE_KID: {{ .Values.backend.dataEncryptionActiveKid | quote }}\n"
            "FULLA_AUDIT_CHAIN_STREAM_ID: {{ .Values.backend.auditChainStreamId | quote }}\n"
            f"{config_extra}{{{{- end }}}}\n"
            '{{- define "fulla.migrationSecretData" -}}\n'
            "FULLA_DB_PASSWORD: {{ .Values.secrets.dbPassword | quote }}\n"
            "FULLA_REDIS_PASSWORD: {{ .Values.secrets.redisPassword | quote }}\n"
            "FULLA_VUE_CLIENT_SECRET: {{ .Values.secrets.vueClientSecret | quote }}\n"
            f"{migration_extra}{{{{- end }}}}\n"
            '{{- define "fulla.backendSecretData" -}}\n'
            '{{- include "fulla.migrationSecretData" . }}\n'
            "FULLA_EMAIL_BLIND_INDEX_KEY: {{ .Values.secrets.emailBlindIndexKey | quote }}\n"
            "{{- end }}\n"
        )

    def job_text(define: str = HELM_MIGRATION_DEFINE) -> str:
        return f"stringData:\n  {{{{- include \"{define}\" . | nindent 2 }}}}\n"

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(
            "libs/common/include/fulla/common/config/ConfigTypes.h",
            '{ {"db_clients.0.number_of_connections", "FULLA_DB_POOL_SIZE", true},\n'
            '   {"custom_config.metadata.issuer", "FULLA_ISSUER", false},\n'
            '   {"plugins.p.secret", "FULLA_PORTAL_CLIENT_SECRET", false},\n'
            '   {"plugins.p.secret", "FULLA_VUE_CLIENT_SECRET", false},\n'
            '   {"custom_config.portal.redirect", "FULLA_PORTAL_REDIRECT_URI", false},\n'
            '   {"custom_config.portal.redirect", "FULLA_VUE_REDIRECT_URI", false} }\n',
        )
        write(
            "libs/drogon/src/reader.cc",
            '#include <cstddef>\n'
            '// "FULLA_ONLY_IN_A_COMMENT" must not count as a read\n'
            'const char *a() { return getProcessEnv("FULLA_DATA_ENCRYPTION_KEYS"); }\n'
            'const char *b() { return getProcessEnv("FULLA_HA_MODE"); }\n'
            'const char *c() { return getEnv("FULLA_OTEL_ENDPOINT"); }\n'
            'const char *d() { return getEnv("FULLA_DATA_ENCRYPTION_ACTIVE_KID"); }\n'
            'const char *e() { return getEnv("FULLA_EMAIL_BLIND_INDEX_KEY"); }\n'
            'const char *f() { return getEnv("FULLA_AUDIT_CHAIN_STREAM_ID"); }\n'
            'const char *g() { return getEnv("FULLA_VUE_REDIRECT_URI"); }\n',
        )
        write("libs/drogon/test/Fixture.cc", 'const char *t() { return getEnv("FULLA_TEST_TREE_ONLY"); }\n')
        write("apps/server/src/main.cc", 'const char *m() { return getProcessEnv("FULLA_ISSUER"); }\n')
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-}"))
        write(COMPOSE_HA.as_posix(), ha_text())
        write(ENV_TEMPLATE.as_posix(), "FULLA_ISSUER=https://auth.example.com\nFULLA_DEAD=\n")
        write(HELM_HELPERS.as_posix(), helm_text())
        write(MIGRATION_JOB.as_posix(), job_text())

        def check(compose: Dict[str, Tuple[Kind, str]], helm: Dict[str, Tuple[Kind, str]]) -> List[Violation]:
            return check_repo(root, compose, helm, min_read=0, min_passed=0, arch=arch)

        def messages(rule: str, errors: List[Violation]) -> List[str]:
            return [v.message for v in errors if v.rule == rule]

        helm_pending = {"FULLA_DATA_ENCRYPTION_KEYS": (Kind.PENDING, "tracked"), "FULLA_PORTAL_CLIENT_SECRET": (Kind.PENDING, "tracked")}
        live_waivers = {k: v for k, v in compose_waivers.items() if k != "FULLA_GONE"}

        # Case 1: one violation per rule, plus the stale waiver.
        sites, numeric = read_variables(arch, root)
        assert set(sites) == {
            "FULLA_DB_POOL_SIZE",
            "FULLA_ISSUER",
            "FULLA_PORTAL_CLIENT_SECRET",
            "FULLA_PORTAL_REDIRECT_URI",
            "FULLA_VUE_CLIENT_SECRET",
            "FULLA_VUE_REDIRECT_URI",
            "FULLA_DATA_ENCRYPTION_KEYS",
            "FULLA_DATA_ENCRYPTION_ACTIVE_KID",
            "FULLA_EMAIL_BLIND_INDEX_KEY",
            "FULLA_AUDIT_CHAIN_STREAM_ID",
            "FULLA_HA_MODE",
            "FULLA_OTEL_ENDPOINT",
        }, sites
        assert numeric == {"FULLA_DB_POOL_SIZE"}, numeric
        errors = check(compose_waivers, helm_waivers)
        rules = sorted(v.rule for v in errors)
        assert rules == ["compose", "helm", "helm", "numeric", "template"], errors
        assert any("FULLA_GONE" in m for m in messages("compose", errors)), errors
        assert {m.split(" is passed")[0] for m in messages("helm", errors)} == {"FULLA_DATA_ENCRYPTION_KEYS", "FULLA_PORTAL_CLIENT_SECRET"}, errors
        assert any("FULLA_DEAD" in m for m in messages("template", errors)), errors

        # Case 2: integer default (behind an inline comment), Helm waivers,
        # clean template -> pass.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}   # connections"))
        write(ENV_TEMPLATE.as_posix(), "FULLA_ISSUER=https://auth.example.com\n")
        errors = check(live_waivers, helm_pending)
        assert not errors, errors

        # Case 2b: an integer literal is just as safe.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=8"))
        errors = check(live_waivers, helm_pending)
        assert not errors, errors

        # Case 3: the canonical name of an aliased variable stops being
        # passed -> the alias waiver and the Helm waiver both go stale.
        portal_line = "      - FULLA_PORTAL_CLIENT_SECRET=${FULLA_PORTAL_CLIENT_SECRET:?required}\n"
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}").replace(portal_line, ""))
        errors = check(live_waivers, helm_pending)
        assert any(v.rule == "compose" and "deprecated alias" in v.message for v in errors), errors
        assert any(v.rule == "helm" and "stale" in v.message and "FULLA_PORTAL_CLIENT_SECRET" in v.message for v in errors), errors

        # Case 4: Helm renders the variable under its deprecated alias -> the
        # waiver holds only while that alias is really rendered.
        write(COMPOSE_PROD.as_posix(), compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}"))
        redirect_line = "FULLA_PORTAL_REDIRECT_URI: {{ .Values.backend.portalRedirectUri | quote }}\n"
        helm_alias = {"FULLA_DATA_ENCRYPTION_KEYS": (Kind.PENDING, "tracked"), "FULLA_PORTAL_CLIENT_SECRET": (Kind.PENDING, "tracked"), "FULLA_PORTAL_REDIRECT_URI": (Kind.DEPRECATED_ALIAS, "rendered as FULLA_VUE_REDIRECT_URI")}
        write(HELM_HELPERS.as_posix(), helm_text().replace(redirect_line, "FULLA_VUE_REDIRECT_URI: {{ .Values.backend.vueRedirectUri | quote }}\n"))
        errors = check(live_waivers, helm_alias)
        assert not errors, errors
        write(HELM_HELPERS.as_posix(), helm_text().replace(redirect_line, ""))
        errors = check(live_waivers, helm_alias)
        assert any(v.rule == "helm" and "deprecated alias" in v.message for v in errors), errors
        write(HELM_HELPERS.as_posix(), helm_text())

        # Case 5: a credential in the ConfigMap, an extra entry or a missing
        # one in the migration Secret, the hook Job reading the full Secret.
        write(HELM_HELPERS.as_posix(), helm_text(config_extra="FULLA_SMTP_PASSWORD: {{ .Values.secrets.smtpPassword | quote }}\n"))
        errors = check(live_waivers, helm_pending)
        assert messages("helm-secret", errors) == ["FULLA_SMTP_PASSWORD looks like a credential but fulla.backendConfigData renders it into the ConfigMap; it belongs in fulla.backendSecretData"], errors
        write(HELM_HELPERS.as_posix(), helm_text(migration_extra="FULLA_SMTP_PASSWORD: {{ .Values.secrets.smtpPassword | quote }}\n"))
        errors = check(live_waivers, helm_pending)
        assert len(messages("helm-secret", errors)) == 1 and "FULLA_SMTP_PASSWORD" in messages("helm-secret", errors)[0] and "FULLA_VUE_CLIENT_SECRET" in messages("helm-secret", errors)[0], errors
        write(HELM_HELPERS.as_posix(), helm_text())
        write(MIGRATION_JOB.as_posix(), job_text(HELM_SECRET_DEFINE))
        errors = check(live_waivers, helm_pending)
        assert len(messages("helm-secret", errors)) == 1 and "must mount the hook Secret" in messages("helm-secret", errors)[0], errors
        write(MIGRATION_JOB.as_posix(), job_text())

        # Case 6: a migrate service without a signing-key source -- absent,
        # or present but able to resolve to an empty value.
        sign_line = "      - FULLA_JWT_KEY_PATH=${FULLA_JWT_KEY_PATH:-/app/keys/signing.pem}\n"
        migrate_message = f" wires none of FULLA_JWT_KEY_PATH / FULLA_SIGNING_KEY to migrate with a non-empty value: --migrate-only runs ConfigManager::validate(), which refuses production without a signing-key source (the shipped config declares none)"
        prod = compose_text("FULLA_DB_POOL_SIZE=${FULLA_DB_POOL_SIZE:-4}")
        write(COMPOSE_PROD.as_posix(), prod.replace(sign_line, ""))
        errors = check(live_waivers, helm_pending)
        assert messages("migrate", errors) == [COMPOSE_PROD.as_posix() + migrate_message], errors
        for empty in ("${FULLA_JWT_KEY_PATH:-}", "${FULLA_JWT_KEY_PATH:+}", "${FULLA_SIGNING_KEY:-}", "\"\""):
            write(COMPOSE_PROD.as_posix(), prod.replace(sign_line, f"      - FULLA_JWT_KEY_PATH={empty}\n"))
            errors = check(live_waivers, helm_pending)
            assert messages("migrate", errors) == [COMPOSE_PROD.as_posix() + migrate_message], (empty, errors)
        write(COMPOSE_PROD.as_posix(), prod.replace(sign_line, "      - FULLA_SIGNING_KEY=${FULLA_SIGNING_KEY:?set it}\n"))
        errors = check(live_waivers, helm_pending)
        assert not messages("migrate", errors), errors
        write(COMPOSE_PROD.as_posix(), prod)
        write(COMPOSE_HA.as_posix(), ha_text(migrate_line=""))
        errors = check(live_waivers, helm_pending)
        assert messages("migrate", errors) == [COMPOSE_HA.as_posix() + migrate_message], errors

        # Case 7: the HA replicas -- a variable nothing reads and an empty
        # numeric default. The second replica resolves its environment
        # through the YAML alias, so both report.
        not_read = "        FULLA_NOT_READ_ANYWHERE: \"1\"\n"
        write(
            COMPOSE_HA.as_posix(),
            ha_text(replica_extra=ha_shared + not_read).replace(
                'FULLA_DB_POOL_SIZE: "4"', "FULLA_DB_POOL_SIZE: ${FULLA_DB_POOL_SIZE:-}"
            ),
        )
        errors = check(live_waivers, helm_pending)
        assert sorted(messages("ha", errors)) == [
            f"{COMPOSE_HA} passes FULLA_NOT_READ_ANYWHERE to fulla-backend-1 but no production code reads it",
            f"{COMPOSE_HA} passes FULLA_NOT_READ_ANYWHERE to fulla-backend-2 but no production code reads it",
        ], errors
        assert {m.split("(")[1].split(")")[0] for m in messages("numeric", errors)} == {"fulla-backend-1", "fulla-backend-2"}, errors

        # Case 7b: a compliance key missing from the shared block.
        write(
            COMPOSE_HA.as_posix(),
            ha_text(replica_extra=ha_shared.replace("        FULLA_EMAIL_BLIND_INDEX_KEY: ${FULLA_EMAIL_BLIND_INDEX_KEY:-}\n", "")),
        )
        errors = check(live_waivers, helm_pending)
        assert sorted(messages("ha", errors)) == [
            f"{COMPOSE_HA} does not pass ['FULLA_EMAIL_BLIND_INDEX_KEY'] to fulla-backend-1; every replica needs the same compliance keys",
            f"{COMPOSE_HA} does not pass ['FULLA_EMAIL_BLIND_INDEX_KEY'] to fulla-backend-2; every replica needs the same compliance keys",
        ], errors
        write(COMPOSE_HA.as_posix(), ha_text())
        errors = check(live_waivers, helm_pending)
        assert not errors, errors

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
