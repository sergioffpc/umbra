# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Writes the failures of a lint, from its JSON records, to the job's summary.

A lint that fails in CI leaves its messages deep in the job's log. This
command shows them on the run's page instead, as a table.

It reads the records that ``forge lint --json FILE`` writes, one per failure
(see ``checks.report``). It writes a Markdown table of them. Each row holds
the file and line of a failure, the rule that it breaks and the message.
Under GitHub Actions, the table goes to the job's summary, the page of
Markdown that GitHub shows for a job (forge/github.py). Elsewhere, it is
printed.

When the file is missing, the summary says so, and the command passes. The
summary only informs, and the lint step has failed already.

Usage: python3 -m forge lint --summary FILE
"""

import argparse
from collections.abc import Mapping, Sequence
import html
import json
import pathlib
from typing import Any

from forge import github

TITLE = "Lint failures"


def location(record: Mapping[str, Any]) -> str:
    """Returns where a failure is, ``file:line``, as far as it is known."""
    parts = [record.get("file"), record.get("line")]
    return ":".join(str(part) for part in parts if part is not None)


def table(records: Sequence[Mapping[str, Any]]) -> str:
    """Returns the Markdown summary of the failures of the records."""
    if not records:
        return f"### {TITLE}\n\nNone.\n"
    lines = [
        f"### {TITLE}",
        "",
        "| Where | Rule | Message |",
        "| --- | --- | --- |",
    ]
    for record in records:
        where = location(record)
        rule = github.table_cell(str(record.get("rule", "")))
        cells = (
            f"`{github.table_cell(where)}`" if where else "",
            f"`{rule}`",
            html.escape(
                github.table_cell(str(record.get("message", ""))), quote=False
            ),
        )
        lines.append("| " + " | ".join(cells) + " |")
    return "\n".join(lines) + "\n"


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the failures of the JSON records given on the command line.

    Args:
        argv: The arguments without the program name: the records' file.

    Returns:
        The process exit status: 0, or 1 when the file is not a JSON array.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("file", type=pathlib.Path, help="the JSON records")
    args = parser.parse_args(argv)
    if not args.file.is_file():
        github.write_summary(
            f"### {TITLE}\n\nNo records: {args.file} was not written.\n"
        )
        return 0
    records = json.loads(args.file.read_text(encoding="utf-8"))
    if not isinstance(records, list):
        github.error(f"{args.file} does not hold a JSON array of records")
        return 1
    github.write_summary(table(records))
    return 0
