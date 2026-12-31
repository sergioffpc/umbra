# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Formats and validates the one file an agent just edited.

A coding agent, such as Claude Code, changes many files before it commits. The
pre-commit hook would tell it of a mistake only then. This module tells it
right after the edit, while the agent still works on that file.

How it is called. Claude Code runs a program of the project's choice after
each edit, a hook: the ``PostToolUse`` hook of ``.claude/settings.json``. It
describes the edit as JSON on the hook's standard input, and reads an answer
in JSON from its standard output.

For the file just written, the module:

1. Formats the file in place, as ``python3 -m forge format`` does:
   clang-format for C++, isort and pyink for Python. If that changed the file,
   the answer says so, since the agent must read the file again. If a
   formatter is not on PATH, the file stays as it is, and the agent hears of
   it once in a session.
2. Runs the shared file validators on the file: those of ``conventions`` and
   the description block of ``file_description``. Their messages reach the
   agent unchanged, as the reason the hook objects to the edit. The
   validators rewrite nothing.

Some files pass untouched:

- a file the validators and formatters do not cover;
- a file outside this checkout;
- a file in a submodule, the checkout of a dependency's own repository;
- a file git ignores.

A file of another checkout of umbra, such as a git worktree, goes to that
checkout's own copy of this module. That tree's code and configuration then
check it. The hook builds nothing and runs no static analysis, so it answers
within about a second. ``python3 -m forge lint --since`` runs clang-tidy.

The answer. When a validator fails, its ``decision`` is ``block``, with the
validators' messages as its ``reason``. The formatting notes are its
``additionalContext``. With nothing to say, the module prints nothing. The
exit status is 0 whenever the input is the JSON of an edit.

Usage (run by Claude Code): python3 -m checks.edited_file < EVENT_JSON
"""

import contextlib
import io
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

from checks import conventions
from checks import file_description
from checks import formatting
from checks import git
from checks import report
from checks import sources

# This module's path inside a checkout. A checkout that holds it is a
# checkout of umbra that can check its own files.
MODULE = pathlib.PurePosixPath("checks/edited_file.py")


def toplevel(directory: pathlib.Path) -> pathlib.Path | None:
    """Returns the top level of the working tree that holds a directory.

    Args:
        directory: An existing directory.

    Returns:
        The absolute top level, or None outside a git working tree.
    """
    result = subprocess.run(
        ["git", "-C", str(directory), "rev-parse", "--show-toplevel"],
        capture_output=True,
        text=True,
        check=False,
    )
    top = result.stdout.strip()
    return (
        pathlib.Path(top).resolve() if result.returncode == 0 and top else None
    )


def is_ignored(path: str) -> bool:
    """Returns whether git ignores a file of this checkout, such as a build."""
    return not git.call(["git", "check-ignore", "--quiet", path]).returncode


def first_mention(session: str, tools: list[str]) -> list[str]:
    """Returns the missing tools a session has not heard of, and marks them.

    An empty marker file in the temporary directory records each mention,
    one file per session and tool. Where the marker cannot be written, the
    hook mentions the tool at every edit rather than never.

    Args:
        session: The Claude Code session id.
        tools: The missing tools.

    Returns:
        The tools to mention now.
    """
    session = re.sub(r"[^A-Za-z0-9-]", "_", session) or "unknown"
    new = []
    for tool in tools:
        marker = pathlib.Path(tempfile.gettempdir()) / (
            f"umbra-edited-file-{session}-{tool}"
        )
        try:
            marker.touch(exist_ok=False)
        except FileExistsError:
            continue
        except OSError:
            pass
        new.append(tool)
    return new


def format_file(path: str, session: str) -> list[str]:
    """Formats a file in place when its formatters are on PATH.

    Args:
        path: The file, relative to the repository root.
        session: The Claude Code session id.

    Returns:
        The notes for the agent: the file changed, a formatter failed, or a
        formatter is missing (once in a session); empty otherwise.
    """
    tools = formatting.formatters(path)
    if not tools:
        return []
    missing = [tool for tool in tools if shutil.which(tool) is None]
    if missing:
        unmentioned = ", ".join(first_mention(session, missing))
        if not unmentioned:
            return []
        return [
            f"not found on PATH: {unmentioned}; files of this kind are"
            " left unformatted in this session (python3 -m forge format, in"
            " the devcontainer, formats them)"
        ]
    names = " and ".join(tools)
    file = git.REPO_ROOT / path
    before = file.read_bytes()
    if formatting.format_files([path], quiet=True):
        return [
            f"{path}: {names} failed; python3 -m forge format {path} shows"
            " why"
        ]
    if file.read_bytes() == before:
        return []
    return [
        f"{path} was formatted in place by {names}: read it again before"
        " editing it"
    ]


def validate_file(path: str) -> str:
    """Runs the shared file validators on a file.

    Args:
        path: The file, relative to the repository root.

    Returns:
        The validators' messages, as they print them; empty when the file is
        valid.
    """
    messages = io.StringIO()
    with contextlib.redirect_stderr(messages):
        conventions.run([path], sources.read_working_tree)
        report.fail(
            "missing file description",
            sources.validate_files(
                [path], file_description.applies_to, file_description.validate
            ),
        )
    return messages.getvalue()


def answer(reason: str, notes: list[str]) -> dict[str, object]:
    """Returns the hook's answer to Claude Code.

    Args:
        reason: The validators' messages; empty when the file is valid.
        notes: The formatting notes for the agent.

    Returns:
        The JSON object of the answer; empty when there is nothing to say.
    """
    result: dict[str, object] = {}
    if reason:
        result["decision"] = "block"
        result["reason"] = reason
    if notes:
        result["hookSpecificOutput"] = {
            "hookEventName": "PostToolUse",
            "additionalContext": "\n".join(notes),
        }
    return result


def main() -> int:
    """Formats and validates the file of the edit described on stdin.

    Returns:
        The process exit status: 0 once the event was read, 1 when it is not
        the JSON of an edit.
    """
    payload = sys.stdin.read()
    try:
        event = json.loads(payload)
        file_path = event.get("tool_input", {}).get("file_path")
    except (json.JSONDecodeError, AttributeError) as error:
        print(f"error: not a Claude Code hook event: {error}", file=sys.stderr)
        return 1
    if not isinstance(file_path, str) or not pathlib.Path(file_path).is_file():
        return 0
    file = pathlib.Path(file_path).resolve()
    top = toplevel(file.parent)
    if top is None:
        return 0
    if top != git.REPO_ROOT:
        if not (top / MODULE).is_file():
            return 0
        return subprocess.run(
            [sys.executable, "-B", "-m", "checks.edited_file"],
            cwd=top,
            input=payload,
            text=True,
            check=False,
        ).returncode
    path = file.relative_to(top).as_posix()
    if is_ignored(path):
        return 0
    notes = format_file(path, str(event.get("session_id", "")))
    result = answer(validate_file(path), notes)
    if result:
        print(json.dumps(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
