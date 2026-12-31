# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The translation units a change affects.

The compiler reads C++ one source file at a time. A source file, with all the
headers it includes, is a translation unit. To analyze every translation unit
of umbra takes minutes, and most changes touch few of them. This module finds
the few, so that a lint reads only those.

A header is no translation unit of its own. It is read as part of each source
file that includes it. So a changed header affects every source that includes
it, directly or through other headers:

  thread_wait.h ──included by──> wait_sampler.h ──included by──>
      machine_sample.cc

A change to ``thread_wait.h`` thus affects ``machine_sample.cc``, which never
names that header. To find such files, the module works in three steps:

1. It reads the ``#include "..."`` lines of every C++ file (includes).
2. It turns them around: for each file, the files that include it
   (included_by).
3. It starts from the changed files, and adds the files that include them,
   then the files that include those, until no new file comes (including).

Which file an include names. Only an include in quotes names a file of
umbra. Its name is relative to the including file, or of the form
"umbra/<module>/<header>.h" from include/. A test also includes the headers
of the test-support libraries under tests/ by name.

Configuration. A .clang-tidy file says what clang-tidy looks for below its
directory. A change to one affects every translation unit there.

Which translation units count. CMake writes the list of all it compiles in
the build tree, the compilation database (compile_commands.json). Of those,
only the files that git tracks count: a build also compiles sources that it
generated. And only umbra's own code is linted: the translation units of
apps/umbra/ and src/, and through them the headers of include/. The tests
and benchmarks are left out. So is apps/penumbra/, which is Python.

Tests. forge.test_selection uses the same steps to select the tests that a
change needs. There every tracked translation unit counts, the tests' among
them. Each one leads to the CMake targets that compile it: a target is a
library or a program of the build. The compilation database names them in the
path of each object file.

