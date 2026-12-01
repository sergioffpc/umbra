# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of forge.bench_macro: the figures of a scene's renders, read from
their --stats reports, folded into the cases of the results file.

Usage: python3 -m unittest forge.bench_macro_test
"""

import unittest

from forge import bench_macro


def line(
    frame: int,
    sync: float,
    triangles: int,
    commit: float,
    render: float,
    write: float,
    blocked: float | None = 0.0,
    denoise: float | None = None,
) -> dict:
    """Returns a report's line of one frame, with the fields the fold
    reads, on two devices."""
    product = {
        "file": "bench.0001.exr",
        "render": {"seconds": render},
        "merge": {"seconds": 0.001},
        "write": {
            "seconds": write,
            "bytes": 1000,
            "blocked_seconds": blocked,
            "major_faults": 2,
        },
    }
    if denoise is not None:
        product["denoise"] = {"seconds": denoise, "device": "cpu"}
    return {
        "schema": 1,
        "load": {
            "seconds": 0.5,
            "prims": 10,
            "layer_bytes": 4096,
            "blocked_seconds": blocked,
            "major_faults": 7,
            "read_bytes": 8192,
        },
        "frame": frame,
        "seconds": sync + commit + render + write,
        "peak_rss_bytes": 1000 * frame,
        "sync": {"seconds": sync, "triangles": triangles},
        "commit": {
            "seconds": commit,
            "devices": [
                {"name": "cpu0", "held_bytes": 300},
                {"name": "gpu0", "held_bytes": 200 + frame},
            ],
        },
        "products": [product],
    }


# Two runs of a scene of two frames: the second frame syncs and commits
# less, as a later frame of a shot does.
RUNS = [
    [line(1, 1.0, 2_000_000, 0.5, 4.0, 0.25), line(2, 0.5, 0, 0.5, 4.0, 0.25)],
    [line(1, 2.0, 2_000_000, 1.0, 6.0, 0.5), line(2, 1.0, 0, 0.5, 6.0, 0.5)],
]


def by_name(cases: list[dict]) -> dict[str, dict]:
    """Returns the cases by their name."""
    return {case["name"]: case for case in cases}


class FoldTest(unittest.TestCase):
    """The cases of a scene's renders."""

    def test_names_a_case_per_phase_under_the_prefix(self):
        names = [case["name"] for case in bench_macro.fold("macro/x/cpu", RUNS)]
        self.assertEqual(
            names,
            [
                "macro/x/cpu/load",
                "macro/x/cpu/sync",
                "macro/x/cpu/commit",
                "macro/x/cpu/render",
                "macro/x/cpu/merge",
                "macro/x/cpu/write",
                "macro/x/cpu/frame",
            ],
        )

    def test_is_of_the_macro_tier_run_by_umbra(self):
        for case in bench_macro.fold("macro/x/cpu", RUNS):
            self.assertEqual(case["tier"], "macro")
            self.assertEqual(case["executable"], "umbra")

    def test_sums_each_phase_over_the_frames_of_a_run(self):
        cases = by_name(bench_macro.fold("macro/x/cpu", RUNS))
        self.assertEqual(cases["macro/x/cpu/sync"]["seconds"], [1.5, 3.0])
        self.assertEqual(cases["macro/x/cpu/commit"]["seconds"], [1.0, 1.5])
        self.assertEqual(cases["macro/x/cpu/render"]["seconds"], [8.0, 12.0])
        self.assertEqual(cases["macro/x/cpu/write"]["seconds"], [0.5, 1.0])
        self.assertEqual(cases["macro/x/cpu/frame"]["seconds"], [11.0, 17.5])

    def test_counts_the_load_once_per_run(self):
        cases = by_name(bench_macro.fold("macro/x/cpu", RUNS))
        self.assertEqual(cases["macro/x/cpu/load"]["seconds"], [0.5, 0.5])
        counters = cases["macro/x/cpu/load"]["counters"]
        self.assertEqual(counters["major_faults"], 7)
        self.assertEqual(counters["read_bytes"], 8192)
        self.assertEqual(counters["layer_bytes"], 4096)

    def test_gives_the_median_and_quartiles_of_the_runs(self):
        case = by_name(bench_macro.fold("macro/x/cpu", RUNS))[
            "macro/x/cpu/render"
        ]
        self.assertEqual(case["median"], 10.0)
        self.assertEqual(case["q1"], 9.0)
        self.assertEqual(case["q3"], 11.0)

    def test_rates_the_sync_and_the_commit_in_million_triangles_a_second(self):
        cases = by_name(bench_macro.fold("macro/x/cpu", RUNS))
        # 2 M triangles in 1.5 s and in 3 s: 4/3 and 2/3, median 1.
        self.assertAlmostEqual(
            cases["macro/x/cpu/sync"]["counters"]["mtris_per_second"], 1.0
        )
        self.assertEqual(
            cases["macro/x/cpu/sync"]["counters"]["triangles"], 2e6
        )
        # 2 M triangles in 1 s and in 1.5 s: 2 and 4/3, median 5/3.
        self.assertAlmostEqual(
            cases["macro/x/cpu/commit"]["counters"]["mtris_per_second"], 5 / 3
        )

    def test_holds_the_bytes_of_every_device_after_the_last_commit(self):
        cases = by_name(bench_macro.fold("macro/x/cpu", RUNS))
        self.assertEqual(
            cases["macro/x/cpu/commit"]["counters"]["held_bytes"], 502
        )

    def test_keeps_the_peak_rss_of_the_last_frame(self):
        cases = by_name(bench_macro.fold("macro/x/cpu", RUNS))
        self.assertEqual(
            cases["macro/x/cpu/frame"]["counters"]["peak_rss_bytes"], 2000
        )
        self.assertEqual(cases["macro/x/cpu/frame"]["counters"]["frames"], 2)

    def test_sums_the_io_of_the_writes(self):
        counters = by_name(bench_macro.fold("macro/x/cpu", RUNS))[
            "macro/x/cpu/write"
        ]["counters"]
        self.assertEqual(counters["major_faults"], 4)
        self.assertEqual(counters["bytes"], 2000)
        self.assertEqual(counters["blocked_seconds"], 0.0)

    def test_leaves_out_a_blocked_time_that_could_not_be_read(self):
        runs = [[line(1, 1.0, 10, 1.0, 1.0, 1.0, blocked=None)]]
        cases = by_name(bench_macro.fold("macro/x/cpu", runs))
        self.assertNotIn(
            "blocked_seconds", cases["macro/x/cpu/load"]["counters"]
        )
        self.assertNotIn(
            "blocked_seconds", cases["macro/x/cpu/write"]["counters"]
        )

    def test_has_a_denoise_case_only_when_a_product_denoises(self):
        runs = [[line(1, 1.0, 10, 1.0, 1.0, 1.0, denoise=0.75)]]
        cases = by_name(bench_macro.fold("macro/x/cpu", runs))
        self.assertEqual(cases["macro/x/cpu/denoise"]["seconds"], [0.75])

    def test_leaves_out_the_rate_of_a_phase_that_took_no_time(self):
        runs = [[line(1, 0.0, 10, 0.0, 1.0, 1.0)]]
        cases = by_name(bench_macro.fold("macro/x/cpu", runs))
        self.assertNotIn(
            "mtris_per_second", cases["macro/x/cpu/sync"]["counters"]
        )
        self.assertNotIn(
            "mtris_per_second", cases["macro/x/cpu/commit"]["counters"]
        )


