# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of forge.bench_compare: matching two runs' cases and judging them.

Usage: python3 -m unittest forge.bench_compare_test
"""

import contextlib
import io
import json
import pathlib
import tempfile
import unittest
from unittest import mock

from forge import bench
from forge import bench_compare

MACHINE = "0123456789ab"


def case(
    name: str,
    q1: float,
    median: float,
    q3: float,
    executable: str = "umbra_device_benchmarks",
) -> dict:
    """A case of a results file, its times in seconds."""
    return {
        "name": name,
        "tier": "micro",
        "executable": executable,
        "seconds": [q1, median, q3],
        "median": median,
        "q1": q1,
        "q3": q3,
        "counters": {},
    }


def run(
    *cases: dict,
    machine: str = MACHINE,
    commit: str = "a" * 40,
    label: str | None = None,
) -> dict:
    """A results file of one run."""
    return {
        "schema": 1,
        "date": "2026-12-01T12:00:00Z",
        "commit": commit,
        "suite": "quick",
        "label": label,
        "machine": machine,
        "context": {},
        "cases": list(cases),
    }


class CompareTest(unittest.TestCase):
    """The verdict on each case that two runs share."""

    def verdict(self, base: dict, new: dict) -> str:
        """Returns the verdict on one case of two single-case runs."""
        rows = bench_compare.compare(run(base), run(new))
        self.assertEqual(len(rows), 1)
        return rows[0].verdict

    def test_a_case_whose_band_lies_below_is_faster(self):
        base = case("BM_Commit", 0.0099, 0.0100, 0.0101)
        new = case("BM_Commit", 0.0079, 0.0080, 0.0081)
        self.assertEqual(self.verdict(base, new), "faster")

    def test_a_case_whose_band_lies_above_is_slower(self):
        base = case("BM_Commit", 0.0099, 0.0100, 0.0101)
        new = case("BM_Commit", 0.0119, 0.0120, 0.0121)
        self.assertEqual(self.verdict(base, new), "slower")

    def test_overlapping_bands_are_within_noise(self):
        # 20 % slower at the median, but the middle halves overlap.
        base = case("BM_Commit", 0.0080, 0.0100, 0.0130)
        new = case("BM_Commit", 0.0110, 0.0120, 0.0150)
        self.assertEqual(self.verdict(base, new), "within noise")

    def test_a_change_under_two_percent_is_within_noise(self):
        # Bands apart, but only 1.5 % slower.
        base = case("BM_Commit", 0.009999, 0.010000, 0.010001)
        new = case("BM_Commit", 0.010149, 0.010150, 0.010151)
        self.assertEqual(self.verdict(base, new), "within noise")

    def test_reports_the_medians_ratio_and_iqrs(self):
        base = case("BM_Commit", 0.009, 0.010, 0.012)
        new = case("BM_Commit", 0.004, 0.005, 0.007)
        rows = bench_compare.compare(run(base), run(new))
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row.name, "BM_Commit")
        self.assertAlmostEqual(row.base_median, 0.010)
        self.assertAlmostEqual(row.new_median, 0.005)
        self.assertAlmostEqual(row.ratio, 0.5)
        self.assertAlmostEqual(row.base_iqr, 0.003)
        self.assertAlmostEqual(row.new_iqr, 0.003)

    def test_a_base_median_of_0_gives_no_ratio(self):
        base = case("BM_Commit", 0.0, 0.0, 0.0)
        new = case("BM_Commit", 0.0009, 0.0010, 0.0011)
        rows = bench_compare.compare(run(base), run(new))
        self.assertEqual(rows[0].verdict, "slower")
        self.assertIsNone(rows[0].ratio)

    def test_two_medians_of_0_are_within_noise(self):
        base = case("BM_Commit", 0.0, 0.0, 0.0)
        self.assertEqual(self.verdict(base, dict(base)), "within noise")

    def test_matches_cases_by_name(self):
        base = run(
            case("BM_A", 0.99, 1.00, 1.01), case("BM_B", 1.99, 2.00, 2.01)
        )
        new = run(
            case("BM_B", 0.99, 1.00, 1.01), case("BM_A", 0.99, 1.00, 1.01)
        )
        rows = {
            row.name: row.verdict for row in bench_compare.compare(base, new)
        }
        self.assertEqual(rows, {"BM_A": "within noise", "BM_B": "faster"})

    def test_a_case_in_one_run_only_is_listed_without_a_verdict(self):
        base = run(case("BM_Gone", 0.99, 1.00, 1.01))
        new = run(case("BM_Added", 0.99, 1.00, 1.01))
        rows = {
            row.name: row.verdict for row in bench_compare.compare(base, new)
        }
        self.assertEqual(
            rows, {"BM_Gone": "only in base", "BM_Added": "only in new"}
        )

    def test_never_matches_the_cases_of_two_machines(self):
        base = run(case("BM_Commit", 0.99, 1.00, 1.01), machine="aaaaaaaaaaaa")
        new = run(case("BM_Commit", 0.49, 0.50, 0.51), machine="bbbbbbbbbbbb")
        verdicts = [row.verdict for row in bench_compare.compare(base, new)]
        self.assertEqual(verdicts, ["only in base", "only in new"])

    def test_never_matches_the_cases_of_two_executables(self):
        # The CPU and the GPU executables register the same BM_Render names.
        name = "BM_Render/cornell_box"
        base = run(case(name, 0.99, 1.00, 1.01, "umbra_device_benchmarks"))
        new = run(case(name, 0.49, 0.50, 0.51, "umbra_gpu_benchmarks"))
        verdicts = [row.verdict for row in bench_compare.compare(base, new)]
        self.assertEqual(verdicts, ["only in base", "only in new"])


class ResultsOfTest(unittest.TestCase):
    """The results file a commit names."""

    def setUp(self):
        self.dir = pathlib.Path(
            self.enterContext(tempfile.TemporaryDirectory())
        )
        self.enterContext(mock.patch.object(bench, "RESULTS_DIR", self.dir))
        self.enterContext(
            mock.patch.object(bench_compare, "commit_of", lambda ref: ref)
        )

    def write(self, date: str, results: dict) -> pathlib.Path:
        """Files `results` as a run of `date`, of its commit and machine."""
        commit, machine = results["commit"][:12], results["machine"]
        name = f"{date}-{commit}-{machine}.json"
        path = self.dir / name
        path.write_text(json.dumps(results), encoding="utf-8")
        return path

    def test_prefers_a_run_of_the_same_label(self):
        commit = "c" * 40
        gpu = self.write("20261201T100000Z", run(commit=commit, label="gpu"))
        self.write("20261201T110000Z", run(commit=commit))
        self.assertEqual(
            bench_compare.results_of(commit, run(label="gpu")), gpu
        )

    def test_takes_the_newest_run_without_a_like(self):
        commit = "c" * 40
        self.write("20261201T100000Z", run(commit=commit, label="gpu"))
        newest = self.write("20261201T110000Z", run(commit=commit))
        self.assertEqual(bench_compare.results_of(commit, None), newest)


class MainTest(unittest.TestCase):
    """The command: its table, its Markdown and its exit status."""

    def setUp(self):
        # The table and the errors go to the test's buffers, not the log.
        for stream in (contextlib.redirect_stdout, contextlib.redirect_stderr):
            self.enterContext(stream(io.StringIO()))
        self.dir = pathlib.Path(
            self.enterContext(tempfile.TemporaryDirectory())
        )

    def write(self, name: str, results: dict) -> str:
        """Writes a results file into the scratch directory."""
        path = self.dir / name
        path.write_text(json.dumps(results), encoding="utf-8")
        return str(path)

    def test_exits_0_when_a_case_is_slower(self):
        base = self.write("base.json", run(case("BM_Commit", 0.9, 1.0, 1.1)))
        new = self.write("new.json", run(case("BM_Commit", 1.9, 2.0, 2.1)))
        self.assertEqual(bench_compare.main([base, new]), 0)

    def test_writes_markdown_with_a_row_per_case(self):
        base = self.write("base.json", run(case("BM_Commit", 0.9, 1.0, 1.1)))
        new = self.write("new.json", run(case("BM_Commit", 1.9, 2.0, 2.1)))
        summary = self.dir / "summary.md"
        bench_compare.main([base, new, "--markdown", str(summary)])
        lines = summary.read_text(encoding="utf-8").splitlines()
        rows = [line for line in lines if line.startswith("| `BM_Commit`")]
        self.assertEqual(len(rows), 1)
        self.assertIn("slower", rows[0])
        self.assertIn("2.00", rows[0])

    def test_exits_1_when_a_file_is_unreadable(self):
        base = self.write("base.json", run(case("BM_Commit", 0.9, 1.0, 1.1)))
        broken = self.dir / "broken.json"
        broken.write_text("{ not json", encoding="utf-8")
        self.assertEqual(bench_compare.main([base, str(broken)]), 1)
        self.assertEqual(
            bench_compare.main([base, str(self.dir / "missing.json")]), 1
        )


if __name__ == "__main__":
    unittest.main()