Usage: python3 -m checks.affected [-p BUILD_DIR] [PATH...]
"""

import argparse
from collections.abc import Iterable, Sequence
import json
import pathlib
import posixpath
import re
import sys

from checks import git
from checks import sources

DEFAULT_BUILD_DIR = git.REPO_ROOT / "build" / "debug"
# The directories whose translation units are linted.
LINTED_DIRS = ("apps/umbra/", "src/")
# The directory where the build tree keeps the object files of a target, what
# its sources compile to: CMakeFiles/<target>.dir/.
OBJECT_DIR = re.compile(r"(?:^|/)CMakeFiles/(?P<target>[^/]+)\.dir/")
QUOTED_INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)
PUBLIC_INCLUDE_DIR = "include"
TESTS_DIR = "tests/"
TIDY_CONFIG = ".clang-tidy"


def database_sources(build_dir: pathlib.Path) -> list[str]:
    """Returns the tracked sources of a compilation database.

    Args:
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The sources compiled in the build tree that are files of the
        repository under LINTED_DIRS, relative to its root, without
        duplicates. Device code is left out: nvcc compiles it, and clang-tidy
        cannot read its commands.
    """
    database = json.loads(
        (build_dir / "compile_commands.json").read_text(encoding="utf-8")
    )
    tracked = set(sources.tracked())
    found = []
    for entry in database:
        path = pathlib.Path(entry["directory"], entry["file"]).resolve()
        if not path.is_relative_to(git.REPO_ROOT):
            continue
        relative = path.relative_to(git.REPO_ROOT).as_posix()
        if sources.is_device_code(relative) or not relative.startswith(
            LINTED_DIRS
        ):
            continue
        if relative in tracked and relative not in found:
            found.append(relative)
    return found


def database_targets(build_dir: pathlib.Path) -> dict[str, set[str]]:
    """Returns the targets that compile each tracked source.

    Args:
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The CMake targets whose object files each tracked source compiles
        to, by source. The sources are the files of the repository that the
        compilation database compiles, relative to its root. Device code and
        the tests are among them. A source that several targets compile is
        in each of them.
    """
    database = json.loads(
        (build_dir / "compile_commands.json").read_text(encoding="utf-8")
    )
    tracked = set(sources.tracked())
    found: dict[str, set[str]] = {}
    for entry in database:
        path = pathlib.Path(entry["directory"], entry["file"]).resolve()
        match = OBJECT_DIR.search(entry.get("output", ""))
        if match is None or not path.is_relative_to(git.REPO_ROOT):
            continue
        relative = path.relative_to(git.REPO_ROOT).as_posix()
        if relative in tracked:
            found.setdefault(relative, set()).add(match["target"])
    return found


def includes(
    path: str, tracked: set[str], test_headers: dict[str, list[str]]
) -> set[str]:
    """Returns the tracked files a C++ file includes with quotes.

    A name is looked up relative to the including file, then in include/.
    A test may also name a header of a test-support library that it links,
    without its directory. The directory is not known here. So in a file under
    tests/, a name that neither lookup finds stands for every file of tests/
    with that name.

    Args:
        path: The including file, relative to the repository root.
        tracked: The tracked files.
        test_headers: The tracked files under tests/, by file name.

    Returns:
        The included project files, relative to the repository root.
    """
    text = sources.read_working_tree(path)
    found = set()
    for name in QUOTED_INCLUDE.findall(text):
        for candidate in (
            posixpath.normpath(posixpath.join(posixpath.dirname(path), name)),
            posixpath.join(PUBLIC_INCLUDE_DIR, name),
        ):
            if candidate in tracked:
                found.add(candidate)
                break
        else:
            if path.startswith(TESTS_DIR):
                found.update(test_headers.get(name, ()))
    return found


def included_by(tracked: set[str]) -> dict[str, set[str]]:
    """Returns the C++ files that include each tracked file directly.

    Args:
        tracked: The tracked files.

    Returns:
        For each included file, the files that include it with quotes.
    """
    test_headers: dict[str, list[str]] = {}
    for path in tracked:
        if path.startswith(TESTS_DIR):
            test_headers.setdefault(posixpath.basename(path), []).append(path)
    found: dict[str, set[str]] = {}
    for path in filter(sources.is_cpp, tracked):
        for header in includes(path, tracked, test_headers):
            found.setdefault(header, set()).add(path)
    return found


def including(
    changed: Iterable[str], includers: dict[str, set[str]]
) -> set[str]:
    """Returns the changed files and every C++ file that includes one.

    Args:
        changed: The changed files, relative to the repository root.
        includers: For each file, the files that include it directly
            (included_by).

    Returns:
        The changed files and the C++ files that include them, directly or
        through other headers.
    """
    affected = set(changed)
    pending = list(affected)
    while pending:
        for includer in includers.get(pending.pop(), ()):
            if includer not in affected:
                affected.add(includer)
                pending.append(includer)
    return affected


def affected_files(changed: Iterable[str], tracked: set[str]) -> set[str]:
    """Returns the changed files and every C++ file that includes one.

    Args:
        changed: The changed files, relative to the repository root.
        tracked: The tracked files.

    Returns:
        The changed files and the C++ files that include them, directly or
        through other headers.
    """
    return including(changed, included_by(tracked))


def translation_units(
    changed: Iterable[str], build_dir: pathlib.Path = DEFAULT_BUILD_DIR
) -> list[str]:
    """Returns the translation units a change affects.

    Args:
        changed: The changed files, relative to the repository root.
        build_dir: The build tree holding compile_commands.json.

    Returns:
        The affected sources of the compilation database, relative to the
        repository root.
    """
    changed = list(changed)
    config_dirs = [
        posixpath.dirname(path)
        for path in changed
        if posixpath.basename(path) == TIDY_CONFIG
    ]
    affected = affected_files(changed, set(sources.tracked()))
    return [
        path
        for path in database_sources(build_dir)
        if path in affected
        or any(
            not directory or path.startswith(directory + "/")
            for directory in config_dirs
        )
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Prints the translation units the given files affect, one per line.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status, 0.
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
        "paths",
        nargs="*",
        metavar="PATH",
        help="changed file relative to the repository root",
    )
    args = parser.parse_args(argv)
    for path in translation_units(args.paths, args.build_dir):
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
