# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The files whose includes reach oneTBB keep the default visibility.

A Release build compiles umbra with hidden visibility and whole-program
vtables (cmake/UmbraCompiler.cmake). Together they tell the link that umbra
sees every subclass of every class it compiles. The link then turns a call
through a vtable into a direct call when it sees one override. That is wrong
for oneTBB: libtbb hands umbra's code objects of subclasses that umbra never
sees, and a direct call runs the wrong function on them. A file whose
includes reach oneTBB is compiled with the default visibility instead, which
keeps those calls through the vtable. UmbraCompiler.cmake says which call
breaks, and why.

A module marks those files in its CMakeLists.txt, with the helper of
cmake/UmbraModules.cmake::

    umbra_keep_default_visibility(umbra_device_cpu arena.cc zone_render.cc)

A file reaches a covered header when it includes one, directly or through any
chain of umbra's own headers. oneTBB's headers are covered, and so are
OpenUSD's, which include them. ``zone_work.h`` includes
``oneapi/tbb/task_group.h``, so every file that includes ``zone_work.h``
reaches it. This validator fails:

- a C++ source file that reaches a covered header and is not marked;
- a mark whose file does not exist, reaches no covered header, or belongs to
  a target that keeps the default visibility already.

Every file of a bridge, and of a module or test built with exceptions
(EXCEPTIONS, umbra_enable_exceptions), keeps the default visibility already;
those files need no mark. A file belongs to the CMakeLists.txt of the
innermost directory above it that has one.

The validator follows ``#include "..."`` directives through umbra's files:
next to the including file, under include/, under the directory of its
CMakeLists.txt, and else the one tracked file of that name. It counts every
include, those under an ``#if`` too.

Usage: python3 -m checks.default_visibility [--staged] [--kind KIND]
                                            [--json FILE] [PATH...]
"""

from collections.abc import Sequence
import functools
import pathlib
import posixpath
import re
import sys

from checks import git
from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "default_visibility"

# The covered headers, by the start of the name an include gives them:
# - oneTBB, whose headers make virtual calls on objects that libtbb makes, of
#   subclasses that umbra never sees: tbb::task_group's tasks call reserve
#   and release on a d1::wait_tree_vertex_interface. oneapi/tbb.h and tbb/
#   are other names of the same headers;
# - OpenUSD, whose headers include oneTBB's. This validator reads no
#   third-party header, so it names them.
# OpenSubdiv is not covered: the classes umbra uses are called through their
# vtables by OpenSubdiv's own code alone, which the link does not change.
# Embree, CUDA and OptiX are C APIs, with no classes.
COVERED = ("oneapi/tbb/", "oneapi/tbb.h", "tbb/", "pxr/")

# The directories of the files built with umbra's Release flags.
ROOTS = ("src/", "tests/", "apps/", "bench/", "fuzz/")
# The C++ sources that a target compiles.
SOURCE_SUFFIX = ".cc"
BUILD_FILE = "CMakeLists.txt"
# The helper that marks a target's files.
HELPER = "umbra_keep_default_visibility"

INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
MARK = re.compile(rf"\b{HELPER}\s*\(([^)]*)\)")
# What builds a whole target with the default visibility.
WHOLE_TARGET = re.compile(
    r"\bumbra_add_bridge\s*\(|\bumbra_enable_exceptions\s*\(|\bEXCEPTIONS\b"
)
CMAKE_COMMENT = re.compile(r"#.*$", re.MULTILINE)


def applies_to(path: str) -> bool:
    """Returns whether the file is a C++ source or a CMakeLists.txt of the
    code built with umbra's Release flags."""
    if not path.startswith(ROOTS):
        return False
    return path.endswith(SOURCE_SUFFIX) or posixpath.basename(path) == (
        BUILD_FILE
    )


@functools.cache
def read(path: str) -> str | None:
    """Returns the content of a file of the working tree; None when there is
    no such file."""
    file = git.REPO_ROOT / path
    return file.read_text(encoding="utf-8") if file.is_file() else None


@functools.cache
def tracked_by_name() -> dict[str, list[str]]:
    """Returns the tracked C++ files under ROOTS and include/, by name."""
    found: dict[str, list[str]] = {}
    for path in sources.tracked():
        if sources.is_cpp(path) and path.startswith((*ROOTS, "include/")):
            found.setdefault(posixpath.basename(path), []).append(path)
    return found


@functools.cache
def build_file_of(path: str) -> str | None:
    """Returns the CMakeLists.txt of the innermost directory above a file
    that has one; None when no directory up to the root has one."""
    directory = pathlib.PurePosixPath(path).parent
    while directory.parts:
        candidate = (directory / BUILD_FILE).as_posix()
        if read(candidate) is not None:
            return candidate
        directory = directory.parent
    return None


