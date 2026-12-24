# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The cache of the clang-query rules' matches, by translation unit.

clang-query parses a translation unit whole before its rules match
(``checks.clang_query``), which is slow. Most translation units are the same
from one lint to the next, and so are their matches. This cache keeps the
matches of each one in a file, and gives them back as long as nothing that
they depend on has changed.

The key. To know whether anything changed, the cache computes a key: a digest
of everything the matches depend on. A digest is a short code computed from
bytes, which changes when any of them does (forge/layer_image.py). The key
covers:

- the unit's preprocessed source: the source with the text of every header
  put in place of its ``#include``. So a change to a header changes the key.
  The line markers stay in it, which say the file and line each part comes
  from, so that a match's line stays right;
- the unit's compile command;
- every rule file of ``checks/queries/``;
- the pattern that picks the lines of clang-query's output to keep
  (``checks.clang_query.MATCH``).

The matches are kept in a file named by the key. A lookup computes the key,
and looks for that file. If it is there, nothing changed.

The clang-query program itself also decides the matches. It picks the
directory of the cache, under ``$XDG_CACHE_HOME/umbra/clang-query``
(``checks.tool_cache``).

What the key leaves out:

- The comments, since preprocessing drops them. A NOLINT is a comment. So the
  cache keeps every match, suppressed or not, and ``checks.clang_query``
  filters them on every lint, by its exemptions, NOLINTs and replaced rules.
  A new NOLINT thus takes effect at the next lint, and needs no new parse.
- The amount of space within a line, which preprocessing also reduces. An
  edit that changes only that keeps the key, so a kept match may give an old
  column. Its file, line and rule stay right.
- The place of the checked-out tree. The key and the matches hold paths
  relative to its root, so every worktree of a machine shares the cache.

