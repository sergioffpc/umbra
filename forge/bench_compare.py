# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Compares the results of two benchmark runs, case by case.

Each run is a results file of forge bench, or a commit. A ref names the
newest results file of its commit in build/bench/results, smoke runs left
out. For the base, a results file of the new run's machine, suite and label
is preferred.

The cases of the two runs are matched by machine, executable and name. The
executable is part of the match because the CPU's and the GPU's
executables register the same names. Each pair of cases gets a row:

- the two medians of the time of an iteration;
- their ratio, new / base, with none against a base median of 0;
- the two interquartile ranges;
- a verdict.

The verdicts:

- ``within noise``: the IQR bands [Q₁, Q₃] of the two cases overlap, or
  the medians differ by less than 2 %. The runs do not tell the two apart.
- ``faster`` or ``slower``: otherwise, by the medians.

A case of one run only is listed as ``only in base`` or ``only in new``.

The comparison is informative. It exits 0 whatever the verdicts, and 1 only
when a run cannot be read. With --markdown FILE, it also appends the table
as Markdown to FILE: a CI job's summary, $GITHUB_STEP_SUMMARY.

Usage: python3 -m forge bench --compare BASE NEW [--markdown FILE]
"""

import argparse
from collections.abc import Mapping, Sequence
import dataclasses
import json
import pathlib
import re
import subprocess
from typing import Any

from checks import git
from forge import bench
from forge import github

# Below this relative change of the medians, two runs are within noise
# whatever their bands.
NOISE = 0.02
# The name of a results file: <date>-<commit>-<machine>.json.
RESULTS_NAME = re.compile(
    r"^(?P<date>\d{8}T\d{6}Z)-(?P<commit>[0-9a-z]+)(?:-dirty)?"
    r"-(?P<machine>[0-9a-f]{12})\.json$"
)


@dataclasses.dataclass(frozen=True)
class Row:
    """The comparison of one case.

    Attributes:
        name: The case's name.
        verdict: faster, slower, within noise, only in base or only in new.
        base_median: The median of the base, in seconds; None when the
            case is only in the new run.
        new_median: The median of the new run, in seconds; None when the
            case is only in the base.
        ratio: new_median / base_median; None for a case of one run, or
            for a base median of 0.
        base_iqr: The base's interquartile range, in seconds, if any.
        new_iqr: The new run's interquartile range, in seconds, if any.
    """

    name: str
    verdict: str
    base_median: float | None = None
    new_median: float | None = None
    ratio: float | None = None
    base_iqr: float | None = None
    new_iqr: float | None = None


def ratio_of(base: Mapping[str, Any], new: Mapping[str, Any]) -> float | None:
    """Returns new median / base median.

    Returns None when the base median is 0, since no ratio measures against
    0.
    """
    if base["median"] <= 0:
        return None
    return new["median"] / base["median"]


def verdict(base: Mapping[str, Any], new: Mapping[str, Any]) -> str:
    """Returns the verdict on a case from its base and new results.

    The medians' change is compared with NOISE times the base median, not
    as a ratio. A base median of 0 then needs no division.
    """
    change = new["median"] - base["median"]
    overlap = new["q1"] <= base["q3"] and base["q1"] <= new["q3"]
    if overlap or abs(change) < NOISE * base["median"]:
        return "within noise"
    return "faster" if change < 0 else "slower"


def compare(base: Mapping[str, Any], new: Mapping[str, Any]) -> list[Row]:
    """Returns a row for each case of two runs.

    The cases are matched by machine, executable and name.

    Args:
        base: The results of the base run.
        new: The results of the new run.

    Returns:
        The rows of the base's cases in its order, then those of the cases
        only in the new run.
    """

    def keyed(
        results: Mapping[str, Any],
    ) -> dict[tuple[str, str, str], Any]:
        return {
            (results["machine"], case.get("executable", ""), case["name"]): case
            for case in results["cases"]
        }

    base_cases = keyed(base)
    new_cases = keyed(new)
    rows = []
    for key, case in base_cases.items():
        other = new_cases.get(key)
        if other is None:
            rows.append(
                Row(
                    case["name"],
                    "only in base",
                    base_median=case["median"],
                    base_iqr=case["q3"] - case["q1"],
                )
            )
            continue
        rows.append(
            Row(
                case["name"],
                verdict(case, other),
                base_median=case["median"],
                new_median=other["median"],
                ratio=ratio_of(case, other),
                base_iqr=case["q3"] - case["q1"],
                new_iqr=other["q3"] - other["q1"],
            )
        )
    rows.extend(
        Row(
            case["name"],
            "only in new",
            new_median=case["median"],
            new_iqr=case["q3"] - case["q1"],
        )
        for key, case in new_cases.items()
        if key not in base_cases
    )
    return rows


def seconds(value: float | None) -> str:
    """Returns a time with the unit that keeps it between 1 and 1000."""
    if value is None:
        return "-"
    for unit, scale in (("s", 1.0), ("ms", 1e-3), ("µs", 1e-6)):
        if abs(value) >= scale:
            return f"{value / scale:.3g} {unit}"
    return f"{value / 1e-9:.3g} ns"


def cells(row: Row) -> list[str]:
    """Returns the cells of a row: case, medians, ratio, IQRs, verdict."""
    ratio = "-" if row.ratio is None else f"{row.ratio:.2f}"
    return [
        row.name,
        seconds(row.base_median),
        seconds(row.new_median),
        ratio,
        seconds(row.base_iqr),
        seconds(row.new_iqr),
        row.verdict,
    ]


HEADER = ["case", "base", "new", "new/base", "base IQR", "new IQR", "verdict"]


def table(rows: Sequence[Row]) -> str:
    """Returns the rows as a plain text table."""
    lines = [HEADER, *(cells(row) for row in rows)]
    widths = [max(len(line[i]) for line in lines) for i in range(len(HEADER))]
    return "\n".join(
        "  ".join(
            cell.ljust(width) for cell, width in zip(line, widths)
        ).rstrip()
        for line in lines
    )


def markdown(rows: Sequence[Row], base: str, new: str) -> str:
    """Returns the rows as a Markdown table under a heading naming the runs."""
    lines = [
        f"### Benchmarks: {new} against {base}",
        "",
        "| " + " | ".join(HEADER) + " |",
        "|" + " --- |" * len(HEADER),
    ]
    for row in rows:
        first, *rest = cells(row)
        lines.append("| " + " | ".join([f"`{first}`", *rest]) + " |")
    return "\n".join(lines) + "\n"


class UnreadableError(Exception):
    """A run's results cannot be read."""