def denoised(frame: int, seconds: float, pixels: int = 2_000_000) -> dict:
    """Returns a report's line of a frame whose one product denoised in
    `seconds`, with the fields the denoise's fold reads."""
    return {
        "frame": frame,
        "products": [
            {
                "file": f"denoise.{frame:04}.exr",
                "pixels": pixels,
                "denoise": {"seconds": seconds, "device": "gpu0"},
            }
        ],
    }


# Two runs of four frames: the first frame denoises slowly, as a
# denoiser's first run loads its weights and tunes its kernels; the later
# ones at the denoiser's steady pace.
DENOISE_RUNS = [
    [denoised(1, 2.0), denoised(2, 0.5), denoised(3, 0.25), denoised(4, 0.75)],
    [denoised(1, 4.0), denoised(2, 1.0), denoised(3, 1.0), denoised(4, 1.0)],
]
DENOISE_PREFIX = "macro/x/gpu/denoise"


class FoldDenoiseTest(unittest.TestCase):
    """The cold and warm cases of a scene's denoised renders."""

    def test_names_a_cold_and_a_warm_case_under_the_prefix(self):
        names = [
            case["name"]
            for case in bench_macro.fold_denoise(DENOISE_PREFIX, DENOISE_RUNS)
        ]
        self.assertEqual(
            names, [f"{DENOISE_PREFIX}/cold", f"{DENOISE_PREFIX}/warm"]
        )

    def test_is_of_the_macro_tier_run_by_umbra(self):
        for case in bench_macro.fold_denoise(DENOISE_PREFIX, DENOISE_RUNS):
            self.assertEqual(case["tier"], "macro")
            self.assertEqual(case["executable"], "umbra")

    def test_times_the_first_frame_cold(self):
        cases = by_name(bench_macro.fold_denoise(DENOISE_PREFIX, DENOISE_RUNS))
        self.assertEqual(cases[f"{DENOISE_PREFIX}/cold"]["seconds"], [2.0, 4.0])
        self.assertEqual(
            cases[f"{DENOISE_PREFIX}/cold"]["counters"]["frames"], 1
        )

    def test_times_the_later_frames_warm_by_their_mean(self):
        cases = by_name(bench_macro.fold_denoise(DENOISE_PREFIX, DENOISE_RUNS))
        self.assertEqual(cases[f"{DENOISE_PREFIX}/warm"]["seconds"], [0.5, 1.0])
        self.assertEqual(
            cases[f"{DENOISE_PREFIX}/warm"]["counters"]["frames"], 3
        )

    def test_rates_the_pixels_in_millions_a_second(self):
        cases = by_name(bench_macro.fold_denoise(DENOISE_PREFIX, DENOISE_RUNS))
        # 2 M pixels in 2 s and in 4 s: 1 and 0.5, median 0.75.
        self.assertAlmostEqual(
            cases[f"{DENOISE_PREFIX}/cold"]["counters"]["mpixels_per_second"],
            0.75,
        )
        # 2 M pixels in 0.5 s and in 1 s: 4 and 2, median 3.
        self.assertAlmostEqual(
            cases[f"{DENOISE_PREFIX}/warm"]["counters"]["mpixels_per_second"],
            3.0,
        )

    def test_has_no_warm_case_for_a_single_frame(self):
        runs = [[denoised(1, 2.0)]]
        names = [
            case["name"]
            for case in bench_macro.fold_denoise(DENOISE_PREFIX, runs)
        ]
        self.assertEqual(names, [f"{DENOISE_PREFIX}/cold"])

    def test_fails_for_a_frame_that_did_not_denoise(self):
        runs = [[denoised(1, 2.0), {"frame": 2, "products": [{"pixels": 4}]}]]
        with self.assertRaises(bench_macro.MacroError):
            bench_macro.fold_denoise(DENOISE_PREFIX, runs)


