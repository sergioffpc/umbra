# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Where the C++ linters keep their caches, a directory per binary.

A linter's cache lives under ``$XDG_CACHE_HOME/umbra/<tool>`` (``~/.cache``
by default). Every worktree of a machine shares it. Each binary of the tool
has its own directory, named by a digest of the binary. So another binary,
as after an image update, starts from an empty cache. Preparing a binary's
directory removes the directories of the tool's other binaries.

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
    """Returns a short digest of the contents of a file."""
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
