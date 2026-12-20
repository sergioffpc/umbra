# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The clang-query rules of checks/queries/ over translation units.

Each rule file checks/queries/umbra-<rule>.query binds its matches to the
rule's name, umbra-<rule>. A match in umbra's own code is an error, unless
a NOLINT suppresses it (RAW_RULE takes none):

- ``// NOLINT(umbra-<rule>): <reason>`` on the line;
- ``// NOLINTNEXTLINE(umbra-<rule>): <reason>`` on the line before it.

A suppression without a reason does not count.

The unit rules are umbra-unit-field, umbra-unit-parameter, umbra-unit-return,
umbra-unit-geometry, umbra-unit-time and umbra-unit-identity. They warn
instead of failing while some modules carry raw numbers for their quantities
(docs/adr/0069-quantities-carry-their-unit.md, rule 10). umbra-unit-geometry
covers the angles and the lengths. It fails in the migrated modules,
GEOMETRY_MODULES, whose angles and lengths carry their units. umbra-unit-time
covers the durations and the times. It fails in TIME_PATHS, umbra's own
code, where every duration and time is typed.
umbra-unit-identity covers the raw integers named for a frame, a pass, a
product, the samples per pixel, an index, an ordinal, a session, a render
node or a NUMA node. It fails in IDENTITY_MODULES, whose
identities, indices and counts are typed, and it replaces the three general
rules for those declarations there. It says nothing in the other modules,
where the general rules warn of the same names. The unit rules exempt the
bridges of base/bridge/ and the encoders of the wire and of the files. A raw
number is what those boundaries take.

umbra-raw-arithmetic, RAW_RULE, fails on every raw arithmetic member or
parameter of a public header, whatever its name. It exempts the bridges,
base/quantity, which implements the typed numbers, and the encoders. Its
other exceptions are the reviewed list of its query file, each with its
reason. A NOLINT does not suppress it, so that list is the only one.

The rules run through a cache (``checks.clang_query_cache``). A
translation unit whose preprocessed source, compile command, rules and
clang-query are unchanged is not parsed again. The cache keeps the matches
before this module filters them, so a NOLINT counts at the next lint.

