# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The cache of the clang-query rules' matches, by translation unit.

clang-query parses a translation unit whole before its rules match. The
cache keeps the matches of a unit, and gives them back while the unit's key
is unchanged. The key is a digest of:

- the unit's preprocessed source, with its line markers, so that a match's
  line stays right;
- the unit's compile command;
- every rule file of ``checks/queries/``.

The clang-query binary picks the cache's directory (``checks.tool_cache``),
under ``$XDG_CACHE_HOME/umbra/clang-query``.

Preprocessing drops the comments. A NOLINT is a comment, so it is not in
the key. The cache keeps clang-query's matches before any filtering, and
``checks.clang_query`` filters them on every lint: its exemptions, its
NOLINTs and its replaced rules. A NOLINT thus takes effect at the next lint,
without a miss.

The key and the matches hold paths relative to the tree's root, so every
worktree of a machine shares the cache. A unit whose compile command is
unknown, or whose preprocessing fails, runs without the cache. A run that
clang-query fails is not kept.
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


def preprocessing(arguments: Sequence[str]) -> list[str]:
    """Returns a compile command that preprocesses to standard output."""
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


def rules_digest(rule_files: Sequence[pathlib.Path]) -> bytes:
    """Returns a digest of the rule files' names and contents."""
    digest = hashlib.sha256()
    for path in rule_files:
        digest.update(path.name.encode() + b"\0" + path.read_bytes() + b"\0")
    return digest.digest()


class QueryCache:
    """The matches of the translation units, kept by their key."""

    def __init__(
        self,
        directory: pathlib.Path,
        rules: bytes,
        commands: dict[str, Command],
    ):
        """Opens the cache.

        Args:
            directory: The cache directory of the clang-query binary.
            rules: The digest of the rule files.
            commands: Each translation unit's compile command.
        """
        self.directory = directory
        self.rules = rules
        self.commands = commands
        self.root = f"{git.PACKAGE_ROOT}/"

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
            preprocessing(command.arguments),
            cwd=command.directory,
            capture_output=True,
            check=False,
        )
        if preprocessed.returncode:
            return None
        root = self.root.encode()
        digest = hashlib.sha256(self.rules)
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

        The file is written whole, then renamed into place. So a lint that
        runs at once never reads half of it.
        """
        path = self.path(key)
        path.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(
            "w", encoding="utf-8", dir=path.parent, delete=False
        ) as written:
            written.write(matches.replace(self.root, ROOT_MARK))
        os.replace(written.name, path)


def open_cache(
    build_dir: pathlib.Path, rule_files: Sequence[pathlib.Path]
) -> QueryCache | None:
    """Opens the cache of the clang-query on PATH.

    Args:
        build_dir: The build tree holding compile_commands.json.
        rule_files: The rule files clang-query runs.

    Returns:
        The cache, or None when PATH has no clang-query or the build tree
        no compilation database. clang-query then runs uncached.
    """
    found = shutil.which("clang-query")
    commands = compile_commands(build_dir)
    if found is None or not commands:
        return None
    directory = tool_cache.prepare("clang-query", pathlib.Path(found).resolve())
    return QueryCache(directory, rules_digest(rule_files), commands)
