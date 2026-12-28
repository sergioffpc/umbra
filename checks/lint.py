# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Lints the repository: clang-tidy with umbra's rules, pylint, actionlint.

A linter reads code without running it, and looks for mistakes that the
compiler accepts: a value never used, a name against the style, a copy that
could be avoided. Each language has linters of its own:

- C++: clang-tidy, with umbra's own rules among its checks
  (``checks.umbra_rules``). It analyzes the translation units of apps/umbra/
  and src/, and through them the headers (``checks.affected``). LLVM's
  run-clang-tidy runs clang-tidy on many at once.
- Python: pylint.
- The workflows: actionlint, which also runs shellcheck on their shell
  scripts. The Python embedded in them (``checks.embedded``) gets a formatting
  check and pylint too.

--kind runs the linters of one kind of file alone (see
``checks.sources.kind_of``): ``cpp``, ``python`` or ``workflows``. CI runs
each kind in a job of its own.

Which files. With no argument, the linters read every file. With paths, they
read those files, and the translation units that the paths affect. With
--since BASE, the paths are the files changed between the commit BASE and
HEAD. A renamed file counts by both names. CI lints a pull request this way,
against its base.

Some changes can alter what a linter says of any file. With --since, a change
to one of these lints the whole repository (WIDE_PATHS):

- a file every translation unit depends on;
- the build's configuration;
- the image's toolchain and dependencies;
- the rules and the scripts that run them.

The compilation database. The C++ linters need the command that compiles each
file, which CMake writes in the build tree. By default, that is the tree of
the debug preset, and ``run`` configures it (``cmake --preset debug``) to keep
it current. Another build tree given with -p must already have the database.

The build loads precompiled headers (cmake/UmbraPrecompiledHeaders.cmake),
and its commands say so. The linters read a copy of the database without
those flags, in ``lint/`` under the build tree. They then parse each header
that a file includes, as the file names it: the precompiled headers need not
be built first, and misc-include-cleaner sees only the file's own #include
lines.

The cache. clang-tidy is slow, and most files are the same from one lint to
the next. clang-tidy runs by way of ``checks/clang_tidy_cache.py``, and,
when the image provides ctcache, through it. ctcache skips a translation unit
whose inputs match those of an earlier run, and prints again what that run
printed. The inputs are:

- the preprocessed translation unit, with its comments, so a NOLINT counts;
- its #define and #include directives;
- clang-tidy's arguments;
- clang-tidy's configuration (``--dump-config``).

ctcache keeps every run with its output and exit status
(``CTCACHE_SAVE_OUTPUT``), so a translation unit with a warning of a unit
rule, or with a failure, is not analyzed again either. It hashes paths
relative to the tree's root, and ``checks/clang_tidy_cache.py`` keeps the
output that way too, so every worktree of a machine shares the cache
(``checks.tool_cache`` says where it is).

The findings. Each tool prints its findings as it always does. This module
also reads them back from the output as failures (see ``checks.report``), so
that --json FILE can write them as records. clang-tidy's warnings are those
of umbra's unit rules, and ``checks.umbra_rules`` says which of them fail.
The rule of a failure is:

- a clang-tidy diagnostic's check;
- a pylint message's symbol;
- an actionlint error's rule.

Usage: python3 -m checks.lint [-p BUILD_DIR] [--kind KIND] [--json FILE]
                              [--since BASE | PATH...]
