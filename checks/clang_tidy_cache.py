#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs clang-tidy through ctcache, which skips results it has cached.

clang-tidy looks for mistakes in C++, and takes long. ctcache is a program
that remembers which translation units clang-tidy found nothing in. It
computes a digest of each one's preprocessed source, and skips clang-tidy when
it has seen that digest in a clean run. ``checks.lint`` lists all that the
digest covers.

The problem. ctcache asks the preprocessor for its plain output, where every
``#define`` and ``#include`` line has been carried out and is gone. Suppose a
change only adds an unused macro. The plain output is the same as before, so
ctcache skips clang-tidy. But clang-tidy checks the names of macros, and
whether each include is needed. It would miss the mistake.

The solution. This script makes ctcache ask for output that keeps those lines
(``-dD -dI``), and then runs ctcache. Any change to a macro or an include then
changes the digest.

run-clang-tidy, which runs clang-tidy on many files at once, takes this script
as its clang-tidy (``-clang-tidy-binary``), and passes it clang-tidy's own
arguments. The environment chooses the cache:

- ``CTCACHE_CLIENT`` is ctcache's clang_tidy_cache.py;
- ``CTCACHE_CLANG_TIDY`` is the clang-tidy it runs;
- ctcache reads its own variables, such as ``CTCACHE_DIR``.

``checks.lint`` sets them.

Usage: clang_tidy_cache.py CLANG_TIDY_ARGUMENT...
"""

import importlib.util
import os
import sys

# The flags that make the preprocessed output keep the #define and #include
# directives.
KEEP_DIRECTIVES = ("-dD", "-dI")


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


def main() -> int:
    """Runs clang-tidy, with this script's arguments, through ctcache.

    Returns:
        clang-tidy's exit status, or 0 when ctcache skips clang-tidy.
    """
    ctcache = load_ctcache(os.environ["CTCACHE_CLIENT"])
    keep_directives(ctcache)
    sys.argv = [
        sys.argv[0],
        os.environ.get("CTCACHE_CLANG_TIDY", "clang-tidy"),
        *sys.argv[1:],
    ]
    return ctcache.main()


if __name__ == "__main__":
    sys.exit(main())
