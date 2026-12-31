# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Writes the coverage of each module, from the reports of forge coverage.

Coverage says how much of the code the tests run. The coverage build counts
each line, function and branch that a test reaches. A branch is one way out
of a decision, such as the true side of an if. For example, a module with
200 lines, of which the tests run 150, has 75% of its lines covered. The
code that no test runs is where a fault can hide.

The command reads the summaries that the coverage-report target writes, one
entry per file (cmake/GenerateCoverageReport.cmake):

- build/coverage/report/summary.json;
- gpu-summary.json, when the GPU module is built.

It adds the files of each module together, and writes a Markdown table of the
lines, functions and branches covered in each, with the totals. A file's
module is the deepest directory of src/ with a CMakeLists.txt that holds the
file. A header in include/umbra/ belongs to the module of the matching
directory of src/.

The table informs, and never fails for a percentage. Under GitHub Actions, it
goes to the job's summary, the page of Markdown that GitHub shows for a job
(forge/github.py). Elsewhere, it is printed.

Usage: python3 -m forge coverage --summary
"""

import argparse
from collections.abc import Iterable, Mapping, Sequence
import dataclasses
import json
import os
import pathlib

from checks import git
from forge import github

REPORT_DIR = git.REPO_ROOT / "build" / "coverage" / "report"
# The summaries, each with the title of its table. The GPU module's
# summary is written only when the GPU module is built.
REPORTS = (
    ("summary.json", "Coverage per module"),
    (
        "gpu-summary.json",
        "The GPU module, which runs only on a GPU, reported apart",
    ),
)
# The measures of a table, as llvm-cov names them and as the table shows
# them.
MEASURES = (
    ("lines", "Lines"),
    ("functions", "Functions"),
    ("branches", "Branches"),
)
# The directories of the public headers of the modules in src/.
HEADERS = pathlib.PurePosixPath("include/umbra")
SOURCES = pathlib.PurePosixPath("src")


@dataclasses.dataclass
class Counts:
    """How many of a measure's items a test run reached, of how many."""

    covered: int = 0
    count: int = 0

    def add(self, summary: Mapping[str, int]) -> None:
        """Adds a file's ``covered`` and ``count`` of a measure."""
        self.covered += summary["covered"]
        self.count += summary["count"]

    def cell(self) -> str:
        """Returns the table cell: the percentage and the counts."""
        if not self.count:
            return "-"
        percent = 100 * self.covered / self.count
        return f"{percent:.1f}% ({self.covered}/{self.count})"


def module_of(path: pathlib.PurePosixPath) -> str:
    """Returns the module of a source file, relative to the repository root.

    Args:
        path: The file, such as src/device/cpu/render.cc or
            include/umbra/base/diagnostic/log.h.

    Returns:
        The module: device/cpu and base/diagnostic for the examples. A file
        outside src/ and include/umbra/ gives its directory.
    """
    if path.is_relative_to(HEADERS):
        path = SOURCES / path.relative_to(HEADERS)
    if not path.is_relative_to(SOURCES):
        return str(path.parent)
    module = path.parent
    while (
        module != SOURCES
        and not (git.REPO_ROOT / module / "CMakeLists.txt").is_file()
    ):
        module = module.parent
    return str(module.relative_to(SOURCES))


def module_counts(
    files: Iterable[Mapping],
) -> dict[str, dict[str, Counts]]:
    """Returns each module's counts of each measure, from llvm-cov's files.

    Args:
        files: The ``files`` of an llvm-cov export. Each has a
            ``filename`` and its ``summary``.
    """
    modules: dict[str, dict[str, Counts]] = {}
    for file in files:
        path = pathlib.PurePosixPath(file["filename"])
        if path.is_absolute():
            path = path.relative_to(git.REPO_ROOT)
        counts = modules.setdefault(
            module_of(path), {name: Counts() for name, _ in MEASURES}
        )
        for name, _ in MEASURES:
            counts[name].add(file["summary"][name])
    return modules


def table(title: str, export: Mapping) -> str:
    """Returns the Markdown table of an llvm-cov export, a row per module."""
    data = export["data"][0]
    header = " | ".join(["Module", *(heading for _, heading in MEASURES)])
    lines = [
        f"### {title}",
        "",
        f"| {header} |",
        "| --- " * (len(MEASURES) + 1) + "|",
    ]
    rows = sorted(module_counts(data["files"]).items())
    totals = {name: Counts() for name, _ in MEASURES}
    for name, _ in MEASURES:
        totals[name].add(data["totals"][name])
    rows.append(("**Total**", totals))
    for module, counts in rows:
        cells = " | ".join(counts[name].cell() for name, _ in MEASURES)
        lines.append(f"| {module} | {cells} |")
    return "\n".join(lines) + "\n"


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the coverage of each module.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status: 0, or 1 when there is no report.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    tables = []
    for name, title in REPORTS:
        path = REPORT_DIR / name
        if path.is_file():
            export = json.loads(path.read_text(encoding="utf-8"))
            tables.append(table(title, export))
    if not tables:
        github.error(
            f"no coverage report in {REPORT_DIR}: run python3 -m forge coverage"
        )
        return 1
    markdown = "\n".join(tables)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if not summary:
        print(markdown, end="")
        return 0
    with open(summary, "a", encoding="utf-8") as output:
        output.write(markdown)
    return 0
