# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the names that penumbra gives to run directories and stats files.

They have to be umbra's names, letter by letter, or penumbra would look for a
task's files in the wrong place. The tests compare them with names written by
hand, and do not run umbra.
"""

import unittest

from penumbra import frames


class FramesTest(unittest.TestCase):
    """The names, and how a job's frames are split."""

    def test_time_codes_are_the_shortest_fixed_decimal(self):
        """A time code is written as its shortest decimal, in fixed notation.

        Whole numbers have no point, negative zero is 0, and numbers that
        Python writes with an exponent are written in full.
        """
        self.assertEqual(
            [frames.time_code_text(t) for t in (1.0, 2.5, 0.1, -5.0, -0.0)],
            ["1", "2.5", "0.1", "-5", "0"],
        )
        self.assertEqual(frames.time_code_text(1e20), "100000000000000000000")
        self.assertEqual(
            [frames.time_code_text(t) for t in (100000.0, 0.00005, 0.000015)],
            ["100000", "0.00005", "0.000015"],
        )

    def test_a_run_directory_is_named_after_its_frames_and_step(self):
        """A run directory is named after its first and last frames, and step.

        A step of 1 is left out. Negative time codes keep their signs.
        """
        self.assertEqual(frames.frames_name(1, 24, 1), "1-24")
        self.assertEqual(frames.frames_name(1, 23, 2), "1-23x2")
        self.assertEqual(frames.frames_name(-5, -1, 0.5), "-5--1x0.5")

    def test_a_stats_file_is_named_after_its_frame(self):
        """A stats file is named after its frame's number.

        The whole part is padded to 4 characters, a fraction follows, and the
        default time has no number. The sign stays when the whole part is 0.
        """
        self.assertEqual(frames.stats_file(1), "stats.0001.json")
        self.assertEqual(frames.stats_file(12.5), "stats.0012.5.json")
        self.assertEqual(frames.stats_file(-5), "stats.-005.json")
        self.assertEqual(frames.stats_file(-0.5), "stats.-000.5.json")
        self.assertEqual(frames.stats_file(0.5), "stats.0000.5.json")
        self.assertEqual(frames.stats_file(-1.5), "stats.-001.5.json")
        self.assertEqual(frames.stats_file(0), "stats.0000.json")
        self.assertEqual(frames.stats_file(None), "stats.json")

    def test_a_stats_files_name_has_no_exponent(self):
        """A stats file's name holds every digit of its frame's time code.

        So the frames 0 and 0.00005 have files of their own.
        """
        self.assertEqual(frames.stats_file(100000), "stats.100000.json")
        self.assertEqual(frames.stats_file(0.00005), "stats.0000.00005.json")
        self.assertEqual(frames.stats_file(0.000015), "stats.0000.000015.json")

    def test_chunks_are_consecutive_frames(self):
        """Chunks are consecutive frames, and the last may hold fewer.

        Five frames in chunks of 2 give two chunks of 2 and one of 1.
        """
        self.assertEqual(
            frames.chunks([1, 2, 3, 4, 5], 2), [[1, 2], [3, 4], [5]]
        )


if __name__ == "__main__":
    unittest.main()
