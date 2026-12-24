# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Writes the failed tests of a JUnit report to the job's summary.

Tests that fail in CI leave their messages deep in the job's log. This
command shows them on the run's page instead, as a table.

It reads the report that ``forge check --junit FILE`` has ctest, the test
runner, write. JUnit is the name of its format: XML, with one test case per
test. The command writes a Markdown table of the tests that failed. Each row
holds these cells:

- the test;
- how it failed: ctest's message, such as Failed or Timeout;
- the file and line of its first failure.

The file and line come from the test's output, where GoogleTest, the library
that the tests are written with, prints ``file:line: Failure``. Under GitHub
Actions, the table goes to the job's summary, the page of Markdown that
GitHub shows for a job (forge/github.py). Elsewhere, it is printed.

When the report is missing, the summary says so, and the command passes. The
build then failed before the tests ran, and the check step has failed
already.

Usage: python3 -m forge check --summary FILE
"""

import argparse
from collections.abc import Sequence
import dataclasses
import pathlib
import re
import xml.etree.ElementTree as ElementTree

from checks import sources
from forge import github

TITLE = "Failed tests"
# Where a test failed, as GoogleTest prints it. A sanitizer's or a
# compiler's ``file:line:column: error`` also matches.
FAILURE = re.compile(
    r"^(?P<file>[^\s:][^:\n]*):(?P<line>\d+):(?:\d+:)? ?"
    r"(?:Failure|error)\b",
    re.MULTILINE,
)


@dataclasses.dataclass(frozen=True)
class FailedTest:
    """A test that failed.

    Attributes:
        name: The test's name, as ctest knows it.
        how: How the test failed, as ctest says: Failed, Timeout, a
            signal...
        where: ``file:line`` of its first failure, relative to the
            repository root. Empty when its output names none.
    """

    name: str
    how: str
    where: str


def first_failure(output: str) -> str:
    """Returns ``file:line`` of the first failure in a test's output.

    The file is relative to the repository root. The result is empty when
    there is no failure.
    """
    match = FAILURE.search(output)
    if match is None:
        return ""
    file = sources.repository_path(match.group("file"))
    line = match.group("line")
    return f"{file}:{line}"


def failed_tests(root: ElementTree.Element) -> list[FailedTest]:
    """Returns the failed tests of a JUnit report."""
    failed = []
    for case in root.iter("testcase"):
        failure = case.find("failure")
        if failure is None:
            failure = case.find("error")
        if failure is None:
            continue
        output = case.findtext("system-out") or ""
        failed.append(
            FailedTest(
                case.get("name", ""),
                failure.get("message", "") or "Failed",
                first_failure(output),
            )
        )
    return failed


def table(failed: Sequence[FailedTest], total: int) -> str:
    """Returns the Markdown summary of the failed tests of a run."""
    heading = f"### {TITLE}: {len(failed)} of {total}"
    if not failed:
        return f"{heading}\n"
    lines = [heading, "", "| Test | How | Where |", "| --- | --- | --- |"]
    for test in failed:
        where = f"`{github.table_cell(test.where)}`" if test.where else ""
        lines.append(
            f"| `{github.table_cell(test.name)}` |"
            f" {github.table_cell(test.how)} | {where} |"
        )
    return "\n".join(lines) + "\n"


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the failed tests of the JUnit report given on the command line.

    Args:
        argv: The arguments without the program name: the report's file.

    Returns:
        The process exit status: 0, or 1 when the report cannot be read.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("file", type=pathlib.Path, help="the JUnit report")
    args = parser.parse_args(argv)
    if not args.file.is_file():
        github.write_summary(
            f"### {TITLE}\n\nNo test report: {args.file} was not written,"
            " the build failed before the tests ran.\n"
        )
        return 0
    try:
        root = ElementTree.parse(args.file).getroot()
    except ElementTree.ParseError as error:
        github.error(f"{args.file} is not a JUnit report: {error}")
        return 1
    total = sum(1 for _ in root.iter("testcase"))
    github.write_summary(table(failed_tests(root), total))
    return 0