"""

import argparse
from collections.abc import Sequence
import json
import os
import pathlib
import posixpath
import re
import shlex
import shutil
import sys

from checks import affected
from checks import embedded
from checks import formatting
from checks import git
from checks import report
from checks import sources
from checks import tool_cache
from checks import umbra_rules

# The flag of a compile that loads a precompiled header, which checks it.
PCH_CHECK_FLAG = "-Winvalid-pch"
# The flags, each passed through -Xclang, that load a precompiled header: the
# precompiled header, and the header that stands for it.
PCH_LOAD_FLAGS = ("-include-pch", "-include")
# The header that stands for a precompiled header, as CMake names it.
PCH_HEADER = "cmake_pch.hxx"

# ctcache's client, which the image installs.
CTCACHE_CLIENT = pathlib.Path("/opt/ctcache/clang_tidy_cache.py")
# The script through which run-clang-tidy runs clang-tidy, with the custom
# checks, and ctcache.
CLANG_TIDY_CACHE = git.PACKAGE_ROOT / "checks" / "clang_tidy_cache.py"

# The files whose change may change what a linter reports on other files:
# - the build's configuration, every CMakeLists.txt among it;
# - the toolchain and the dependencies the image pins;
# - the linters' configurations and rules;
# - the scripts that select the files and run the linters.
# A directory ends with a slash. A .clang-tidy file is not here: it changes
# only what lies below its directory (checks.affected).
WIDE_PATHS = (
    "CMakePresets.json",
    "cmake/",
    ".gitmodules",
    "third_party/",
    "docker/",
    ".devcontainer/",
    ".pylintrc",
    ".github/actionlint.yaml",
    "checks/affected.py",
    "checks/embedded.py",
    "checks/sources.py",
    "checks/clang_tidy_cache.py",
    "checks/lint.py",
    "checks/umbra_rules.py",
)
BUILD_FILE = "CMakeLists.txt"

# The rule of the failures of the lint itself: a tool or a compilation
# database that is missing.
RULE = "lint"
# A clang-tidy warning: ``file:line:column: warning: message [check]``.
CLANG_TIDY_WARNING = re.compile(
    r"^(?P<file>[^\s:][^:\n]*):(?P<line>\d+):(?P<column>\d+): "
    r"warning: (?P<message>.*?)(?: \[(?P<rule>[^\]\s]+)\])?$",
    re.MULTILINE,
)
# A clang-tidy error: ``file:line:column: error: message [checks]``, where the
# checks are the check's name and, under WarningsAsErrors,
# ``-warnings-as-errors``.
CLANG_TIDY_ERROR = re.compile(
    r"^(?P<file>[^\s:][^:\n]*):(?P<line>\d+):(?P<column>\d+): "
    r"error: (?P<message>.*?)(?: \[(?P<rule>[^\]\s]+)\])?$",
    re.MULTILINE,
)
# A pylint message: ``file:line:column: C0114: message (symbol)``.
PYLINT = re.compile(
    r"^(?P<file>[^\s:][^:\n]*):(?P<line>\d+):(?P<column>\d+): "
    r"[A-Z]\d+: (?P<message>.*) \((?P<rule>[a-z0-9-]+)\)$",
    re.MULTILINE,
)
# An actionlint error: ``file:line:column: message [rule]``.
ACTIONLINT = re.compile(
    r"^(?P<file>[^\s:][^:\n]*):(?P<line>\d+):(?P<column>\d+): "
    r"(?P<message>.*) \[(?P<rule>[a-z0-9-]+)\]$",
    re.MULTILINE,
)

# The linters' programs, by the kind of file they lint.
TOOLS = {
    "cpp": ("cmake", "run-clang-tidy", "clang-tidy"),
    "python": ("pylint",),
    "workflows": ("actionlint", "pylint"),
}
# The kinds of file that the linters lint.
KINDS = tuple(TOOLS)


def missing_tools(kinds: Sequence[str] = KINDS) -> list[str]:
    """Returns the tools that the linters of some kinds need and PATH lacks."""
    needed = dict.fromkeys(tool for kind in kinds for tool in TOOLS[kind])
    return [tool for tool in needed if shutil.which(tool) is None]


def clang_tidy_cache() -> dict[str, str]:
    """Prepares the cache of the clang-tidy on PATH, which ctcache runs.

    Creates the cache directory of that binary and removes those of other
    binaries.

    Returns:
        The variables that ``checks/clang_tidy_cache.py`` and ctcache read.
        They are empty when the image has no ctcache. clang-tidy then runs
        uncached.
    """
    found = shutil.which("clang-tidy")
    if not CTCACHE_CLIENT.is_file() or found is None:
        return {}
    binary = pathlib.Path(found).resolve()
    directory = tool_cache.prepare("clang-tidy", binary)
    return {
        "CTCACHE_CLIENT": str(CTCACHE_CLIENT),
        "CTCACHE_CLANG_TIDY": str(binary),
        "CTCACHE_DIR": str(directory),
        "CTCACHE_KEEP_COMMENTS": "1",
        # Every run is kept with its output and its exit status, which a hit
        # gives back: a translation unit with a warning is not analyzed again.
        "CTCACHE_SAVE_OUTPUT": "1",
        # ctcache removes the tree's root from the paths it hashes, so every
        # worktree shares the cache.
        "CTCACHE_STRIP": re.escape(f"{git.PACKAGE_ROOT}/"),
    }


def findings(
    pattern: re.Pattern[str], output: str, tool: str
) -> list[report.Failure]:
    """Returns the findings a tool printed, as failures.

    Args:
        pattern: Matches one finding, with the groups file, line, column,
            message and rule.
        output: The tool's standard output.
        tool: The rule of a finding that names none.

    Returns:
        The failures, in order, each once: clang-tidy prints a header's
        finding once per translation unit that includes it.
    """
    found = {}
    for match in pattern.finditer(output):
        checks = (match.group("rule") or "").split(",")
        rule = next(
            (check for check in checks if check and check[0] != "-"), tool
        )
        failure = report.Failure(
            rule,
            match.group("message"),
            sources.repository_path(match.group("file")),
            int(match.group("line")),
            int(match.group("column")),
            tagged=True,
        )
        found[failure] = None
    return list(found)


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

    A changed file may break another that did not change. A module that
    renames a function breaks the modules that call it. A workflow may break
    the workflows that call it. So a change to a Python file lints every
    Python file, and a change to a workflow lints every workflow. ``run``
    finds the translation units that a changed C++ file affects.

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

    Configures the debug preset when the build tree is the preset's own.
    Any other build tree must already hold compile_commands.json.

    Args:
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when the database is ready.
    """
    if build_dir.resolve() == affected.DEFAULT_BUILD_DIR:
        status = git.call(["cmake", "--preset", "debug"], quiet=True).returncode
        return report.exit_status(
            "cannot configure the debug preset",
            "cmake --preset debug",
            status,
            rule="cmake",
        )
    database = build_dir / "compile_commands.json"
    return report.fail(
        "cannot lint the C++ sources",
        report.messages(
            RULE, [] if database.is_file() else [f"{database} does not exist"]
        ),
    )


