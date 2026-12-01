# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of forge.bench: the machine key that a run's results are filed by,
and the cases it files from an executable's output.

Usage: python3 -m unittest forge.bench_test
"""

import pathlib
import tempfile
import unittest
from unittest import mock

from forge import bench

# The context of a run on an x86-64 workstation, as benchmarks/main.cc
# records it.
X86_CONTEXT = {
    "cpu_model": "AMD Ryzen 9 7950X 16-Core Processor",
    "cpu_cores": "16",
    "gpu": "NVIDIA GeForce RTX 4090",
    "umbra_arch": "x86-64-v3",
    "cpu_governor": "performance",
    "thp": "madvise",
    "host_name": "workstation",
    "date": "2026-12-01T12:00:00+00:00",
}


class MachineKeyTest(unittest.TestCase):
    """The key of the machine that a run measured."""

    def test_is_twelve_hexadecimal_digits(self):
        key = bench.machine_key(X86_CONTEXT)
        self.assertRegex(key, r"^[0-9a-f]{12}$")

    def test_is_the_same_for_the_same_machine(self):
        self.assertEqual(
            bench.machine_key(X86_CONTEXT), bench.machine_key(dict(X86_CONTEXT))
        )

    def test_ignores_what_changes_between_runs_of_one_machine(self):
        later = {
            **X86_CONTEXT,
            "cpu_governor": "powersave",
            "thp": "always",
            "host_name": "renamed",
            "date": "2026-12-02T08:00:00+00:00",
        }
        self.assertEqual(
            bench.machine_key(X86_CONTEXT), bench.machine_key(later)
        )

    def test_tells_the_architectures_apart(self):
        arm = {**X86_CONTEXT, "umbra_arch": "apple-m2"}
        self.assertNotEqual(
            bench.machine_key(X86_CONTEXT), bench.machine_key(arm)
        )

    def test_tells_the_cpus_cores_and_gpus_apart(self):
        for name, value in (
            ("cpu_model", "Intel(R) Core(TM) i9-14900K"),
            ("cpu_cores", "8"),
            ("gpu", "none"),
        ):
            with self.subTest(name=name):
                other = {**X86_CONTEXT, name: value}
                self.assertNotEqual(
                    bench.machine_key(X86_CONTEXT), bench.machine_key(other)
                )

    def test_does_not_join_fields_ambiguously(self):
        # A field's end must not slide into the next one's start.
        one = {**X86_CONTEXT, "cpu_model": "CPU 1", "cpu_cores": "6"}
        other = {**X86_CONTEXT, "cpu_model": "CPU", "cpu_cores": "16"}
        self.assertNotEqual(bench.machine_key(one), bench.machine_key(other))


def iteration(name: str, real_time: float, **fields) -> dict:
    """An iteration run of Google Benchmark's JSON output, in milliseconds."""
    return {
        "name": name,
        "run_name": name,
        "run_type": "iteration",
        "real_time": real_time,
        "cpu_time": real_time,
        "time_unit": "ms",
        **fields,
    }


class CasesTest(unittest.TestCase):
    """The cases filed from an executable's output."""

    def test_files_a_case_per_run_name_with_its_quartiles(self):
        output = {"benchmarks": [iteration("BM_A", 2.0)]}
        found = bench.cases(output, "umbra_core_benchmarks")
        self.assertEqual([case["name"] for case in found], ["BM_A"])
        self.assertAlmostEqual(found[0]["median"], 0.002)

    def test_leaves_out_a_skipped_case(self):
        # SkipWithMessage: a case that did not run, its time 0.
        skipped = iteration("BM_Gpu", 0.0, skipped=True, skip_message="no GPU")
        output = {"benchmarks": [skipped, iteration("BM_A", 2.0)]}
        found = bench.cases(output, "umbra_core_benchmarks")
        self.assertEqual([case["name"] for case in found], ["BM_A"])

    def test_refuses_a_case_that_failed(self):
        failed = iteration(
            "BM_A", 0.0, error_occurred=True, error_message="a send failed"
        )
        with self.assertRaisesRegex(bench.RunError, "a send failed"):
            bench.cases({"benchmarks": [failed]}, "umbra_core_benchmarks")


class ExecutablesTest(unittest.TestCase):
    """The benchmark executables a run runs."""

    def setUp(self):
        self.dir = pathlib.Path(
            self.enterContext(tempfile.TemporaryDirectory())
        )
        self.enterContext(mock.patch.object(bench, "BIN_DIR", self.dir))

    def build(self, *names: str) -> None:
        """Puts executables of `names` in the build's bin directory."""
        for name in names:
            (self.dir / name).touch()

    def test_leaves_out_the_gpu_executable_without_a_label(self):
        self.build("umbra_core_benchmarks", "umbra_gpu_benchmarks")
        names = [path.name for path in bench.executables(None)]
        self.assertEqual(names, ["umbra_core_benchmarks"])

    def test_refuses_a_build_without_benchmarks(self):
        # Without one, no context tells the build type or the governor.
        with self.assertRaisesRegex(bench.RunError, "release preset"):
            bench.executables(None)


if __name__ == "__main__":
    unittest.main()