When there is no cache. A unit whose compile command is unknown, or whose
preprocessing fails, has no key. clang-query then runs on it every time. When
clang-query itself fails, its matches are not kept.
"""

from collections.abc import Sequence
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
from typing import NamedTuple

from checks import git
from checks import tool_cache

# The text that stands for the tree's root in the kept matches.
ROOT_MARK = "@UMBRA_ROOT@/"
# The flags of a compile command that name its outputs, with how many
# arguments follow each. Preprocessing drops them, so it writes no file.
OUTPUT_FLAGS = {
    "-c": 0,
    "-MD": 0,
    "-MMD": 0,
    "-o": 1,
    "-MF": 1,
    "-MT": 1,
    "-MQ": 1,
}


class Command(NamedTuple):
    """How the build compiles a translation unit.

    Attributes:
        directory: The directory the compiler runs in.
        arguments: The compiler and its arguments.
    """

    directory: str
    arguments: list[str]


def compile_commands(build_dir: pathlib.Path) -> dict[str, Command]:
    """Returns each translation unit's compile command, by absolute path.

    Empty when the build tree has no compilation database.
    """
    database = build_dir / "compile_commands.json"
    if not database.is_file():
        return {}
    commands = {}
    for entry in json.loads(database.read_text(encoding="utf-8")):
        arguments = entry.get("arguments") or shlex.split(entry["command"])
        path = os.path.normpath(os.path.join(entry["directory"], entry["file"]))
        commands[path] = Command(entry["directory"], arguments)
    return commands


def preprocessing_command(arguments: Sequence[str]) -> list[str]:
    """Returns a compile command that preprocesses to standard output.

    It is the given command without the flags that name its outputs, and with
    ``-E``, which stops the compiler after the preprocessor.

    Args:
        arguments: The compile command.
    """
    kept: list[str] = []
    skipped = 0
    for argument in arguments:
        if skipped:
            skipped -= 1
        elif argument in OUTPUT_FLAGS:
            skipped = OUTPUT_FLAGS[argument]
        else:
            kept.append(argument)
    return [*kept, "-E", "-o", "-"]


def inputs_digest(rule_files: Sequence[pathlib.Path], pattern: str) -> bytes:
    """Returns a digest of the rule files and the pattern of the kept lines.

    Args:
        rule_files: The rule files clang-query runs; their names and
            contents count.
        pattern: The pattern that picks the lines of clang-query's output
            to keep.
    """
    digest = hashlib.sha256(pattern.encode() + b"\0")
    for path in rule_files:
        digest.update(path.name.encode() + b"\0" + path.read_bytes() + b"\0")
    return digest.digest()


class QueryCache:
    """The matches of the translation units, kept by their key."""

    def __init__(
        self,
        directory: pathlib.Path,
        salt: bytes,
        commands: dict[str, Command],
    ):
        """Opens the cache.

        Args:
            directory: The cache directory of the clang-query binary.
            salt: The digest of the rule files and of the pattern of the
                kept lines (inputs_digest), which every key folds in.
            commands: Each translation unit's compile command.
        """
        self.directory = directory
        self.salt = salt
        self.commands = commands
        # The checked-out tree's root, which the translation units and the
        # matched files are relative to.
        self.root = f"{git.REPO_ROOT}/"

    def key(self, translation_unit: str) -> str | None:
        """Returns a translation unit's key.

        Args:
            translation_unit: The source file, relative to the repository
                root.

        Returns:
            The key, or None when the unit's compile command is unknown or
            its preprocessing fails.
        """
        path = os.path.normpath(git.REPO_ROOT / translation_unit)
        command = self.commands.get(path)
        if command is None:
            return None
        preprocessed = subprocess.run(
            preprocessing_command(command.arguments),
            cwd=command.directory,
            capture_output=True,
            check=False,
        )
        if preprocessed.returncode:
            return None
        root = self.root.encode()
        digest = hashlib.sha256(self.salt)
        digest.update(shlex.join(command.arguments).encode().replace(root, b""))
        digest.update(b"\0" + preprocessed.stdout.replace(root, b""))
        return digest.hexdigest()

    def path(self, key: str) -> pathlib.Path:
        """Returns the file that keeps the matches of a key."""
        return self.directory / key[:2] / key

    def load(self, key: str) -> str | None:
        """Returns the matches kept for a key, or None when none are."""
        try:
            kept = self.path(key).read_text(encoding="utf-8")
        except OSError:
            return None
        return kept.replace(ROOT_MARK, self.root)

    def store(self, key: str, matches: str) -> None:
        """Keeps the matches of a key.

        Two lints may run at once. So the matches are first written whole to
        a file of another name, which is then renamed. A rename happens in
        one step, so another lint sees the whole file or none. When the file
        cannot be written, as on a full disk, the matches are not kept and
        the lint goes on.
        """
        path = self.path(key)
        written_name = None
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(
                "w", encoding="utf-8", dir=path.parent, delete=False
            ) as written:
                written_name = written.name
                written.write(matches.replace(self.root, ROOT_MARK))
            os.replace(written_name, path)
        except OSError:
            if written_name is not None:
                pathlib.Path(written_name).unlink(missing_ok=True)


def open_cache(
    build_dir: pathlib.Path,
    rule_files: Sequence[pathlib.Path],
    pattern: str,
) -> QueryCache | None:
    """Opens the cache of the clang-query on PATH.

    Args:
        build_dir: The build tree holding compile_commands.json.
        rule_files: The rule files clang-query runs.
        pattern: The pattern that picks the lines of clang-query's output
            to keep.

    Returns:
        The cache, or None when PATH has no clang-query or the build tree
        no compilation database. clang-query then runs uncached.
    """
    found = shutil.which("clang-query")
    commands = compile_commands(build_dir)
    if found is None or not commands:
        return None
    directory = tool_cache.prepare("clang-query", pathlib.Path(found).resolve())
    return QueryCache(directory, inputs_digest(rule_files, pattern), commands)