def resolve(includer: str, name: str) -> str | None:
    """Returns umbra's file that a quoted include names; None when it names
    none.

    Args:
        includer: The including file, relative to the repository root.
        name: The name the include gives, as written between the quotes.
    """
    build_file = build_file_of(includer)
    bases = [posixpath.dirname(includer), "include"]
    if build_file is not None:
        bases.append(posixpath.dirname(build_file))
    for base in bases:
        candidate = posixpath.normpath(posixpath.join(base, name))
        if read(candidate) is not None:
            return candidate
    named = [
        path
        for path in tracked_by_name().get(posixpath.basename(name), [])
        if path.endswith("/" + name)
    ]
    return named[0] if len(named) == 1 else None


def is_covered(name: str) -> bool:
    """Returns whether an include names a covered header."""
    return name.startswith(COVERED)


def chain(path: str, text: str) -> list[str] | None:
    """Returns how a file reaches a covered header.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        umbra's headers from the file to the covered header, the covered
        header last, as each include names it; None when the file reaches
        none.
    """
    includes = INCLUDE.findall(text)
    for _, name in includes:
        if is_covered(name):
            return [name]
    for quote, name in includes:
        header = resolve(path, name) if quote == '"' else None
        found = None if header is None else header_chain(header)
        if found is not None:
            return [header, *found]
    return None


# The headers whose chain is being found, which a cycle of includes would
# visit again.
_OPEN: set[str] = set()


@functools.cache
def header_chain(header: str) -> tuple[str, ...] | None:
    """Returns how a header of umbra reaches a covered header, as chain
    does; None when it reaches none, or when it is on the chain being found
    already."""
    text = read(header)
    if text is None or header in _OPEN:
        return None
    _OPEN.add(header)
    try:
        found = chain(header, text)
    finally:
        _OPEN.discard(header)
    return None if found is None else tuple(found)


def marks(build_file: str, text: str) -> list[tuple[str, int]]:
    """Returns the files a CMakeLists.txt marks.

    Args:
        build_file: The CMakeLists.txt, relative to the repository root.
        text: The content of the CMakeLists.txt.

    Returns:
        Each marked file, relative to the repository root, and the line of its
        mark.
    """
    code = CMAKE_COMMENT.sub("", text)
    directory = posixpath.dirname(build_file)
    found = []
    for match in MARK.finditer(code):
        line = code.count("\n", 0, match.start()) + 1
        for file in match.group(1).split()[1:]:
            found.append(
                (posixpath.normpath(posixpath.join(directory, file)), line)
            )
    return found


def keeps_whole_target(build_file: str) -> bool:
    """Returns whether a CMakeLists.txt builds its targets with the default
    visibility: a bridge, or a target with exceptions."""
    text = read(build_file) or ""
    return WHOLE_TARGET.search(CMAKE_COMMENT.sub("", text)) is not None


def validate_source(path: str, text: str) -> list[report.Failure]:
    """Validates that a C++ source that reaches a covered header is marked."""
    build_file = build_file_of(path)
    if build_file is None or keeps_whole_target(build_file):
        return []
    found = chain(path, text)
    if found is None:
        return []
    if path in {file for file, _ in marks(build_file, read(build_file) or "")}:
        return []
    through = " -> ".join(found)
    return [
        report.Failure(
            RULE,
            f"reaches {through}: mark it with {HELPER} in " f"{build_file}",
            path,
        )
    ]


def validate_build_file(path: str, text: str) -> list[report.Failure]:
    """Validates that each mark of a CMakeLists.txt is needed."""
    failures = []
    whole_target = keeps_whole_target(path)
    for file, line in marks(path, text):
        content = read(file)
        if content is None:
            problem = "is no file"
        elif whole_target:
            problem = "is built with the default visibility already"
        elif chain(file, content) is None:
            problem = "reaches no covered header"
        else:
            continue
        failures.append(
            report.Failure(
                RULE, f"{HELPER} marks {file}, which {problem}", path, line
            )
        )
    return failures


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates the marks of default visibility.

    Args:
        path: A C++ source or a CMakeLists.txt, relative to the repository
            root.
        text: The content of the file.

    Returns:
        The failures; empty when the file is valid.
    """
    if posixpath.basename(path) == BUILD_FILE:
        return validate_build_file(path, text)
    return validate_source(path, text)


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main(
        "default visibility not kept where oneTBB is reached",
        applies_to,
        validate,
        argv,
    )


if __name__ == "__main__":
    sys.exit(main())
