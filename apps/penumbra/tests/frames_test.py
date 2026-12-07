# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of time codes as umbra writes them."""

import unittest

from penumbra import frames


class FramesTest(unittest.TestCase):
    """Names as umbra gives them to run directories and stats files."""

    def test_time_codes_are_the_shortest_fixed_decimal(self):
        self.assertEqual(
            [frames.time_code_text(t) for t in (1.0, 2.5, 0.1, -5.0, -0.0)],
            ["1", "2.5", "0.1", "-5", "0"],
        )
        self.assertEqual(frames.time_code_text(1e20), "100000000000000000000")

    def test_a_run_directory_is_named_after_its_frames_and_step(self):
        self.assertEqual(frames.frames_name(1, 24, 1), "1-24")
        self.assertEqual(frames.frames_name(1, 23, 2), "1-23x2")
        self.assertEqual(frames.frames_name(-5, -1, 0.5), "-5--1x0.5")

    def test_a_stats_file_is_named_after_its_frame(self):
        self.assertEqual(frames.stats_file(1), "stats.0001.json")
        self.assertEqual(frames.stats_file(12.5), "stats.0012.5.json")
        self.assertEqual(frames.stats_file(-5), "stats.-005.json")
        self.assertEqual(frames.stats_file(None), "stats.json")

    def test_chunks_are_consecutive_frames(self):
        self.assertEqual(
            frames.chunks([1, 2, 3, 4, 5], 2), [[1, 2], [3, 4], [5]]
        )


if __name__ == "__main__":
    unittest.main()