def without_precompiled_headers(arguments: Sequence[str]) -> list[str]:
    """Returns a compile command without the flags of a precompiled header.

    Args:
        arguments: The compiler and its arguments.

    Returns:
        The arguments without -Winvalid-pch, and without the four arguments
        "-Xclang <flag> -Xclang <file>" of each flag of PCH_LOAD_FLAGS whose
        file is the precompiled header or the header that stands for it.
    """
    kept: list[str] = []
    index = 0
    while index < len(arguments):
        window = arguments[index : index + 4]
        if (
            len(window) == 4
            and window[0] == window[2] == "-Xclang"
            and window[1] in PCH_LOAD_FLAGS
            and PCH_HEADER in pathlib.PurePath(window[3]).name
        ):
            index += 4
            continue
        if arguments[index] != PCH_CHECK_FLAG:
            kept.append(arguments[index])
        index += 1
    return kept


def lint_database(build_dir: pathlib.Path) -> pathlib.Path:
    """Writes the compilation database that the C++ linters read.

    Args:
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The directory of the copy: lint/ under the build tree. Its commands
        load no precompiled header.
    """
    database = json.loads(
        (build_dir / "compile_commands.json").read_text(encoding="utf-8")
    )
    for entry in database:
        if "arguments" in entry:
            entry["arguments"] = without_precompiled_headers(entry["arguments"])
        else:
            entry["command"] = shlex.join(
                without_precompiled_headers(shlex.split(entry["command"]))
            )
    directory = build_dir / "lint"
    directory.mkdir(exist_ok=True)
    (directory / "compile_commands.json").write_text(
        json.dumps(database, indent=2) + "\n", encoding="utf-8"
    )
    return directory


def clang_tidy(
    translation_units: Sequence[str], build_dir: pathlib.Path
) -> int:
    """Runs clang-tidy over translation units, in parallel.

    It runs umbra's rules too, through ``checks/clang_tidy_cache.py``, and
    through the cache when the image has ctcache.

    Args:
        translation_units: The sources, relative to the repository root.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when clang-tidy reports only warnings
        that do not fail (``checks.umbra_rules``).
    """
    environment = clang_tidy_cache()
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
        "-clang-tidy-binary",
        str(CLANG_TIDY_CACHE),
        *patterns,
    ]
    # run-clang-tidy is a Python script that never flushes its progress. Python
    # holds back what it writes to a pipe, unless it runs unbuffered.
    result = git.tee(command, env={**environment, "PYTHONUNBUFFERED": "1"})
    failing, warnings = umbra_rules.partition(
        findings(CLANG_TIDY_WARNING, result.stdout, "clang-tidy")
    )
    report.warn("umbra's unit rules warn", warnings)
    status = report.exit_status(
        "clang-tidy found problems",
        "run-clang-tidy",
        result.returncode,
        rule="clang-tidy",
        findings=findings(CLANG_TIDY_ERROR, result.stdout, "clang-tidy"),
    )
    return report.fail("umbra's unit rules fail", failing) or status