Usage: python3 -m checks.clang_query [-p BUILD_DIR] TU...
"""

import argparse
from collections.abc import Iterable, Sequence
import concurrent.futures
import os
import pathlib
import re
import sys

from checks import clang_query_cache
from checks import git
from checks import nolint
from checks import report

RULES_DIR = git.PACKAGE_ROOT / "checks" / "queries"
DEFAULT_BUILD_DIR = git.REPO_ROOT / "build" / "debug"
MATCH = re.compile(
    r"^(?P<file>.+?):(?P<line>\d+):(?P<column>\d+): "
    r'note: "(?P<rule>umbra-[\w-]+)" binds here$',
    re.MULTILINE,
)
MESSAGES = {
    "umbra-bool-parameter": "bool (or bool flag) parameter; use an enum class "
    "with an explicit underlying type",
    "umbra-bool-field": "bool (or bool flag) data member; use an enum class "
    "with an explicit underlying type",
    "umbra-predicate-name": "a function returning bool is a predicate named "
    "Is, Has, Can, Should, Contains or Equals...",
    "umbra-unit-field": "raw number or string data member named for a unit "
    "or a role; use a Quantity, an Index, a Count or an enum class",
    "umbra-unit-parameter": "raw number or string parameter named for a unit "
    "or a role; use a Quantity, an Index, a Count or an enum class",
    "umbra-unit-return": "function named for a unit or a role returns a raw "
    "number or string; return a Quantity, an Index, a Count or an enum class",
    "umbra-unit-geometry": "raw number named for an angle or a length; use "
    "quantity::Radians, quantity::Meters or math::RayParameter",
    "umbra-unit-time": "raw number named for a duration or a time; use "
    "std::chrono, quantity::ShutterFraction, quantity::FrameOffset or "
    "quantity::TimeCode",
    "umbra-unit-identity": "raw integer named for an identity, an index or a "
    "count of the run; use an Index or a Count of its tag, or an enum class "
    "identity",
    "umbra-raw-arithmetic": "raw arithmetic member or parameter of a public "
    "header; use a Quantity, an Index, a Count, a Fraction or an enum class, "
    "or list it with its reason in checks/queries/umbra-raw-arithmetic.query",
}
# The rule of the angles and the lengths.
GEOMETRY_RULE = "umbra-unit-geometry"
# The rule of the durations and the times.
TIME_RULE = "umbra-unit-time"
# The rule of the identities, the indices and the counts.
IDENTITY_RULE = "umbra-unit-identity"
# The rules of every other unit and role. IDENTITY_RULE replaces them, for
# the declarations it matches, in the modules where it fails.
GENERAL_RULES = frozenset(
    {
        "umbra-unit-field",
        "umbra-unit-parameter",
        "umbra-unit-return",
    }
)
# Where TIME_RULE fails: umbra's own code, every module and app. It warns in
# the tests, the benchmarks and the fuzz targets.
TIME_PATHS = ("src/", "include/umbra/", "apps/")
# The unit rules. They warn rather than fail, except GEOMETRY_RULE and
# IDENTITY_RULE in their migrated modules, and TIME_RULE in TIME_PATHS.
UNIT_RULES = GENERAL_RULES | {GEOMETRY_RULE, TIME_RULE, IDENTITY_RULE}
# The migrated modules: their angles and lengths carry their units, and
# GEOMETRY_RULE fails in them.
# The render frontend is migrated whole, with every module of its group.
GEOMETRY_MODULES = (
    "base/math",
    "render/backend/camera",
    "render/backend/density",
    "render/backend/integrator",
    "render/backend/light",
    "render/backend/pixel",
    "render/backend/sampler",
    "render/backend/spectrum",
    "render/frontend",
)
# The directories of those modules' sources and public headers, and the one
# migrated file of device/pipeline, the frame render.
GEOMETRY_PATHS = tuple(
    f"{parent}/{module}/"
    for module in GEOMETRY_MODULES
    for parent in ("src", "include/umbra")
) + (
    "src/device/pipeline/frame_render.",
    "include/umbra/device/pipeline/frame_render.",
)
# The modules whose identities, indices and counts are typed: IDENTITY_RULE
# fails in them. The devices are migrated whole, with every module of their
# group.
IDENTITY_MODULES = (
    "contract/film",
    "contract/metric",
    "contract/pass",
    "contract/prim",
    "contract/product",
    "coordinator/checkpoint",
    "coordinator/directory",
    "coordinator/image",
    "coordinator/run",
    "device",
    "network/protocol",
    "network/service",
    "network/transport",
)
# The directories of those modules' sources and public headers.
IDENTITY_PATHS = tuple(
    f"{parent}/{module}/"
    for module in IDENTITY_MODULES
    for parent in ("src", "include/umbra")
)
# What the unit rules exempt: the bridges, and the encoders of the wire and
# of the files, where a raw number is what the boundary takes.
UNIT_EXEMPT = (
    "src/base/bridge/",
    "include/umbra/base/bridge/",
    "include/umbra/network/transport/frame.h",
    "src/network/transport/bytes.h",
    "src/network/transport/frame.cc",
    "src/network/protocol/figures_wire.",
    "src/network/protocol/protocol.cc",
    "src/network/protocol/wire.h",
    "src/coordinator/checkpoint/checkpoint_file.cc",
)
# The rule of every raw arithmetic member and parameter of a public header.
RAW_RULE = "umbra-raw-arithmetic"
# What RAW_RULE exempts: what the unit rules exempt, and base/quantity, whose
# Quantity, Count and Index hold the raw numbers that the rest types.
RAW_EXEMPT = UNIT_EXEMPT + ("include/umbra/base/quantity/",)
# Code that is not umbra's own: the build trees and the dependencies.
FOREIGN_DIRS = ("build/", "third_party/")


def rule_files() -> list[pathlib.Path]:
    """Returns the rule files, in a stable order."""
    return sorted(RULES_DIR.glob("umbra-*.query"))


def matches_of(output: str) -> str:
    """Returns the lines of clang-query's output that bind a rule."""
    return "".join(f"{match.group(0)}\n" for match in MATCH.finditer(output))


def query(
    translation_unit: str,
    build_dir: pathlib.Path,
    cache: clang_query_cache.QueryCache | None,
) -> tuple[str, report.Failure | None]:
    """Runs every rule over one translation unit.

    Args:
        translation_unit: The source file, relative to the repository root.
        build_dir: The build tree holding compile_commands.json.
        cache: The matches kept from earlier runs, or None. A unit whose key
            it holds is not parsed again. A clean run is kept in it.

    Returns:
        The lines of clang-query's output that bind a rule, and the failure
        of the run when it failed (None otherwise).
    """
    key = cache.key(translation_unit) if cache is not None else None
    if key is not None and (kept := cache.load(key)) is not None:
        return kept, None
    files = [arg for path in rule_files() for arg in ("-f", str(path))]
    result = git.call(
        ["clang-query", "-p", str(build_dir), *files, translation_unit],
        capture=True,
    )
    matches = matches_of(result.stdout)
    if result.returncode:
        return matches, report.Failure(
            "clang-query",
            f"clang-query exited with status {result.returncode}: "
            f"{result.stderr.strip()}",
            translation_unit,
        )
    if key is not None:
        cache.store(key, matches)
    return matches, None


def own_path(file: str) -> str | None:
    """Returns a matched file relative to the repository, if it is umbra's.

    Args:
        file: The file as clang-query printed it; headers may be reached
            through the build tree's links to include/.

    Returns:
        The file relative to the repository root, or None when it is outside
        the repository, in a build tree or in a dependency.
    """
    path = pathlib.Path(git.REPO_ROOT, file).resolve()
    if not path.is_relative_to(git.REPO_ROOT):
        return None
    relative = path.relative_to(git.REPO_ROOT).as_posix()
    return None if relative.startswith(FOREIGN_DIRS) else relative


