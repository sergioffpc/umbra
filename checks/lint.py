# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Lints the repository: clang-tidy, the clang-query rules, pylint, actionlint.

clang-tidy (through LLVM's run-clang-tidy, in parallel) and the clang-query
rules analyse the translation units of the compilation database: all of them,
or only those the given files affect. pylint lints the Python files and
actionlint (with shellcheck) the workflows, all of them or those given. The
Python embedded in the workflows (see ``checks.embedded``) is checked for
formatting and linted with pylint too.

When the image provides ctcache, clang-tidy runs through it, by way of
``checks/clang_tidy_cache.py``: a translation unit whose inputs match those
of an earlier clean run is not analysed again. The inputs are the
preprocessed translation unit, with its comments (so a NOLINT counts) and
its #define and #include directives, clang-tidy's arguments and its
configuration (``--dump-config``). The cache lives under
``$XDG_CACHE_HOME/umbra/clang-tidy`` (``~/.cache`` by default), in a
directory per clang-tidy binary, so that another clang-tidy starts from an
empty cache; the directories of other binaries are removed. Only clean runs
are cached: a translation unit with findings is always analysed again.

With --since BASE, the files are those changed between BASE and HEAD,
renames counted by both names, as a pull request's CI lints them against its
base. A change to a file every translation unit depends on, the build's
configuration, the image's toolchain and dependencies, or the rules and the
scripts that run them, lints the whole repository instead.

The compilation database is this module's: it comes from the debug preset,
which ``run`` configures (``cmake --preset debug``) so the database is
current. Another build tree given with -p must already have one.

Usage: python3 -m checks.lint [-p BUILD_DIR] [--since BASE | PATH...]
"""

import argparse
from collections.abc import Sequence
import hashlib
import os
import pathlib
import posixpath
import re
import shutil
import sys
from typing import NamedTuple

from checks import affected
from checks import clang_query
from checks import embedded
from checks import formatting
from checks import git
from checks import report
from checks import sources

# ctcache's client, which the image installs.
CTCACHE_CLIENT = pathlib.Path("/opt/ctcache/clang_tidy_cache.py")
# The script through which run-clang-tidy runs clang-tidy and ctcache.
CLANG_TIDY_CACHE = git.PACKAGE_ROOT / "checks" / "clang_tidy_cache.py"

# The files a change to which may change what a linter reports on files the
# change does not touch: the build's configuration (every CMakeLists.txt
# among them), the toolchain and the dependencies the image pins, the
# linters' configurations and rules, and the scripts that select the files
# and run the linters. A directory ends with a slash.
WIDE_PATHS = (
    "CMakePresets.json",
    "cmake/",
    ".gitmodules",
    "third_party/",
    "docker/",
    ".devcontainer/",
    ".pylintrc",
    ".github/actionlint.yaml",
    "checks/queries/",
    "checks/affected.py",
    "checks/embedded.py",
    "checks/sources.py",
    "checks/clang_query.py",
    "checks/clang_tidy_cache.py",
    "checks/lint.py",
)
BUILD_FILE = "CMakeLists.txt"

TOOLS = (
    "cmake",
    "run-clang-tidy",
    "clang-tidy",
    "clang-query",
    "pylint",
    "actionlint",
)


def missing_tools() -> list[str]:
    """Returns the lint tools that are not on PATH."""
    return [tool for tool in TOOLS if shutil.which(tool) is None]


class ClangTidyCache(NamedTuple):
    """How run-clang-tidy runs clang-tidy through ctcache.

    Attributes:
        arguments: The arguments of run-clang-tidy that select
            ``checks/clang_tidy_cache.py`` as its clang-tidy.
        environment: The variables that script and ctcache read.
    """

    arguments: list[str]
    environment: dict[str, str]


def clang_tidy_cache_root() -> pathlib.Path:
    """Returns the directory that holds clang-tidy's caches."""
    base = os.environ.get("XDG_CACHE_HOME") or str(
        pathlib.Path.home() / ".cache"
    )
    return pathlib.Path(base) / "umbra" / "clang-tidy"


def binary_digest(path: pathlib.Path) -> str:
    """Returns a short digest of the contents of a file."""
    digest = hashlib.sha256()
    with path.open("rb") as binary:
        for chunk in iter(lambda: binary.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()[:16]


def prepare_clang_tidy_cache() -> ClangTidyCache:
    """Prepares the cache of the clang-tidy on PATH, which ctcache runs.

    Creates the cache directory of that binary and removes those of other
    binaries.

    Returns:
        How run-clang-tidy runs clang-tidy through the cache; empty when the
        image has no ctcache, and clang-tidy then runs uncached.
    """
    found = shutil.which("clang-tidy")
    if not CTCACHE_CLIENT.is_file() or found is None:
        return ClangTidyCache([], {})
    binary = pathlib.Path(found).resolve()
    root = clang_tidy_cache_root()
    directory = root / binary_digest(binary)
    if root.is_dir():
        for other in root.iterdir():
            if other != directory and other.is_dir():
                shutil.rmtree(other, ignore_errors=True)
    directory.mkdir(parents=True, exist_ok=True)
    return ClangTidyCache(
        ["-clang-tidy-binary", str(CLANG_TIDY_CACHE)],
        {
            "CTCACHE_CLIENT": str(CTCACHE_CLIENT),
            "CTCACHE_CLANG_TIDY": str(binary),
            "CTCACHE_DIR": str(directory),
            "CTCACHE_KEEP_COMMENTS": "1",
        },
    )


def is_wide(path: str) -> bool:
    """Returns whether a change to the file may change any lint finding."""
    return posixpath.basename(path) == BUILD_FILE or any(
        path.startswith(wide) if wide.endswith("/") else path == wide
        for wide in WIDE_PATHS
    )


def changed_since(base: str) -> list[str]:
    """Returns the files changed between a commit and HEAD.

    Args:
        base: The commit, such as a pull request's base.

    Returns:
        The changed files, relative to the repository root, renamed files by
        both names, deleted files included.
    """
    output = git.run(
        "diff",
        "--name-only",
        "-z",
        "--no-renames",
        "--ignore-submodules=none",
        base,
        "HEAD",
    )
    return [path for path in output.split("\0") if path]


def with_dependents(changed: Sequence[str]) -> list[str]:
    """Returns changed files with those a linter must check again with them.

    A Python file may break the modules that import it, and a workflow the
    ones that call it, so a change to one of them lints every one of its
    kind; a C++ file's dependents are the translation units that include it,
    which run finds.

    Args:
        changed: The changed files, relative to the repository root.

    Returns:
        The changed files, then every tracked Python file when one of them
        is Python, and every workflow when one of them is a workflow.
    """
    files = list(changed)
    tracked = sources.tracked()
    for is_kind in (sources.is_python, sources.is_workflow):
        if any(is_kind(path) for path in changed):
            files += [
                path for path in tracked if is_kind(path) and path not in files
            ]
    return files


def ensure_compile_database(build_dir: pathlib.Path) -> int:
    """Makes the compilation database of a build tree current.

    Configures the debug preset when the build tree is its own; any other
    build tree must already hold compile_commands.json.

    Args:
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when the database is ready.
    """
    if build_dir.resolve() == affected.DEFAULT_BUILD_DIR:
        status = git.call(["cmake", "--preset", "debug"], quiet=True).returncode
        return report.exit_status(
            "cannot configure the debug preset", "cmake --preset debug", status
        )
    database = build_dir / "compile_commands.json"
    return report.fail(
        "cannot lint the C++ sources",
        [] if database.is_file() else [f"{database} does not exist"],
    )


def clang_tidy(
    translation_units: Sequence[str], build_dir: pathlib.Path
) -> int:
    """Runs clang-tidy over translation units, in parallel.

    It runs through the cache when the image has ctcache.

    Args:
        translation_units: The sources, relative to the repository root.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when clang-tidy reports nothing.
    """
    cache = prepare_clang_tidy_cache()
    # run-clang-tidy selects the database entries whose path matches.
    patterns = [
        f"^{re.escape(str(git.REPO_ROOT / path))}$"
        for path in translation_units
    ]
    command = [
        "run-clang-tidy",
        "-quiet",
        "-p",
        str(build_dir),
        "-j",
        str(os.cpu_count() or 1),
        *cache.arguments,
        *patterns,
    ]
    status = git.call(command, env=cache.environment).returncode
    return report.exit_status(
        "clang-tidy found problems", "run-clang-tidy", status
    )


def pylint(paths: Sequence[str]) -> int:
    """Runs pylint (configured by .pylintrc) over Python files."""
    status = git.call(["pylint", "--score=n", *paths]).returncode
    return report.exit_status("pylint found problems", "pylint", status)


def embedded_python(scripts: Sequence[embedded.Script]) -> int:
    """Checks the formatting of embedded Python scripts and runs pylint.

    pylint reads each script from standard input under its workflow's name,
    so its messages carry the workflow's path and line numbers.

    Args:
        scripts: The scripts.

    Returns:
        The process exit status: 0 when every script passes.
    """
    errors = [
        error
        for script in scripts
        for error in formatting.check_python(
            script.path,
            script.code,
            "format it as pyink and isort would",
            script.name,
        )
    ]
    status = report.fail("embedded Python is not formatted", errors)
    for script in scripts:
        result = git.call(
            ["pylint", "--score=n", "--from-stdin", script.path],
            stdin=script.aligned(),
        )
        status = (
            report.exit_status(
                f"pylint found problems in {script.name}",
                "pylint",
                result.returncode,
            )
            or status
        )
    return status


def actionlint(paths: Sequence[str]) -> int:
    """Runs actionlint (and shellcheck through it) over workflows."""
    status = git.call(["actionlint", *paths]).returncode
    return report.exit_status("actionlint found problems", "actionlint", status)


def run(paths: Sequence[str] | None, build_dir: pathlib.Path) -> int:
    """Lints the given files, or the whole repository.

    Args:
        paths: The changed files, relative to the repository root; None for
            every file.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when every linter passes, 1 otherwise.
    """
    missing = missing_tools()
    if missing:
        return report.fail(
            "cannot lint",
            [
                "not found on PATH: " + ", ".join(missing),
                "lint in the devcontainer, the only supported environment",
            ],
        )
    if ensure_compile_database(build_dir):
        return 1
    if paths is None:
        files = sources.tracked()
        units = affected.database_sources(build_dir)
    else:
        units = affected.translation_units(paths, build_dir)
        # A deleted or renamed file has nothing left to lint.
        files = [path for path in paths if (git.REPO_ROOT / path).is_file()]
    status = 0
    if units:
        status = clang_tidy(units, build_dir) or status
        status = clang_query.run(units, build_dir) or status
    python = [path for path in files if sources.is_python(path)]
    if python:
        status = pylint(python) or status
    workflows = [path for path in files if sources.is_workflow(path)]
    if workflows:
        status = actionlint(workflows) or status
        scripts = embedded.scripts_of(workflows)
        if scripts:
            status = embedded_python(scripts) or status
    return status


def main(argv: Sequence[str] | None = None) -> int:
    """Lints the files given on the command line, or the whole repository.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every linter passes, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "-p",
        dest="build_dir",
        type=pathlib.Path,
        default=affected.DEFAULT_BUILD_DIR,
        help="build tree with compile_commands.json (default: build/debug)",
    )
    parser.add_argument(
        "--since",
        metavar="BASE",
        help="lint the files changed between BASE and HEAD",
    )
    parser.add_argument(
        "paths",
        nargs="*",
        metavar="PATH",
        help="changed file relative to the repository root (default: all)",
    )
    args = parser.parse_args(argv)
    if args.since is None:
        return run(args.paths or None, args.build_dir)
    if args.paths:
        parser.error("--since takes no PATH")
    changed = changed_since(args.since)
    wide = [path for path in changed if is_wide(path)]
    if wide:
        print(f"{wide[0]} changed: linting every file.")
        return run(None, args.build_dir)
    print(
        f"Linting what the {len(changed)} paths changed since {args.since}"
        " affect."
    )
    return run(with_dependents(changed), args.build_dir)


if __name__ == "__main__":
    sys.exit(main())
