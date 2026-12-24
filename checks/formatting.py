# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Formats the sources: clang-format for C++, pyink and isort for Python.

A formatter lays code out by fixed rules: where a line breaks, how far it is
indented, in what order the imports stand. It changes nothing that the code
does. With every file laid out by the same program, a diff shows only what
its author meant to change.

This module formats the given files in place, or every tracked C++ and Python
file when none is given. With --check, it changes no file, and fails when
formatting would change one. ``python3 -m forge lint`` and CI run it so. With
--kind cpp or --kind python, it takes the files of that kind alone (see
``checks.sources.kind_of``).

The ``check_*`` functions check content without changing any file. The
pre-commit hook checks the staged changes with check_staged_cpp and
check_staged_python. The linter checks the Python embedded in the workflows
with check_python.

Usage: python3 -m checks.formatting [--check] [--kind KIND] [PATH...]
"""

import argparse
from collections.abc import Sequence
import shutil
import sys

from checks import git
from checks import report
from checks import sources

# The rule that names the formatting's failures.
RULE = "formatting"
TOOLS = ("clang-format", "git-clang-format", "pyink", "isort")
# The C++ suffixes as git-clang-format matches them. It matches the last
# extension, so ".cc.in" becomes "in". Without this list, git-clang-format
# also formats its defaults, such as JSON. The C++-only .clang-format cannot
# style those.
CLANG_FORMAT_EXTENSIONS = ",".join(
    sorted({suffix.rsplit(".", 1)[-1] for suffix in sources.CPP_SUFFIXES})
)
# What git-clang-format prints when the staged changes are formatted.
CLEAN_OUTPUTS = (
    "",
    "no modified files to format",
    "clang-format did not modify any files",
)


def missing_tools() -> list[str]:
    """Returns the formatting tools that are not on PATH."""
    return [tool for tool in TOOLS if shutil.which(tool) is None]


def formatters(path: str) -> tuple[str, ...]:
    """Returns the tools that format a file; empty for a kind not formatted."""
    if sources.is_cpp(path):
        return ("clang-format",)
    if sources.is_python(path):
        return ("isort", "pyink")
    return ()


def format_files(paths: Sequence[str], quiet: bool = False) -> int:
    """Formats C++ and Python files in place.

    Args:
        paths: The files, relative to the repository root; other kinds of
            files are skipped.
        quiet: Whether to discard the formatters' standard output, for a
            caller whose own output must stay clean.

    Returns:
        The process exit status: 0 when every formatter succeeded.
    """
    status = 0
    commands = []
    cpp = [path for path in paths if sources.is_cpp(path)]
    if cpp:
        commands = [["clang-format", "-i", *cpp]]
    python = [path for path in paths if sources.is_python(path)]
    if python:
        commands += [
            ["isort", "--quiet", *python],
            ["pyink", "--quiet", *python],
        ]
    for command in commands:
        status = git.call(command, quiet=quiet).returncode or status
    return status


def check_files(paths: Sequence[str]) -> int:
    """Checks that C++ and Python files are formatted, without changing them.

    Args:
        paths: The files, relative to the repository root; other kinds of
            files are skipped.

    Returns:
        The process exit status: 0 when no formatter would change a file.
    """
    checks = []
    cpp = [path for path in paths if sources.is_cpp(path)]
    if cpp:
        checks = [("C++", ["clang-format", "--dry-run", "-Werror", *cpp])]
    python = [path for path in paths if sources.is_python(path)]
    if python:
        checks += [
            ("Python imports", ["isort", "--check-only", "--diff", *python]),
            ("Python", ["pyink", "--check", "--diff", "--quiet", *python]),
        ]
    errors = [
        report.Failure(
            RULE,
            f"{kind} sources are not formatted (run python3 -m forge format)",
        )
        for kind, command in checks
        if git.call(command).returncode
    ]
    return report.fail("sources are not formatted", errors)


def check_python(
    path: str,
    text: str,
    remedy: str = "run python3 -m forge format",
    line: int | None = None,
) -> list[report.Failure]:
    """Checks that Python source is formatted, without changing any file.

    Args:
        path: An existing file, relative to the repository root; it selects
            the configuration (isort skips files that do not exist).
        text: The content to check.
        remedy: How to fix the content, appended to each message.
        line: The line of the file where the content starts, when it is
            embedded in it; None when it is the whole file.

    Returns:
        The failures; empty when the content is formatted.
    """
    checks = (
        (
            "imports not sorted",
            ["isort", "--check-only", "--diff", "--filename", path, "-"],
        ),
        (
            "not formatted",
            [
                "pyink",
                "--check",
                "--diff",
                "--quiet",
                "--stdin-filename",
                path,
                "-",
            ],
        ),
    )
    return [
        report.Failure(RULE, f"{problem} ({remedy})", path, line)
        for problem, command in checks
        if git.call(command, stdin=text).returncode
    ]


def check_staged_cpp() -> int:
    """Checks the formatting of the staged C++ changes.

    git-clang-format reads only the lines that the staged changes touch. A
    line laid out wrongly elsewhere in the file does not fail the commit.

    Returns:
        The process exit status: 0 when git-clang-format changes nothing.
    """
    result = git.call(
        [
            "git",
            "clang-format",
            "--staged",
            "--diff",
            "--quiet",
            "--extensions",
            CLANG_FORMAT_EXTENSIONS,
        ],
        capture=True,
    )
    output = result.stdout.strip()
    if output in CLEAN_OUTPUTS and not result.returncode:
        return 0
    print(output, file=sys.stderr)
    return report.fail(
        "staged C++ changes are not formatted",
        report.messages(
            RULE,
            [
                "run python3 -m forge format (or git clang-format) and stage"
                " the result"
            ],
        ),
    )


def check_staged_python(paths: Sequence[str]) -> int:
    """Checks the formatting of the staged content of Python files.

    Args:
        paths: The staged files; other kinds of files are skipped.

    Returns:
        The process exit status: 0 when every Python file is formatted.
    """
    errors = [
        error
        for path in paths
        if sources.is_python(path)
        for error in check_python(path, sources.read_staged(path))
    ]
    return report.fail("staged Python files are not formatted", errors)


def main(argv: Sequence[str] | None = None) -> int:
    """Formats, or with --check checks, the given files or every tracked file.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every formatter succeeded, or with
        --check when every file is formatted.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--check",
        action="store_true",
        help="change no file: fail when one is not formatted",
    )
    parser.add_argument(
        "--kind",
        choices=("cpp", "python"),
        help="format only the files of that kind",
    )
    parser.add_argument(
        "paths",
        nargs="*",
        metavar="PATH",
        help="file relative to the repository root (default: all tracked)",
    )
    args = parser.parse_args(argv)
    paths = sources.of_kind(args.paths or sources.tracked(), args.kind)
    return check_files(paths) if args.check else format_files(paths)


if __name__ == "__main__":
    sys.exit(main())
