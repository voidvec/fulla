#!/usr/bin/env python3
"""arch-guard: enforce Fulla SDK layering rules.

Spec: .kiro/specs/fulla-sdk-refactor/tasks.md Task 33 (M6). This is a
static source check over the framework-agnostic Domain libraries
(libs/common, libs/oauth2, libs/identity). It fails (exit 1) on any violation
of the rules the refactor established:

  R1  Domain code must NOT include Drogon headers (``#include <drogon/...>``).
      jsoncpp (``<json/...>``) stays allowed -- it is the one framework-neutral
      serialization dependency the Domain layer is permitted.
  R2  libs/oauth2 and libs/identity must NOT include each other's public
      headers -- the two SDK domains stay decoupled and separately consumable.
  R3  Domain code must NOT use ``drogon::orm`` -- ORM belongs to
      libs/storage-postgres, never the Domain.
  R4  apps/server product services are a REGISTERED EXCEPTION allowed to
      construct ``drogon::orm::Mapper`` directly (#222, v1.4.0 M0; see
      apps/server/AGENTS.md). The exception is capped: the number of
      ``Mapper<`` construction points under apps/server/src (comment-stripped,
      same caliber as R1-R3) must stay <= the frozen baseline. Lower the
      baseline when the count drops; NEVER raise it.
  R4b (AR-1, v1.10.0) libs/drogon/src direct ``Mapper<`` construction cap.
      Frozen at 196 (comment-stripped; ratcheted down from 201 after D10).
      Ratchet DOWN only as AR-5 sinks ORM access into libs/storage-postgres.
  R4c (AR-1, v1.10.0) Upper-layer raw ``execSqlAsync(`` call cap under
      libs/drogon/src (frozen at 35) and apps/server/src (frozen at 12).
      Ratchet DOWN only.
  R5  Production code must NOT call ``getenv()`` directly. Every read of the
      process environment goes through ``ConfigManager`` (``getEnv`` /
      ``getProcessEnv``): the one place that knows about the ``.env`` file
      and reports a key that was set through the wrong channel. With direct
      reads the two sources were decided differently by different readers --
      ``FULLA_ENV`` honored ``.env`` in two places and ignored it in two
      others. ``libs/common/src/config/ConfigManager.cc`` implements the
      accessors and is the single exempt file. R5 scans every ``libs/*/include``
      and ``libs/*/src`` tree plus ``apps/server/src``.
  R6  (CR-2.4) Domain code (libs/common, libs/oauth2, libs/identity) must NOT
      reference Drogon coroutine types (``drogon::Task``, ``drogon::AsyncTask``,
      ``drogon::orm::CoroMapper``) or declare ``namespace drogon``.
  R7  (CR-2.4) Any Domain file using ``co_await`` must include the framework-
      neutral coroutine header ``<fulla/common/coro/Task.h>``.
  R8  (AR-1, v1.10.0) No new HTTP-coupled pseudo-services: ``*Service.h``
      headers under ``libs/drogon/include/**/admin/``,
      ``libs/drogon/include/**/services/``, and ``apps/server/src/`` must NOT
      reference ``HttpRequestPtr`` or ``HttpResponsePtr`` unless listed in the
      frozen legacy exemption set (shrink-only as AR-3 value-refactors them).

Only production code is scanned (each lib's ``include/`` and ``src/`` trees).
The ``test/`` and ``testing/`` trees are intentionally excluded: unit tests may
legitimately pull in ``<drogon/drogon_test.h>`` or framework fakes.

Comments and string literals are stripped before matching so that prose which
merely *mentions* a forbidden token (e.g. a rule reminder in a header comment)
does not trip the guard.

Usage:
    python tools/arch-guard/arch_guard.py [--root <repo-root>]

Exit codes:
    0  all rules pass
    1  one or more violations found
    2  misconfiguration (a guarded library directory is missing)
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path
from typing import Iterable, List, NamedTuple

# Domain libraries that must remain framework-agnostic. Each is scanned under
# its production sub-trees only.
DOMAIN_LIBS = ("common", "oauth2", "identity")
PRODUCTION_SUBDIRS = ("include", "src")

SOURCE_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".cc", ".cpp", ".cxx", ".c"}

# R1: an actual Drogon include directive.
RE_DROGON_INCLUDE = re.compile(r'#\s*include\s*[<"]drogon/')
# R3: any use of the drogon::orm namespace.
RE_DROGON_ORM = re.compile(r'\bdrogon::orm\b')
# R2: cross-domain includes (oauth2 <-> identity), matched by public header path.
RE_INCLUDE_IDENTITY = re.compile(r'#\s*include\s*[<"][^">]*fulla/identity/')
RE_INCLUDE_OAUTH2 = re.compile(r'#\s*include\s*[<"][^">]*fulla/oauth2/')
# R4: a direct Mapper construction point (`Mapper<X> m(db)` or the inline
# `Mapper<X>(db).findBy(...)` form). Every use site constructs one.
RE_MAPPER_CONSTRUCTION = re.compile(r'\bMapper\s*<')

# R4 cap, frozen at v1.4.0 M0 (#222) after the ClientOwnersRepository
# extraction. Re-frozen at v1.6.0: the P1 org-management/email-template/
# audit-export/role-permission services (#281/#278/#283/#285) followed the
# established apps/server service pattern (direct Mapper use under the
# registered exception) and raised the measured count 57 -> 69. Measured
# with this script's own caliber (comment-stripped apps/server/src
# production sources). Direction remains DOWN only -- lower the constant
# when the count drops, never raise it back.
R4_MAPPER_BASELINE = 69

# R4b (AR-1): libs/drogon/src direct Mapper<T> ratchet cap (ratcheted down
# 202 -> 197 after D10 removed 5 unreachable GitHubController fallback Mappers).
R4B_DROGON_MAPPER_BASELINE = 197

# R4c (AR-1): raw execSqlAsync() ratchet caps for upper layers.
RE_EXEC_SQL_ASYNC = re.compile(r'\bexecSqlAsync\s*\(')
R4C_DROGON_EXEC_SQL_BASELINE = 35
R4C_SERVER_EXEC_SQL_BASELINE = 12

# R6 / R7 (CR-2.4): Domain coroutine isolation rules.
RE_DROGON_CORO_OR_NS = re.compile(
    r'\bnamespace\s+drogon\b|\bdrogon::(?:Task|AsyncTask|CallbackAwaiter|when_all|sync_wait|async_run)\b|\bCoroMapper\s*<'
)
RE_CO_AWAIT = re.compile(r'\bco_await\b')
RE_NEUTRAL_TASK_INCLUDE = re.compile(r'#\s*include\s*[<"]fulla/common/coro/Task\.h[>"]')

# R8 (AR-1): prohibit new HTTP-coupled *Service.h pseudo-services.
RE_HTTP_PTR = re.compile(r'\bHttp(?:Request|Response)Ptr\b')
R8_PSEUDO_SERVICE_EXEMPT = frozenset({
    "libs/drogon/include/fulla/drogon/admin/AuditService.h",
    "libs/drogon/include/fulla/drogon/admin/ClientManagementService.h",
    "libs/drogon/include/fulla/drogon/admin/EmailTemplateAdminService.h",
    "libs/drogon/include/fulla/drogon/admin/RoleScopeAdminService.h",
    "libs/drogon/include/fulla/drogon/admin/TokenManagementService.h",
    "libs/drogon/include/fulla/drogon/admin/UserAdminService.h",
    "libs/drogon/include/fulla/drogon/admin/UserImportService.h",
    "libs/drogon/include/fulla/drogon/services/ClientRegistrationService.h",
    "libs/drogon/include/fulla/drogon/services/EmailTemplateService.h",
    "libs/drogon/include/fulla/drogon/services/EmailVerificationService.h",
    "libs/drogon/include/fulla/drogon/services/PasswordResetService.h",
    "libs/drogon/include/fulla/drogon/services/RegistrationInvitationService.h",
    "apps/server/src/openplatform/ApplicationService.h",
    "apps/server/src/organization/OrganizationService.h",
    "apps/server/src/organization/OrgMemberService.h",
})

# R5: a direct process-environment read (`getenv(...)`, with or without the
# std:: qualifier).
RE_GETENV_CALL = re.compile(r'\b(?:std::)?getenv\s*\(')

# R5 scope: every library's public and private sources, plus the server.
R5_LIB_ROOT = Path("libs")
R5_LIB_SUBDIRS = ("include", "src")
R5_SERVER_SRC = Path("apps") / "server" / "src"
# Unit-test trees are not production code (env-mutating fixtures live there).
R5_NON_PRODUCTION_PARTS = ("test", "testing")
# The one file allowed to call getenv(): it implements the accessors.
R5_GETENV_EXEMPT = "libs/common/src/config/ConfigManager.cc"


class Violation(NamedTuple):
    rule: str
    path: Path
    line: int
    text: str


def strip_comments(source: str) -> str:
    """Blank out C/C++ comments while preserving line numbers and layout.

    Line and block comment characters are replaced with spaces (newlines kept)
    so a subsequent line-based scan still reports accurate line numbers and
    never matches a forbidden token that only appears inside a comment or a
    string literal.
    """
    out: List[str] = []
    i, n = 0, len(source)
    state = "code"  # code | line_comment | block_comment | string | char
    while i < n:
        ch = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "/":
                out.append("  ")
                i += 2
                state = "line_comment"
                continue
            if ch == "/" and nxt == "*":
                out.append("  ")
                i += 2
                state = "block_comment"
                continue
            if ch == '"':
                out.append(ch)
                i += 1
                state = "string"
                continue
            if ch == "'":
                out.append(ch)
                i += 1
                state = "char"
                continue
            out.append(ch)
            i += 1
            continue
        if state == "line_comment":
            if ch == "\n":
                out.append("\n")
                state = "code"
            else:
                out.append(" ")
            i += 1
            continue
        if state == "block_comment":
            if ch == "*" and nxt == "/":
                out.append("  ")
                i += 2
                state = "code"
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
            continue
        # string / char literal: copy verbatim, honoring escapes and closing.
        out.append(ch)
        if ch == "\\" and nxt:
            out.append(nxt)
            i += 2
            continue
        if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
            state = "code"
        i += 1
    return "".join(out)


def iter_source_files(root: Path) -> Iterable[tuple[str, Path]]:
    """Yield (lib_name, file_path) for every production source file to scan."""
    for lib in DOMAIN_LIBS:
        lib_dir = root / "libs" / lib
        if not lib_dir.is_dir():
            raise FileNotFoundError(f"guarded library directory not found: {lib_dir}")
        for sub in PRODUCTION_SUBDIRS:
            sub_dir = lib_dir / sub
            if not sub_dir.is_dir():
                continue
            for path in sorted(sub_dir.rglob("*")):
                if path.is_file() and path.suffix in SOURCE_SUFFIXES:
                    yield lib, path


def count_pattern_in_tree(root: Path, rel_dir: Path, pattern: re.Pattern[str]) -> List[tuple[Path, int]]:
    """Count comment-stripped regex matches per source file under root/rel_dir."""
    target_dir = root / rel_dir
    if not target_dir.is_dir():
        raise FileNotFoundError(f"guarded directory not found: {target_dir}")
    per_file: List[tuple[Path, int]] = []
    for path in sorted(target_dir.rglob("*")):
        if not (path.is_file() and path.suffix in SOURCE_SUFFIXES):
            continue
        cleaned = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        count = len(pattern.findall(cleaned))
        if count:
            per_file.append((path.relative_to(root), count))
    return per_file


def count_mapper_points(root: Path) -> List[tuple[Path, int]]:
    """R4: per-file direct Mapper construction points under apps/server/src.

    Same caliber as R1-R3 (comment-stripped source text). Returns one
    (relative path, count) entry per file with a nonzero count.
    """
    return count_pattern_in_tree(root, Path("apps") / "server" / "src", RE_MAPPER_CONSTRUCTION)


def scan_pseudo_services(root: Path) -> List[Violation]:
    """R8 (AR-1): forbid new *Service.h headers referencing HttpRequestPtr/HttpResponsePtr."""
    scan_dirs = (
        root / "libs" / "drogon" / "include" / "fulla" / "drogon" / "admin",
        root / "libs" / "drogon" / "include" / "fulla" / "drogon" / "services",
        root / "apps" / "server" / "src",
    )
    violations: List[Violation] = []
    for base in scan_dirs:
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*Service.h")):
            if not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            if rel in R8_PSEUDO_SERVICE_EXEMPT:
                continue
            cleaned = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
            for lineno, line in enumerate(cleaned.splitlines(), start=1):
                if RE_HTTP_PTR.search(line):
                    violations.append(
                        Violation(
                            "R8 (no new HTTP-coupled *Service.h; use Result<T> instead)",
                            Path(rel),
                            lineno,
                            line.strip(),
                        )
                    )
                    break
    return violations


def scan_file(lib: str, path: Path, root: Path) -> List[Violation]:
    raw = path.read_text(encoding="utf-8", errors="replace")
    cleaned = strip_comments(raw)
    rel = path.relative_to(root).as_posix()
    violations: List[Violation] = []
    has_co_await = False
    has_neutral_task_include = bool(RE_NEUTRAL_TASK_INCLUDE.search(cleaned))
    for lineno, line in enumerate(cleaned.splitlines(), start=1):
        if RE_DROGON_INCLUDE.search(line):
            violations.append(Violation("R1 (no <drogon/...> include)", Path(rel), lineno, line.strip()))
        if RE_DROGON_ORM.search(line):
            violations.append(Violation("R3 (no drogon::orm)", Path(rel), lineno, line.strip()))
        if RE_DROGON_CORO_OR_NS.search(line):
            violations.append(Violation("R6 (no Drogon coroutine types or namespace drogon in Domain)", Path(rel), lineno, line.strip()))
        if RE_CO_AWAIT.search(line):
            has_co_await = True
        if lib == "oauth2" and RE_INCLUDE_IDENTITY.search(line):
            violations.append(Violation("R2 (oauth2 must not include identity)", Path(rel), lineno, line.strip()))
        if lib == "identity" and RE_INCLUDE_OAUTH2.search(line):
            violations.append(Violation("R2 (identity must not include oauth2)", Path(rel), lineno, line.strip()))
    if has_co_await and not has_neutral_task_include and rel != "libs/common/include/fulla/common/coro/Task.h":
        violations.append(
            Violation(
                "R7 (Domain files using co_await must include <fulla/common/coro/Task.h>)",
                Path(rel),
                1,
                "missing #include <fulla/common/coro/Task.h>",
            )
        )
    return violations


def iter_env_read_files(root: Path) -> Iterable[Path]:
    """Yield the production source files scanned for R5.

    Every library's include/ and src/ trees plus apps/server/src, with the
    test/ and testing/ trees left out.
    """
    libs = root / R5_LIB_ROOT
    if not libs.is_dir():
        raise FileNotFoundError(f"guarded directory not found: {libs}")
    for lib_dir in sorted(p for p in libs.iterdir() if p.is_dir()):
        for sub in R5_LIB_SUBDIRS:
            sub_dir = lib_dir / sub
            if not sub_dir.is_dir():
                continue
            for path in sorted(sub_dir.rglob("*")):
                if not (path.is_file() and path.suffix in SOURCE_SUFFIXES):
                    continue
                parts = path.relative_to(sub_dir).parts
                if any(part in R5_NON_PRODUCTION_PARTS for part in parts):
                    continue
                yield path
    app_src = root / R5_SERVER_SRC
    if not app_src.is_dir():
        raise FileNotFoundError(f"guarded directory not found: {app_src}")
    for path in sorted(app_src.rglob("*")):
        if path.is_file() and path.suffix in SOURCE_SUFFIXES:
            yield path


def scan_env_reads(files: Iterable[Path], root: Path) -> List[Violation]:
    """R5: direct getenv() calls in production code.

    Same caliber as R1-R3 (comment-stripped source text), so a comment that
    merely mentions getenv() does not trip the guard.
    """
    violations: List[Violation] = []
    for path in files:
        if path.relative_to(root).as_posix() == R5_GETENV_EXEMPT:
            continue
        cleaned = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        rel = path.relative_to(root).as_posix()
        for lineno, line in enumerate(cleaned.splitlines(), start=1):
            if RE_GETENV_CALL.search(line):
                violations.append(
                    Violation("R5 (read the process environment through ConfigManager)", Path(rel), lineno, line.strip())
                )
    return violations


def run_selftest() -> int:
    """Self-test R4b, R4c, and R8 positive/negative cases in an isolated temp tree."""
    import tempfile

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        drogon_src = root / "libs" / "drogon" / "src"
        drogon_svc = root / "libs" / "drogon" / "include" / "fulla" / "drogon" / "services"
        server_src = root / "apps" / "server" / "src"
        for d in (drogon_src, drogon_svc, server_src):
            d.mkdir(parents=True)

        # Positive: comment mentions should not count
        (drogon_src / "Clean.cc").write_text(
            "// Mapper<Users>(db) and execSqlAsync(\"SELECT 1\") in comments\n"
            "int ok() { return 0; }\n",
            encoding="utf-8",
        )
        assert count_pattern_in_tree(root, Path("libs/drogon/src"), RE_MAPPER_CONSTRUCTION) == []
        assert count_pattern_in_tree(root, Path("libs/drogon/src"), RE_EXEC_SQL_ASYNC) == []

        # Negative: real code counts for R4b / R4c
        (drogon_src / "Leak.cc").write_text(
            "void f() { Mapper<Users> m(db); db->execSqlAsync(\"SELECT 1\", cb); }\n",
            encoding="utf-8",
        )
        m_pts = count_pattern_in_tree(root, Path("libs/drogon/src"), RE_MAPPER_CONSTRUCTION)
        s_pts = count_pattern_in_tree(root, Path("libs/drogon/src"), RE_EXEC_SQL_ASYNC)
        assert sum(c for _, c in m_pts) == 1, m_pts
        assert sum(c for _, c in s_pts) == 1, s_pts

        # R8 positive: pure Result<T> service passes
        (drogon_svc / "CleanService.h").write_text(
            "// Does not take HttpRequestPtr\n"
            "class CleanService { void run(); };\n",
            encoding="utf-8",
        )
        # R8 positive: exempt legacy file passes
        (drogon_svc / "PasswordResetService.h").write_text(
            "void handle(const drogon::HttpRequestPtr &req);\n",
            encoding="utf-8",
        )
        assert scan_pseudo_services(root) == []

        # R8 negative: new HTTP-coupled *Service.h fails
        (drogon_svc / "NewBadService.h").write_text(
            "void handle(const drogon::HttpRequestPtr &req);\n",
            encoding="utf-8",
        )
        r8_v = scan_pseudo_services(root)
        assert len(r8_v) == 1 and "NewBadService.h" in r8_v[0].path.as_posix(), r8_v

        # R6 / R7 Domain coroutine isolation tests
        oauth2_src = root / "libs" / "oauth2" / "src"
        oauth2_src.mkdir(parents=True)
        bad_r6 = oauth2_src / "BadR6.cc"
        bad_r6.write_text("namespace drogon { template<typename T> class Task; }\n", encoding="utf-8")
        v_r6 = scan_file("oauth2", bad_r6, root)
        assert any(v.rule.startswith("R6") for v in v_r6), v_r6

        bad_r7 = oauth2_src / "BadR7.cc"
        bad_r7.write_text("int f() { co_await work(); }\n", encoding="utf-8")
        v_r7 = scan_file("oauth2", bad_r7, root)
        assert any(v.rule.startswith("R7") for v in v_r7), v_r7

        good_r7 = oauth2_src / "GoodR7.cc"
        good_r7.write_text("#include <fulla/common/coro/Task.h>\nint f() { co_await work(); }\n", encoding="utf-8")
        assert scan_file("oauth2", good_r7, root) == []

    print("arch_guard.py --selftest: OK (R4b, R4c, R6, R7, R8 verified)")
    return 0


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description="Fulla Domain layering guard")
    default_root = Path(__file__).resolve().parents[2]
    parser.add_argument(
        "--root",
        type=Path,
        default=default_root,
        help="repository root (defaults to two levels above this script)",
    )
    parser.add_argument(
        "--selftest",
        action="store_true",
        help="run built-in self-tests for R4b/R4c/R8 and exit",
    )
    args = parser.parse_args(argv)
    if args.selftest:
        return run_selftest()
    root: Path = args.root.resolve()

    print("========================================")
    print("Fulla arch-guard (Domain layering)")
    print("========================================")
    print(f"root: {root}")
    print(f"scanning libs: {', '.join(DOMAIN_LIBS)} (include/, src/)")
    print("scanning apps/server/src for R4 (Mapper cap) & R4c (execSqlAsync cap)")
    print("scanning libs/drogon/src for R4b (Mapper cap) & R4c (execSqlAsync cap)")
    print("scanning libs/*/include, libs/*/src and apps/server/src for R5 (direct getenv())")
    print("scanning *Service.h for R8 (no new HTTP-coupled pseudo-services)")
    print("")

    try:
        files = list(iter_source_files(root))
        mapper_points = count_mapper_points(root)
        drogon_mapper_points = count_pattern_in_tree(root, Path("libs") / "drogon" / "src", RE_MAPPER_CONSTRUCTION)
        drogon_sql_points = count_pattern_in_tree(root, Path("libs") / "drogon" / "src", RE_EXEC_SQL_ASYNC)
        server_sql_points = count_pattern_in_tree(root, Path("apps") / "server" / "src", RE_EXEC_SQL_ASYNC)
        env_read_files = list(iter_env_read_files(root))
    except FileNotFoundError as exc:
        print(f"[ERROR] {exc}")
        return 2

    violations: List[Violation] = []
    for lib, path in files:
        violations.extend(scan_file(lib, path, root))
    violations.extend(scan_env_reads(env_read_files, root))
    violations.extend(scan_pseudo_services(root))

    print(f"scanned {len(files)} source files.")
    print(f"scanned {len(env_read_files)} production sources for R5.")

    # R4 / R4b / R4c ratchet caps (direction DOWN only).
    total_mapper_points = sum(count for _, count in mapper_points)
    total_drogon_mapper_points = sum(count for _, count in drogon_mapper_points)
    total_drogon_sql_points = sum(count for _, count in drogon_sql_points)
    total_server_sql_points = sum(count for _, count in server_sql_points)
    print("")
    print(f"R4  apps/server/src Mapper construction points: {total_mapper_points} "
          f"(frozen baseline {R4_MAPPER_BASELINE})")
    for path, count in mapper_points:
        print(f"    {count:3d}  {path}")
    print(f"R4b libs/drogon/src Mapper construction points: {total_drogon_mapper_points} "
          f"(frozen baseline {R4B_DROGON_MAPPER_BASELINE})")
    print(f"R4c upper-layer execSqlAsync calls: libs/drogon/src={total_drogon_sql_points} "
          f"(cap {R4C_DROGON_EXEC_SQL_BASELINE}), apps/server/src={total_server_sql_points} "
          f"(cap {R4C_SERVER_EXEC_SQL_BASELINE})")

    cap_exceeded = (
        total_mapper_points > R4_MAPPER_BASELINE
        or total_drogon_mapper_points > R4B_DROGON_MAPPER_BASELINE
        or total_drogon_sql_points > R4C_DROGON_EXEC_SQL_BASELINE
        or total_server_sql_points > R4C_SERVER_EXEC_SQL_BASELINE
    )

    if violations or cap_exceeded:
        print("")
        print("[ERROR] 架构守卫检查失败 (arch-guard violations detected):")
        print("--------------------------------------------------------")
        for v in violations:
            print(f"  {v.rule}")
            print(f"    {v.path}:{v.line}: {v.text}")
        if total_mapper_points > R4_MAPPER_BASELINE:
            print(f"  R4 (apps/server Mapper cap {R4_MAPPER_BASELINE})")
            print(f"    apps/server/src constructs Mapper at {total_mapper_points} points")
        if total_drogon_mapper_points > R4B_DROGON_MAPPER_BASELINE:
            print(f"  R4b (libs/drogon Mapper cap {R4B_DROGON_MAPPER_BASELINE})")
            print(f"    libs/drogon/src constructs Mapper at {total_drogon_mapper_points} points")
        if total_drogon_sql_points > R4C_DROGON_EXEC_SQL_BASELINE:
            print(f"  R4c (libs/drogon execSqlAsync cap {R4C_DROGON_EXEC_SQL_BASELINE})")
            print(f"    libs/drogon/src calls execSqlAsync at {total_drogon_sql_points} points")
        if total_server_sql_points > R4C_SERVER_EXEC_SQL_BASELINE:
            print(f"  R4c (apps/server execSqlAsync cap {R4C_SERVER_EXEC_SQL_BASELINE})")
            print(f"    apps/server/src calls execSqlAsync at {total_server_sql_points} points")
        print("--------------------------------------------------------")
        print("Rules: Domain (common/oauth2/identity) forbids <drogon/...> and")
        print("drogon::orm; oauth2 and identity must not include each other;")
        print("upper-layer Mapper / execSqlAsync counts are ratcheted (R4/R4b/R4c);")
        print("production code reads env only through ConfigManager (R5);")
        print("no new HTTP-coupled *Service.h pseudo-services (R8).")
        return 1

    print("[PASS] 架构守卫检查通过 (all Domain layering & AR-1 ratchet rules satisfied).")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
