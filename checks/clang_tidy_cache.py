#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs clang-tidy with umbra's rules, through ctcache when the image has it.

clang-tidy looks for mistakes in C++, and takes long. run-clang-tidy, which
runs clang-tidy on many files at once, takes this script as its clang-tidy
(``-clang-tidy-binary``), and passes it clang-tidy's own arguments. The script
adds one: ``--experimental-custom-checks``. Without it, clang-tidy leaves out
umbra's own rules, the custom checks of ``.clang-tidy``, and
run-clang-tidy has no option to pass it.

ctcache is a program that remembers what clang-tidy found in each translation
unit. It computes a digest of the unit's preprocessed source, and skips
clang-tidy when it has seen that digest before. ``checks.lint`` lists all
that the digest covers. This script runs clang-tidy through ctcache when the
environment names ctcache's client, and runs clang-tidy alone otherwise. It
changes ctcache in two ways.

The directives. ctcache asks the preprocessor for its plain output, where
every ``#define`` and ``#include`` line has been carried out and is gone.
Suppose a change only adds an unused macro. The plain output is the same as
before, so ctcache would skip clang-tidy. But clang-tidy checks the names of
macros, and whether each include is needed. It would miss the mistake. So
this script makes ctcache ask for output that keeps those lines (``-dD
-dI``). Any change to a macro or an include then changes the digest.

The output. ``checks.lint`` makes ctcache keep what clang-tidy printed,
warnings included, and print it again on the next hit. So this script checks
what ctcache keeps and gives back:

- The output names files by their absolute paths, in the tree that ran
  clang-tidy. Every worktree of a machine shares the cache. So the output is
  stored with the tree's root replaced by a placeholder, and the root of the
  tree that reads it is put back.
- Only a run that clang-tidy finished is stored, so that a crash is never
  given back as a result.
- ctcache writes an entry in place. A lint stopped while it writes would
  leave a part of the output, which every later hit would give back as the
  whole. So each entry ends with a mark, and one without it is a miss.

The environment chooses the cache:

- ``CTCACHE_CLIENT`` is ctcache's clang_tidy_cache.py, or unset to run
  clang-tidy alone;
- ``CTCACHE_CLANG_TIDY`` is the clang-tidy to run, ``clang-tidy`` when unset;
- ctcache reads its own variables, such as ``CTCACHE_DIR``.

``checks.lint`` sets them.

Usage: clang_tidy_cache.py CLANG_TIDY_ARGUMENT...
"""

import importlib.util
import os
import pathlib
import subprocess
import sys

# The flag that makes clang-tidy run the custom checks of its configuration.
CUSTOM_CHECKS = "--experimental-custom-checks"
# The flags that make the preprocessed output keep the #define and #include
# directives.
KEEP_DIRECTIVES = ("-dD", "-dI")
# The root of this tree, with the slash that follows it in a path.
TREE_ROOT = f"{pathlib.Path(__file__).resolve().parent.parent}/".encode()
# What stands for the root of the tree in the output that the cache keeps.
PLACEHOLDER = b"<umbra-tree>/"
# The exit statuses of a run of clang-tidy that finished: 0 when it found
# nothing that fails, 1 when it did. ctcache keeps an entry's status in its
# first byte.
FINISHED = (b"\x00", b"\x01")
# What ends an entry that ctcache wrote whole. ctcache writes an entry in
# place, so a lint stopped while it writes leaves a part of one.
END = b"<umbra-end>"


def load_ctcache(path: str):
    """Loads ctcache's client module from its file.

    Args:
        path: The path of clang_tidy_cache.py.

    Returns:
        The module.
    """
    spec = importlib.util.spec_from_file_location("clang_tidy_cache", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def keep_directives(ctcache) -> None:
    """Makes ctcache keep the directives in the output it hashes.

    Args:
        ctcache: ctcache's client module.
    """
    options = ctcache.ClangTidyCacheOpts
    # ctcache has no option for its preprocessor flags. This function wraps
    # the method that sets them.
    # pylint: disable=protected-access
    adjust = options._adjust_compiler_args

    def adjust_keeping_directives(self) -> None:
        adjust(self)
        arguments = self._compiler_args
        if "-E" in arguments:
            position = arguments.index("-E") + 1
            arguments[position:position] = KEEP_DIRECTIVES

    options._adjust_compiler_args = adjust_keeping_directives
    # pylint: enable=protected-access


def relocate_output(ctcache) -> None:
    """Makes ctcache keep finished runs whole, wherever the tree lies.

    It stores the output of a finished run with the tree's root replaced by
    PLACEHOLDER, and END after it. It gives an entry back with the root of
    this tree. An entry without END counts as a miss, so that clang-tidy
    runs again: one cut short, and one that ctcache kept without output.

    Args:
        ctcache: ctcache's client module.
    """
    cache = ctcache.ClangTidyCache
    load = cache.get_cache_data
    store = cache.store_in_cache_with_data

    def load_here(self, digest):
        data = load(self, digest)
        if data is None or not data.endswith(END):
            return None
        return data.removesuffix(END).replace(PLACEHOLDER, TREE_ROOT)

    def store_anywhere(self, digest, data: bytes) -> None:
        if data[:1] in FINISHED:
            store(self, digest, data.replace(TREE_ROOT, PLACEHOLDER) + END)

    cache.get_cache_data = load_here
    cache.store_in_cache_with_data = store_anywhere


def main() -> int:
    """Runs clang-tidy, with this script's arguments and the custom checks.

    Returns:
        clang-tidy's exit status, or the one that ctcache kept for a hit.
    """
    arguments = [
        os.environ.get("CTCACHE_CLANG_TIDY", "clang-tidy"),
        CUSTOM_CHECKS,
        *sys.argv[1:],
    ]
    client = os.environ.get("CTCACHE_CLIENT")
    if not client:
        return subprocess.call(arguments)
    ctcache = load_ctcache(client)
    keep_directives(ctcache)
    relocate_output(ctcache)
    sys.argv = [sys.argv[0], *arguments]
    return ctcache.main()


if __name__ == "__main__":
    sys.exit(main())