def pylint(paths: Sequence[str]) -> int:
    """Runs pylint (configured by .pylintrc) over Python files."""
    result = git.tee(["pylint", "--score=n", *paths])
    return report.exit_status(
        "pylint found problems",
        "pylint",
        result.returncode,
        findings=findings(PYLINT, result.stdout, "pylint"),
    )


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
            script.line,
        )
    ]
    status = report.fail("embedded Python is not formatted", errors)
    for script in scripts:
        result = git.tee(
            ["pylint", "--score=n", "--from-stdin", script.path],
            stdin=script.aligned(),
        )
        status = (
            report.exit_status(
                f"pylint found problems in {script.name}",
                "pylint",
                result.returncode,
                findings=findings(PYLINT, result.stdout, "pylint"),
            )
            or status
        )
    return status


def actionlint(paths: Sequence[str]) -> int:
    """Runs actionlint (and shellcheck through it) over workflows."""
    result = git.tee(["actionlint", *paths])
    return report.exit_status(
        "actionlint found problems",
        "actionlint",
        result.returncode,
        findings=findings(ACTIONLINT, result.stdout, "actionlint"),
    )


def run(
    paths: Sequence[str] | None,
    build_dir: pathlib.Path,
    kinds: Sequence[str] = KINDS,
) -> int:
    """Lints the given files, or the whole repository.

    Args:
        paths: The changed files, relative to the repository root; None for
            every file.
        build_dir: The build tree holding compile_commands.json.
        kinds: The kinds of file whose linters run.

    Returns:
        The process exit status: 0 when every linter passes, 1 otherwise.
    """
    missing = missing_tools(kinds)
    if missing:
        return report.fail(
            "cannot lint",
            report.messages(
                RULE,
                [
                    "not found on PATH: " + ", ".join(missing),
                    "lint in the devcontainer, the only supported environment",
                ],
            ),
        )
    if paths is None:
        files = sources.tracked()
    else:
        # A deleted or renamed file has nothing left to lint.
        files = [path for path in paths if (git.REPO_ROOT / path).is_file()]
    status = 0
    if "cpp" in kinds:
        status = lint_cpp(paths, build_dir)
    python = [path for path in files if sources.is_python(path)]
    if python and "python" in kinds:
        status = pylint(python) or status
    workflows = [path for path in files if sources.is_workflow(path)]
    if workflows and "workflows" in kinds:
        status = actionlint(workflows) or status
        scripts = embedded.scripts_of(workflows)
        if scripts:
            status = embedded_python(scripts) or status
    return status


def lint_cpp(paths: Sequence[str] | None, build_dir: pathlib.Path) -> int:
    """Runs clang-tidy, umbra's rules among its checks.

    Args:
        paths: The changed files, relative to the repository root; None for
            every file.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The process exit status: 0 when clang-tidy passes, 1 otherwise.
    """
    if ensure_compile_database(build_dir):
        return 1
    if paths is None:
        units = affected.database_sources(build_dir)
    else:
        units = affected.translation_units(paths, build_dir)
    if not units:
        return 0
    database = lint_database(build_dir)
    return clang_tidy(units, database)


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
        "--kind",
        choices=KINDS,
        help="run only the linters of that kind of file",
    )
    parser.add_argument(
        "paths",
        nargs="*",
        metavar="PATH",
        help="changed file relative to the repository root (default: all)",
    )
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    if args.since is not None and args.paths:
        parser.error("--since takes no PATH")
    kinds = KINDS if args.kind is None else (args.kind,)
    with report.json_records(args.json):
        return lint(args.since, args.paths, args.build_dir, kinds)


def lint(
    since: str | None,
    paths: Sequence[str],
    build_dir: pathlib.Path,
    kinds: Sequence[str] = KINDS,
) -> int:
    """Lints what the command line names.

    Args:
        since: The commit whose changes up to HEAD are linted; None to lint
            the paths.
        paths: The changed files; every file when empty.
        build_dir: The build tree holding compile_commands.json.
        kinds: The kinds of file whose linters run.

    Returns:
        The process exit status: 0 when every linter passes, 1 otherwise.
    """
    if since is None:
        return run(paths or None, build_dir, kinds)
    changed = changed_since(since)
    wide = [path for path in changed if is_wide(path)]
    if wide:
        print(f"{wide[0]} changed: linting every file.")
        return run(None, build_dir, kinds)
    print(
        f"Linting what the {len(changed)} paths changed since {since}"
        " affect."
    )
    return run(with_dependents(changed), build_dir, kinds)


if __name__ == "__main__":
    sys.exit(main())