def load(path: pathlib.Path) -> dict[str, Any]:
    """Reads a results file.

    Raises:
        UnreadableError: The file cannot be read or is not results.
    """
    try:
        results = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise UnreadableError(f"{path}: {error}") from error
    fields = ("name", "median", "q1", "q3")
    if not (
        isinstance(results, dict)
        and results.get("schema") == bench.SCHEMA
        and isinstance(results.get("machine"), str)
        and isinstance(results.get("cases"), list)
        and all(
            isinstance(case, dict) and all(field in case for field in fields)
            for case in results["cases"]
        )
    ):
        raise UnreadableError(
            f"{path}: not a results file of schema {bench.SCHEMA}"
        )
    return results


def commit_of(ref: str) -> str:
    """Returns the full hash of the commit a ref names.

    Raises:
        UnreadableError: The ref names no commit.
    """
    found = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}"],
        cwd=git.REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    if found.returncode:
        raise UnreadableError(f"{ref}: neither a results file nor a commit")
    return found.stdout.strip()


def results_of(ref: str, like: Mapping[str, Any] | None) -> pathlib.Path:
    """Returns the newest results file of a commit, smoke runs left out.

    Args:
        ref: The commit.
        like: The other run, if known. A file of its machine, suite and
            label is preferred.

    Raises:
        UnreadableError: The commit has no results, or one cannot be read.
    """
    commit = commit_of(ref)
    paths = sorted(
        (
            path
            for path in bench.RESULTS_DIR.glob("*.json")
            if (match := RESULTS_NAME.match(path.name))
            and commit.startswith(match["commit"])
        ),
        key=lambda path: path.name,
    )
    runs = [(path, load(path)) for path in paths]
    runs = [(path, run) for path, run in runs if run.get("suite") != "smoke"]
    if not runs:
        raise UnreadableError(
            f"{ref} ({commit[:12]}) has no results in"
            f" {bench.RESULTS_DIR.relative_to(git.REPO_ROOT)}: run forge"
            " bench on it"
        )
    if like is not None:
        same = [
            (path, run)
            for path, run in runs
            if run["machine"] == like["machine"]
            and run.get("suite") == like.get("suite")
            and run.get("label") == like.get("label")
        ]
        runs = same or runs
    return runs[-1][0]


def resolve(run: str, like: Mapping[str, Any] | None = None) -> pathlib.Path:
    """Returns the results file of a run given as a file or a commit."""
    path = pathlib.Path(run)
    if path.suffix == ".json" or path.exists():
        return path
    return results_of(run, like)


def main(argv: Sequence[str] | None = None) -> int:
    """Compares the two runs given on the command line.

    Args:
        argv: The arguments without the program name: the base and the new
            run, each a results file or a commit, and --markdown FILE.

    Returns:
        The process exit status: 0, or 1 when a run cannot be read.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("base", help="the base run: a results file or commit")
    parser.add_argument("new", help="the new run: a results file or commit")
    parser.add_argument(
        "--markdown", metavar="FILE", help="also append the table to FILE"
    )
    args = parser.parse_args(argv)
    try:
        new_path = resolve(args.new)
        new = load(new_path)
        base_path = resolve(args.base, new)
        base = load(base_path)
    except UnreadableError as error:
        github.error(str(error))
        return 1
    rows = compare(base, new)
    print(f"base: {base_path.name}\nnew:  {new_path.name}\n")
    print(table(rows))
    if base["machine"] != new["machine"]:
        print("\nThe runs are of two machines: no case is compared.")
    if args.markdown:
        with open(args.markdown, "a", encoding="utf-8") as summary:
            summary.write(markdown(rows, base_path.name, new_path.name))
    return 0
