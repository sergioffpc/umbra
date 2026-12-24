# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The repository's files: which ones there are and what kind each one is.

Every check asks the same questions: which files are there, which of them are
mine, and what do they hold? This module answers them, and gives each file
validator its command line.

Which files. git keeps a list of the files that belong to the repository, the
tracked files. The checks read only those, so a build tree or an editor's
backup is never checked. A submodule, the checkout of a dependency's own
repository, is never included.

Two versions of a file. ``git add`` copies a file from the working tree, the
files on disk, to the index, the content that the next commit will hold. The
author may then edit the file on disk again:

  working tree  ── git add ──>  index  ── git commit ──>  commit

A hook that runs before a commit has to check what is committed. So the
validators read the index with --staged (read_staged), and the disk otherwise
(read_working_tree).

What kind. The kind follows from the file's name alone (is_cpp, is_python and
the others). A path is a POSIX path relative to the repository root, as git
lists it.
"""

import argparse
from collections.abc import Callable, Iterable, Sequence
import pathlib
from typing import NamedTuple

from checks import git
from checks import report

# .cu is CUDA device code (CUDA kernels and OptiX programs), compiled by nvcc.
# .cuh is a header of it.
DEVICE_SUFFIXES = (".cu", ".cuh")
CPP_SUFFIXES = (".h", ".cc", ".h.in", ".cc.in") + DEVICE_SUFFIXES
HEADER_SUFFIXES = (".h", ".h.in", ".cuh")
# Files that carry an SPDX header: code, build and tool configuration.
SOURCE_SUFFIXES = CPP_SUFFIXES + (
    ".py",
    ".cmake",
    ".sh",
    ".toml",
    ".query",
    ".Dockerfile",
)
SOURCE_NAMES = (
    "CMakeLists.txt",
    ".clang-format",
    ".clang-tidy",
    ".clangd",
)
SOURCE_DIRS = (".githooks/", ".github/workflows/")
# Every file in .githooks/ is a Python 3 script without an extension.
HOOKS_DIR = ".githooks/"
WORKFLOWS_DIR = ".github/workflows/"
# The kinds of files (see kind_of). CI lints the first three each in a job of
# its own (python3 -m forge lint --cpp, --python, --workflows). Its job for the
# documents, lint --docs, runs the validators on every file.
KINDS = ("cpp", "python", "workflows", "docs")

# Reads the content of a file given its path.
Reader = Callable[[str], str]
# A file validator: returns the failures of a file given its path and
# content.
Validator = Callable[[str, str], list[report.Failure]]


def tracked() -> list[str]:
    """Returns the tracked files of the working tree."""
    paths = git.run("ls-files", "-z").split("\0")
    return [path for path in paths if (git.REPO_ROOT / path).is_file()]


def staged() -> list[str]:
    """Returns the files added, copied, modified or renamed in the index."""
    output = git.run(
        "diff",
        "--cached",
        "--name-only",
        "-z",
        "--diff-filter=ACMR",
        "--ignore-submodules=all",
    )
    return [path for path in output.split("\0") if path]


def repository_path(file: str) -> str:
    """Returns a file a tool printed relative to the repository root.

    Args:
        file: The file, absolute or relative to the repository root; a
            header may be reached through a build tree's links to include/.

    Returns:
        The file relative to the repository root, or as it was printed when
        it is outside the repository.
    """
    path = pathlib.Path(git.REPO_ROOT, file).resolve()
    if not path.is_relative_to(git.REPO_ROOT):
        return file
    return path.relative_to(git.REPO_ROOT).as_posix()


def read_working_tree(path: str) -> str:
    """Returns the content of a file of the working tree."""
    return (git.REPO_ROOT / path).read_text(encoding="utf-8")


def read_staged(path: str) -> str:
    """Returns the content of a file in the index."""
    return git.run("show", f":{path}")


def is_cpp(path: str) -> bool:
    """Returns whether the file is C++ source (including templates)."""
    return path.endswith(CPP_SUFFIXES)


def is_device_code(path: str) -> bool:
    """Returns whether the file is CUDA device code, compiled by nvcc."""
    return path.endswith(DEVICE_SUFFIXES)


def is_header(path: str) -> bool:
    """Returns whether the file is a C++ header."""
    return path.endswith(HEADER_SUFFIXES)


def is_cmake(path: str) -> bool:
    """Returns whether the file is CMake: a CMakeLists.txt or a module."""
    return (
        path.endswith(".cmake") or path.rpartition("/")[2] == "CMakeLists.txt"
    )


def is_python(path: str) -> bool:
    """Returns whether the file is a Python script or module."""
    return path.endswith(".py") or path.startswith(HOOKS_DIR)


def is_workflow(path: str) -> bool:
    """Returns whether the file is a GitHub Actions workflow."""
    return path.startswith(WORKFLOWS_DIR) and path.endswith((".yml", ".yaml"))


def kind_of(path: str) -> str:
    """Returns the kind of a file, one of KINDS.

    A Python file is ``python``, a workflow ``workflows`` and a Markdown
    file ``docs``. Every other file is ``cpp``: the C++ sources and what
    builds them, and the configuration files, which a C++ job checks too.
    """
    if is_python(path):
        return "python"
    if is_workflow(path):
        return "workflows"
    if path.endswith(".md"):
        return "docs"
    return "cpp"


def of_kind(paths: Iterable[str], kind: str | None) -> list[str]:
    """Returns the files of a kind among paths; every one when kind is None."""
    return [path for path in paths if kind is None or kind_of(path) == kind]


def is_source(path: str) -> bool:
    """Returns whether the file is source that must carry an SPDX header."""
    return (
        path.endswith(SOURCE_SUFFIXES)
        or pathlib.PurePosixPath(path).name in SOURCE_NAMES
        or path.startswith(SOURCE_DIRS)
    )


def validate_files(
    paths: Iterable[str],
    applies_to: Callable[[str], bool],
    validate: Validator,
    read: Reader = read_working_tree,
) -> list[report.Failure]:
    """Runs a file validator over the files it applies to.

    Args:
        paths: The candidate files.
        applies_to: Returns whether the validator applies to a file.
        validate: The validator.
        read: Reads the content of a file.

    Returns:
        The failures of every file.
    """
    return [
        error
        for path in paths
        if applies_to(path)
        for error in validate(path, read(path))
    ]


def validator_main(
    subject: str,
    applies_to: Callable[[str], bool],
    validate: Validator,
    argv: Sequence[str] | None = None,
) -> int:
    """The command-line entry point of a file validator.

    Validates the files given on the command line, or all tracked files when
    none is given. With --staged, it reads the staged content instead, and
    takes the staged files when none is given. --kind keeps the files of one
    kind. --json also writes the failures as JSON records (see ``report``).

    Args:
        subject: What the errors are about, for example ``"missing SPDX
            header"``.
        applies_to: Returns whether the validator applies to a file.
        validate: The validator.
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    args = parse_file_arguments(argv)
    with report.json_records(args.json):
        return report.fail(
            subject, validate_files(args.paths, applies_to, validate, args.read)
        )


class FileArguments(NamedTuple):
    """The command line of a file validator.

    Attributes:
        paths: The files to validate.
        read: Reads their content.
        json: The file that the failures are also written to as JSON
            records, ``-`` for standard output; None for none.
    """

    paths: list[str]
    read: Reader
    json: str | None


def parse_file_arguments(argv: Sequence[str] | None) -> FileArguments:
    """Parses the ``[--staged] [--kind KIND] [--json FILE] [PATH...]``
    arguments of a file validator.

    --kind keeps the files of that kind alone (see kind_of).

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The files to validate, how to read them and where the records go.
    """
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--staged",
        action="store_true",
        help="validate the staged content of the staged files",
    )
    parser.add_argument(
        "--kind",
        choices=KINDS,
        help="validate only the files of that kind",
    )
    parser.add_argument(
        "paths",
        nargs="*",
        metavar="PATH",
        help="file relative to the repository root (default: all tracked)",
    )
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    if args.staged:
        paths = of_kind(args.paths or staged(), args.kind)
        return FileArguments(paths, read_staged, args.json)
    paths = of_kind(args.paths or tracked(), args.kind)
    return FileArguments(paths, read_working_tree, args.json)
