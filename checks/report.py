# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Uniform error reporting for the hooks and CI, as prose and as records.

A check has two kinds of readers. A person at a terminal wants sentences. A
program, such as the one that writes CI's table of failures
(forge/lint_summary.py), wants fields that it can pick out. This module serves
both from one value, a Failure, so that neither has to be read back from the
other.

A failure is one problem that a check found. It holds the file and the line it
is on, when it has them, the rule that found it, and a message.

1. A check calls ``fail`` with the failures it found. ``fail`` prints them to
   stderr as prose, and records them in a list of this process. The same
   function gives the exit status of the check: 1 when there is a failure, 0
   when there is none.
2. On request (``--json FILE``), ``json_records`` writes the recorded failures
   as JSON when the check ends.

The JSON is an array of records, one per failure, empty when nothing failed.
For example, a source file with no license header gives:

  {
    "file": "src/base/core/build.cc",
    "line": 1,
    "rule": "spdx",
    "message": "no 'SPDX-License-Identifier: Apache-2.0' comment in ..."
  }

A record has four fields:

- ``file``: the path from the repository root, or null when the failure is
  about no file (a branch name, a commit message, a tool that did not run);
- ``line``: the line, from 1, or null when there is none;
- ``rule``: the validator's or the check's own name, such as ``spdx``,
  ``nolint``, ``bugprone-unused-return-value`` or
  ``custom-umbra-bool-parameter``;
- ``message``: what is wrong.
"""

import argparse
from collections.abc import Iterable, Iterator
import contextlib
import dataclasses
import json
import os
import pathlib
import sys

# The FILE of --json that names standard output.
STDOUT = "-"


@dataclasses.dataclass(frozen=True)
class Failure:
    """One problem that a check found.

    Attributes:
        rule: The name of the validator or check that found it.
        message: What is wrong.
        file: The file, relative to the repository root; None when the
            failure is about no file.
        line: The line in the file, from 1; None when there is none.
        column: The column in the line, from 1, which the prose shows and
            the record leaves out; None when there is none.
        tagged: Whether the prose ends with the rule in brackets:
            ``message [rule]``.
    """

    rule: str
    message: str
    file: str | None = None
    line: int | None = None
    column: int | None = None
    tagged: bool = False

    def __str__(self) -> str:
        """Returns the prose: ``file:line:column: message``, as much of the
        location as there is."""
        location = ":".join(
            str(part)
            for part in (self.file, self.line, self.column)
            if part is not None
        )
        text = f"{location}: {self.message}" if location else self.message
        return f"{text} [{self.rule}]" if self.tagged else text

    def record(self) -> dict[str, str | int | None]:
        """Returns the JSON record of the failure."""
        return {
            "file": self.file,
            "line": self.line,
            "rule": self.rule,
            "message": self.message,
        }


# Every failure recorded in this process, in order.
_recorded: list[Failure] = []


def messages(rule: str, texts: Iterable[str]) -> list[Failure]:
    """Returns failures about no file, one per message.

    Args:
        rule: The name of the validator or check that found them.
        texts: The messages.
    """
    return [Failure(rule, text) for text in texts]


def record(failures: Iterable[Failure]) -> None:
    """Records failures without printing them: those a tool printed itself.

    Args:
        failures: The failures, as found in the tool's output.
    """
    _recorded.extend(failures)


def recorded() -> list[Failure]:
    """Returns the failures recorded so far in this process."""
    return list(_recorded)


def _print(subject: str, failures: Iterable[Failure]) -> None:
    """Prints the prose of failures about a subject to stderr."""
    print(f"error: {subject}", file=sys.stderr)
    for failure in failures:
        print(f"  - {failure}", file=sys.stderr)
    print("See CONTRIBUTING.md for the project conventions.", file=sys.stderr)


def fail(subject: str, failures: Iterable[Failure]) -> int:
    """Prints the failures about a subject to stderr and records them.

    Callers can write ``return report.fail(...)`` from a ``main`` function.

    Args:
        subject: What was validated, for example ``"invalid branch name"``.
        failures: The failures; may be empty.

    Returns:
        The process exit status: 0 when there are no failures, 1 otherwise.
    """
    found = list(failures)
    if not found:
        return 0
    record(found)
    _print(subject, found)
    return 1


def warn(subject: str, warnings: Iterable[Failure]) -> None:
    """Prints problems about a subject to stderr that fail nothing.

    A warning is neither recorded nor written as JSON. It is for a person,
    about a rule that does not fail the build.

    Args:
        subject: What was validated, for example ``"unit rules matched"``.
        warnings: The problems; may be empty.
    """
    found = list(warnings)
    if not found:
        return
    print(f"warning: {subject}", file=sys.stderr)
    for warning in found:
        print(f"  - {warning}", file=sys.stderr)


def exit_status(
    subject: str,
    command: str,
    status: int,
    rule: str | None = None,
    findings: Iterable[Failure] = (),
) -> int:
    """Reports a tool that exited with a non-zero status.

    The tool printed its own findings, and this function records them as
    they are. It prints the exit status. It records the exit status only
    when the tool's output gave no finding, so a failed run always records
    something.

    Args:
        subject: What failed, for example ``"clang-tidy found problems"``.
        command: The command, as shown to the user, for example ``"pylint"``.
        status: The tool's exit status.
        rule: The rule of the exit status's failure; the command when None.
        findings: The failures read from the tool's output.

    Returns:
        The process exit status: 0 when the tool succeeded, 1 otherwise.
    """
    if not status:
        return 0
    found = list(findings)
    exited = Failure(rule or command, f"{command} exited with status {status}")
    record(found or [exited])
    _print(subject, [exited])
    return 1


def add_json_argument(parser: argparse.ArgumentParser) -> None:
    """Adds the --json FILE option to a command-line parser."""
    parser.add_argument(
        "--json",
        metavar="FILE",
        help="also write the failures as JSON records to FILE (- for"
        " stdout)",
    )


def write_json(failures: Iterable[Failure], path: str) -> None:
    """Writes failures as a JSON array of records.

    Args:
        failures: The failures.
        path: The file, created with its directories; STDOUT for standard
            output.
    """
    text = json.dumps([f.record() for f in failures], indent=2) + "\n"
    if path == STDOUT:
        sys.stdout.write(text)
        sys.stdout.flush()
        return
    file = pathlib.Path(path)
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(text, encoding="utf-8")


@contextlib.contextmanager
def json_records(path: str | None) -> Iterator[None]:
    """Writes the failures recorded inside the block as JSON records.

    The records may go to standard output, for a program to read. Any other
    line there would spoil them. So everything else that is printed to
    standard output inside the block goes to stderr instead, from this process
    or from the tools it runs.

    Args:
        path: The file to write the records to, STDOUT for standard output,
            or None to write nothing.
    """
    if path is None:
        yield
        return
    start = len(_recorded)
    if path != STDOUT:
        yield
    else:
        sys.stdout.flush()
        saved = os.dup(1)
        os.dup2(2, 1)
        try:
            yield
        finally:
            sys.stdout.flush()
            os.dup2(saved, 1)
            os.close(saved)
    write_json(_recorded[start:], path)
