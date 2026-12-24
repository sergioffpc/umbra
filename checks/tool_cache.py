# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Where the C++ linters keep their caches, a directory per binary.

A linter's cache holds what the linter found, so that it need not read the
same file twice. Another version of the linter may find other things. So each
version, that is, each binary, has a cache of its own:

  $XDG_CACHE_HOME/umbra/          ~/.cache/umbra/ by default
  ├── clang-tidy/
  │   └── 13fc4f478d947969/       the digest of the clang-tidy binary
  └── clang-query/
      └── 5308b78bcd57636e/       the digest of the clang-query binary

A digest is a short code computed from the bytes of a file, which changes when
any of them does (forge/layer_image.py). When an update of the image brings
another binary, its digest names a new directory, which starts empty.
Preparing that directory removes those of the tool's other binaries, which
nothing reads.

The caches lie outside the repository, so every worktree of a machine shares
them.

clang-tidy (``checks.lint``) and the clang-query rules
(``checks.clang_query_cache``) keep their caches here.
"""

import hashlib
import os
import pathlib
import shutil


def root(tool: str) -> pathlib.Path:
    """Returns the directory that holds a tool's caches."""
    base = os.environ.get("XDG_CACHE_HOME") or str(
        pathlib.Path.home() / ".cache"
    )
    return pathlib.Path(base) / "umbra" / tool


def binary_digest(path: pathlib.Path) -> str:
    """Returns a digest of the contents of a file.

    It is the first 16 hexadecimal digits of their SHA-256.
    """
    digest = hashlib.sha256()
    with path.open("rb") as binary:
        for chunk in iter(lambda: binary.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()[:16]


def prepare(tool: str, binary: pathlib.Path) -> pathlib.Path:
    """Creates the cache directory of a tool's binary.

    Removes the directories of the tool's other binaries.

    Args:
        tool: The tool's name, which names its caches' directory.
        binary: The tool's binary, resolved.

    Returns:
        The cache directory of that binary.
    """
    tool_root = root(tool)
    directory = tool_root / binary_digest(binary)
    if tool_root.is_dir():
        for other in tool_root.iterdir():
            if other != directory and other.is_dir():
                shutil.rmtree(other, ignore_errors=True)
    directory.mkdir(parents=True, exist_ok=True)
    return directory
