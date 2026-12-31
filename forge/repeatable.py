# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether two installed trees of umbra are the same, bit for bit.

The problem. A user gets umbra already compiled. How does anyone know that it
comes from the published sources, with nothing added? They can build it
again, and compare. That works only when the same sources always give the
same bytes. Such a build is repeatable. Small things break it: a date that
the compiler writes into a file, the path of the directory it builds in, or a
list whose order changes between runs.

The solution. ``audit --repeatable`` builds the release preset twice, each
time in a new build tree at its own path, and installs each. This check then
compares the two installed trees:

  sources ──▶ build 1, in one directory ──▶ tree 1 ──┐
     │                                               ├──▶ the same?
     └──────▶ build 2, in another one ────▶ tree 2 ──┘

They must hold the same paths, and every path must be the same in both:

- a file has the same bytes and the same mode, its permissions;
- a directory has the same mode;
- a symbolic link names the same target.

A difference means that something other than umbra's sources and the pinned
deps image went into the build.

The check prints every path that differs, with the SHA-256 of each copy of a
file: a code of 64 digits that differs when the bytes do. The trees stay in
place to be compared further, for one with ``diffoscope`` or ``cmp -l``.

Usage: python3 -m forge audit --repeatable
"""

import argparse
from collections.abc import Iterator, Sequence
import hashlib
import os
import pathlib
import stat
import sys

from checks import git
from forge import github


def paths(root: pathlib.Path) -> Iterator[pathlib.Path]:
    """Yields every path under a tree, relative to it, without following
    links."""
    for directory, names, files in os.walk(root):
        base = pathlib.Path(directory)
        for name in (*names, *files):
            yield (base / name).relative_to(root)


def digest(path: pathlib.Path) -> str:
    """Returns the SHA-256 of a file's bytes, in hexadecimal."""
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def identity(path: pathlib.Path) -> str:
    """Returns what a path is, for the comparison of two trees.

    A symbolic link is its target, a directory its mode, and a file its mode
    and the SHA-256 of its bytes.
    """
    status = path.lstat()
    mode = stat.filemode(status.st_mode)
    if stat.S_ISLNK(status.st_mode):
        return f"link to {os.readlink(path)}"
    if stat.S_ISDIR(status.st_mode):
        return mode
    return f"{mode} {digest(path)}"


def differences(first: pathlib.Path, second: pathlib.Path) -> list[str]:
    """Returns a line for each path that differs between two trees.

    Args:
        first: The root of the first tree.
        second: The root of the second tree.

    Returns:
        The lines, in the order of the paths: a path in one tree only, or a
        path whose identity differs, with both identities.
    """
    first_paths = set(paths(first))
    second_paths = set(paths(second))
    lines = []
    for path in sorted(first_paths | second_paths):
        if path not in second_paths:
            lines.append(f"{path}: only in {first}")
        elif path not in first_paths:
            lines.append(f"{path}: only in {second}")
        else:
            first_identity = identity(first / path)
            second_identity = identity(second / path)
            if first_identity != second_identity:
                lines.append(f"{path}: {first_identity} != {second_identity}")
    return lines


def main(argv: Sequence[str] | None = None) -> int:
    """Compares the two installed trees given on the command line.

    Args:
        argv: The arguments without the program name: the two trees,
            relative to the repository root.

    Returns:
        The process exit status: 0 when the trees are the same, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("first", metavar="FIRST", help="the first tree")
    parser.add_argument("second", metavar="SECOND", help="the second tree")
    args = parser.parse_args(argv)
    first = git.REPO_ROOT / args.first
    second = git.REPO_ROOT / args.second
    for tree in (first, second):
        if not tree.is_dir():
            github.error(f"{tree} is no installed tree")
            return 1
    lines = differences(first, second)
    for line in lines:
        print(line)
    # The error goes to standard error: the lines come first.
    sys.stdout.flush()
    if lines:
        github.error(
            f"{len(lines)} paths differ between {args.first} and"
            f" {args.second}: the build is not repeatable"
        )
        return 1
    count = sum(1 for _ in paths(first))
    print(f"{args.first} and {args.second} are the same: {count} paths.")
    return 0
