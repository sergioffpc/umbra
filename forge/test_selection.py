# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The tests that a narrowed check runs: selected, built and listed.

``check --filter REGEX`` and ``check --since BASE`` run only some of a
preset's tests, after its configure. This step chooses the test executables,
builds them and no more, and writes the names of the tests to run, one per
line, to the file that the ctest step after it reads (``--tests-from-file``).

The test executables are those ctest knows under the preset and the label.
With --since, only those the files changed since the commit BASE can affect:
the changes of the working tree count too, committed or not, and new files
git does not ignore. A changed C++ file affects the translation units that
include it (checks.affected); each of them, the targets that compile it; and
each target, every target that depends on it in the graph that the
configure wrote with --graphviz, links it or is built after it. A change
the graphs cannot place, such as the build configuration, the image, or a
data file a test reads, selects every test executable: running more is safe,
running fewer is not. Files that no C++ test reads (the documentation,
forge, the checks, penumbra, the workflows) select none.

With --filter, the tests whose name matches REGEX, among those of the chosen
executables: a filter that matches none is an error. A change that reaches
no test executable selects none, which is not one: nothing is built or run.

Usage: python3 -m forge check [--filter REGEX] [--since BASE]
"""

import argparse
from collections.abc import Iterable, Sequence
import json
import pathlib
import posixpath
import subprocess

from checks import affected
from checks import git
from checks import sources
from forge import commands
from forge import github
from forge import modules

# The files a change to which may change any test: the build configuration
# (every CMakeLists.txt among them), and the toolchain and the dependencies
# the image pins. A directory ends with a slash.
WIDE_PATHS = (
    "CMakePresets.json",
    "cmake/",
    ".gitmodules",
    "third_party/",
    "docker/",
    ".devcontainer/",
)
BUILD_FILE = "CMakeLists.txt"
# The files that no C++ test builds or reads: the documentation, the Python
# of forge, the checks and penumbra, the workflows, and the configuration of
# the tools that only check the sources. A directory ends with a slash.
UNTESTED_PATHS = (
    "docs/",
    ".github/",
    ".claude/",
    "forge/",
    "checks/",
    "apps/penumbra/",
    ".clang-format",
    ".clang-tidy",
    ".pylintrc",
)
UNTESTED_SUFFIXES = (".md",)
# The directories of umbra's own code, whose every target the tests reach.
UMBRA_CODE = ("src/", "include/", "apps/umbra/")
# A CTest name that gtest_discover_tests registers for an executable not
# built yet, after the executable's name.
NOT_BUILT = "_NOT_BUILT"


def matches(path: str, prefixes: Iterable[str]) -> bool:
    """Returns whether a file is one of the paths, or under a directory of
    them (ending with a slash)."""
    return any(
        path.startswith(prefix) if prefix.endswith("/") else path == prefix
        for prefix in prefixes
    )


def is_wide(path: str) -> bool:
    """Returns whether a change to the file may change any test."""
    return posixpath.basename(path) == BUILD_FILE or matches(path, WIDE_PATHS)


def is_untested(path: str) -> bool:
    """Returns whether no C++ test builds or reads the file."""
    return path.endswith(UNTESTED_SUFFIXES) or matches(path, UNTESTED_PATHS)


def is_placed(path: str) -> bool:
    """Returns whether the include graph places the file: a C++ file that
    is compiled as it is, not configured into the build tree."""
    return sources.is_cpp(path) and not path.endswith(".in")


def changed_since(base: str) -> list[str]:
    """Returns the files changed since a commit, in the working tree.

    Args:
        base: The commit.

    Returns:
        The files that differ between the commit and the working tree,
        deleted ones included, and the new files git does not ignore,
        relative to the repository root.

    Raises:
        github.StepError: git cannot compare with the commit.
    """
    try:
        changed = git.run(
            "diff",
            "--name-only",
            "-z",
            "--no-renames",
            "--ignore-submodules=none",
            base,
            "--",
        )
    except subprocess.CalledProcessError as error:
        raise github.StepError(
            f"--since {base}: {error.stderr.strip()}"
        ) from error
    new = git.run("ls-files", "--others", "--exclude-standard", "-z")
    return sorted({path for path in (changed + new).split("\0") if path})


def affected_targets(
    changed: Sequence[str], preset: commands.Preset, executables: set[str]
) -> set[str] | None:
    """Returns the targets the changed files can affect.

    Args:
        changed: The changed files, relative to the repository root.
        preset: The configured preset, whose compilation database and
            target graph place them.
        executables: The test executables ctest knows.

    Returns:
        The targets that compile a translation unit the change affects, and
        those that depend on them; None when the change may affect every
        target, or the graphs cannot say which: a C++ file no target
        compiles, even through the files that include it, or a target of
        umbra's own code that no other depends on in the graph, such as the
        device programs a custom command embeds.
    """
    placed = []
    for path in changed:
        if is_wide(path) or not (is_placed(path) or is_untested(path)):
            print(f"{path} may change every test.", flush=True)
            return None
        if is_placed(path):
            placed.append(path)
    if not placed:
        return set()
    targets_of = affected.database_targets(commands.BUILD_DIR / preset)
    includers = affected.included_by(set(sources.tracked()))
    pairs = modules.edges(
        commands.target_graph(preset).read_text(encoding="utf-8")
    )
    depended_on = {target for _, target in pairs}
    roots = set()
    for path in placed:
        units = affected.including([path], includers)
        targets = {t for unit in units for t in targets_of.get(unit, ())}
        unplaced = not targets or any(
            target not in depended_on
            and target not in executables
            and any(
                unit.startswith(UMBRA_CODE)
                and target in targets_of.get(unit, ())
                for unit in units
            )
            for target in targets
        )
        if unplaced:
            print(
                f"No graph places what {path} affects: it may change every"
                " test.",
                flush=True,
            )
            return None
        roots |= targets
    return modules.dependents(pairs, roots)


def listed(options: commands.Options) -> list[tuple[str, str]]:
    """Returns the tests that ctest runs with the options, as it lists them.

    Args:
        options: The preset, the label and the filter.

    Returns:
        Each test's name and the target of its executable. A test
        executable not built yet is listed as one test, named after it.

    Raises:
        github.StepError: ctest cannot list the tests.
    """
    args = [*commands.ctest_args(options), "--show-only=json-v1"]
    result = subprocess.run(
        args, cwd=git.REPO_ROOT, check=False, capture_output=True, text=True
    )
    if result.returncode:
        raise github.StepError(
            f"ctest cannot list the tests: {result.stderr.strip()}"
        )
    found = []
    for test in json.loads(result.stdout)["tests"]:
        name = test["name"]
        if test.get("command"):
            target = pathlib.Path(test["command"][0]).name
        else:
            target = name.removesuffix(NOT_BUILT)
        found.append((name, target))
    return found


def select(options: commands.Options) -> int:
    """Chooses the tests, builds their executables and writes their names.

    Args:
        options: The preset, the label, the filter, the commit of --since
            and the verbosity.

    Returns:
        The exit status: 0 when the tests are written, none among them when
        the change reaches no test; the build's status when it fails; 1 when
        the filter matches no test.
    """
    unfiltered = commands.Options(preset=options.preset, label=options.label)
    executables = {target for _, target in listed(unfiltered)}
    if options.since is not None:
        changed = changed_since(options.since)
        targets = affected_targets(changed, options.preset, executables)
        if targets is not None:
            executables &= targets
    names_file = commands.selected_tests(options.preset)
    names_file.parent.mkdir(parents=True, exist_ok=True)
    if not executables:
        names_file.write_text("", encoding="utf-8")
        reason = (
            "the preset has none"
            if options.since is None
            else f"the changes since {options.since} reach none"
        )
        print(f"No test to run: {reason}.", flush=True)
        return 0
    print("Test executables:", " ".join(sorted(executables)), flush=True)
    build = commands.Program(
        [
            "cmake",
            "--build",
            "--preset",
            options.preset,
            *options.build_flags(),
            "--target",
            *sorted(executables),
        ]
    )
    status = commands.execute([build])
    if status:
        return status
    names = [name for name, target in listed(options) if target in executables]
    if not names and options.test_filter is not None:
        github.error(f"no test matches --filter {options.test_filter}")
        return 1
    names_file.write_text("".join(f"{n}\n" for n in names), encoding="utf-8")
    print(f"Tests selected: {len(names)}.", flush=True)
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    """Selects the tests of a narrowed check.

    Args:
        argv: The arguments without the program name.

    Returns:
        The process exit status (see select).
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--preset", required=True, choices=commands.CHECK_PRESETS
    )
    parser.add_argument("--label", help="the CTest label regex")
    parser.add_argument("--filter", help="the CTest name regex")
    parser.add_argument("--since", help="the commit the changes are since")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args(argv)
    return select(
        commands.Options(
            preset=commands.Preset(args.preset),
            label=args.label,
            test_filter=args.filter,
            since=args.since,
            verbose=args.verbose,
        )
    )