def is_suppressed(path: str, line: int, rule: str) -> bool:
    """Returns whether a NOLINT with a reason suppresses a rule on a line.

    RAW_RULE takes no NOLINT: its exceptions are listed in its query file.
    """
    if rule == RAW_RULE:
        return False
    lines = (git.REPO_ROOT / path).read_text(encoding="utf-8").splitlines()
    current = lines[line - 1] if line <= len(lines) else ""
    previous = lines[line - 2] if 2 <= line <= len(lines) + 1 else ""
    return nolint.suppresses(current, previous, rule)


def is_exempt(path: str, rule: str) -> bool:
    """Returns whether a rule leaves a file of umbra's out."""
    if rule == RAW_RULE:
        return path.startswith(RAW_EXEMPT)
    return rule in UNIT_RULES and path.startswith(UNIT_EXEMPT)


def is_replaced(path: str, rule: str, is_identity: bool) -> bool:
    """Returns whether another rule speaks for a match.

    One declaration named for an identity matches IDENTITY_RULE and a
    general rule. IDENTITY_RULE speaks for it in IDENTITY_MODULES, and the
    general rule in the other modules.

    Args:
        path: The matched file, relative to the repository root.
        rule: The rule that matched.
        is_identity: Whether IDENTITY_RULE matched at the same place.
    """
    migrated = path.startswith(IDENTITY_PATHS)
    if rule == IDENTITY_RULE:
        return not migrated
    return rule in GENERAL_RULES and migrated and is_identity


def is_warning(failure: report.Failure) -> bool:
    """Returns whether a match warns rather than fails."""
    if failure.rule not in UNIT_RULES:
        return False
    if failure.rule == IDENTITY_RULE:
        # is_replaced leaves IDENTITY_RULE only where it fails.
        return False
    paths = {GEOMETRY_RULE: GEOMETRY_PATHS, TIME_RULE: TIME_PATHS}.get(
        failure.rule, ()
    )
    return failure.file is None or not failure.file.startswith(paths)


def partition(
    found: Iterable[report.Failure],
) -> tuple[list[report.Failure], list[report.Failure]]:
    """Returns the failures and the warnings among matches, each sorted."""
    matches = list(found)
    errors = [f for f in matches if not is_warning(f)]
    warnings = [f for f in matches if is_warning(f)]
    return sorted(errors, key=str), sorted(warnings, key=str)


def violations(output: str) -> set[report.Failure]:
    """Returns the unsuppressed matches in umbra's code of clang-query output.

    Args:
        output: clang-query's standard output.

    Returns:
        One failure per match, whose prose reads
        ``path:line:column: message [rule]``.
    """
    errors = set()
    matches = [
        (own_path(match.group("file")), match)
        for match in MATCH.finditer(output)
    ]
    # Where IDENTITY_RULE matched, whether or not a NOLINT suppresses it.
    identities = {
        (path, int(match.group("line")), int(match.group("column")))
        for path, match in matches
        if match.group("rule") == IDENTITY_RULE
    }
    for path, match in matches:
        line = int(match.group("line"))
        rule = match.group("rule")
        column = int(match.group("column"))
        if (
            path is None
            or is_exempt(path, rule)
            or is_replaced(path, rule, (path, line, column) in identities)
            or is_suppressed(path, line, rule)
        ):
            continue
        message = MESSAGES.get(rule, "matched")
        errors.add(
            report.Failure(rule, message, path, line, column, tagged=True)
        )
    return errors


def run(translation_units: Sequence[str], build_dir: pathlib.Path) -> int:
    """Runs the rules over translation units, in parallel.

    Args:
        translation_units: The source files, relative to the repository root.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when every match is a warning, 1 otherwise.
    """
    found: set[report.Failure] = set()
    cache = clang_query_cache.open_cache(build_dir, rule_files(), MATCH.pattern)
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        for output, error in pool.map(
            lambda tu: query(tu, build_dir, cache), translation_units
        ):
            found |= violations(output)
            if error:
                found.add(error)
    errors, warnings = partition(found)
    report.warn("clang-query unit rules matched", warnings)
    return report.fail("clang-query rules violated", errors)


def main(argv: Sequence[str] | None = None) -> int:
    """Runs the rules over the translation units given on the command line.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every match is a warning, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "-p",
        dest="build_dir",
        type=pathlib.Path,
        default=DEFAULT_BUILD_DIR,
        help="build tree with compile_commands.json (default: build/debug)",
    )
    parser.add_argument(
        "translation_units", nargs="+", metavar="TU", help="source file"
    )
    args = parser.parse_args(argv)
    return run(args.translation_units, args.build_dir)


if __name__ == "__main__":
    sys.exit(main())