def timed_line(
    end: float | None,
    devices: dict[str, float],
    workers: dict[str, list[float] | None] | None = None,
    seconds: float = 1.0,
) -> dict:
    """Returns a report's line of a frame of `seconds` that ended `end`
    seconds after the load started (no end, as an older umbra wrote),
    whose one product rendered `devices` seconds on each device, and on
    each worker each of its devices' seconds (none, as an older umbra
    wrote)."""
    render = {
        "devices": [
            {"name": name, "passes": 4, "seconds": rendered}
            for name, rendered in devices.items()
        ]
    }
    if workers is not None:
        render["workers"] = []
        for name, rendering in workers.items():
            worker = {"name": name, "passes": 4, "work_seconds": 9.0}
            if rendering is not None:
                worker["devices"] = [
                    {"name": f"cpu{index}", "seconds": device}
                    for index, device in enumerate(rendering)
                ]
            render["workers"].append(worker)
    timed = {"seconds": seconds, "products": [{"render": render}]}
    if end is not None:
        timed["end_seconds"] = end
    return timed


class SteadyTest(unittest.TestCase):
    """The steady state of a scene of several frames: its frames after the
    first."""

    def test_times_a_frame_by_the_ends_of_the_frames_after_the_first(self):
        # Frames 2 and 3 end 7 s after frame 1: 3.5 s a frame, though the
        # first took 2 s.
        runs = [
            [
                timed_line(2.0, {"cpu0": 1.0}),
                timed_line(5.0, {"cpu0": 3.0}),
                timed_line(9.0, {"cpu0": 4.0}),
            ]
        ]
        (case,) = bench_macro.steady("macro/x/cpu", runs)
        self.assertEqual(case["name"], "macro/x/cpu/steady")
        self.assertEqual(case["tier"], "macro")
        self.assertEqual(case["seconds"], [3.5])
        self.assertEqual(case["counters"]["frames"], 2)

    def test_occupancy_is_the_devices_render_over_their_wall_time(self):
        # Frame 2: 3 s of wall, cpu0 renders 3 s and cpu1 1.5 s; frame 3:
        # 4 s, both render 2 s. 8.5 s rendered of 2 x 7 s.
        runs = [
            [
                timed_line(1.0, {"cpu0": 1.0, "cpu1": 1.0}),
                timed_line(4.0, {"cpu0": 3.0, "cpu1": 1.5}),
                timed_line(8.0, {"cpu0": 2.0, "cpu1": 2.0}),
            ]
        ]
        (case,) = bench_macro.steady("macro/x/cpu", runs)
        self.assertAlmostEqual(case["counters"]["occupancy"], 8.5 / 14)

    def test_counts_each_device_of_a_worker(self):
        # A coordinator of no device of its own: a's one device renders 1 s,
        # b's two 0.5 s each, of 3 devices x 2 s.
        workers = {"a": [1.0], "b": [0.5, 0.5]}
        runs = [
            [
                timed_line(1.0, {}, workers),
                timed_line(3.0, {}, workers),
            ]
        ]
        (case,) = bench_macro.steady("macro/x/cluster", runs)
        self.assertAlmostEqual(case["counters"]["occupancy"], 2.0 / 6)

    def test_leaves_out_the_occupancy_of_workers_without_device_times(self):
        workers = {"a": None}
        runs = [[timed_line(1.0, {}, workers), timed_line(3.0, {}, workers)]]
        (case,) = bench_macro.steady("macro/x/cluster", runs)
        self.assertEqual(case["seconds"], [2.0])
        self.assertNotIn("occupancy", case["counters"])

    def test_adds_up_the_frames_of_a_report_without_their_ends(self):
        # An umbra whose frames never overlap: frames 2 and 3 take 2 s and
        # 4 s, and cpu0 renders 1 s of each.
        runs = [
            [
                timed_line(None, {"cpu0": 1.0}),
                timed_line(None, {"cpu0": 1.0}, seconds=2.0),
                timed_line(None, {"cpu0": 1.0}, seconds=4.0),
            ]
        ]
        (case,) = bench_macro.steady("macro/x/cpu", runs)
        self.assertEqual(case["seconds"], [3.0])
        self.assertAlmostEqual(case["counters"]["occupancy"], 2.0 / 6)

    def test_gives_the_median_of_the_runs(self):
        runs = [
            [timed_line(1.0, {"cpu0": 1.0}), timed_line(3.0, {"cpu0": 2.0})],
            [timed_line(1.0, {"cpu0": 1.0}), timed_line(5.0, {"cpu0": 2.0})],
        ]
        (case,) = bench_macro.steady("macro/x/cpu", runs)
        self.assertEqual(case["seconds"], [2.0, 4.0])
        self.assertEqual(case["median"], 3.0)
        # 2 s rendered of 2, and of 4: 1 and 1/2, median 3/4.
        self.assertAlmostEqual(case["counters"]["occupancy"], 0.75)

    def test_has_no_case_for_a_scene_of_one_frame(self):
        runs = [[timed_line(1.0, {"cpu0": 1.0})]]
        self.assertEqual(bench_macro.steady("macro/x/cpu", runs), [])


if __name__ == "__main__":
    unittest.main()
