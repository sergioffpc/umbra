# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of penumbra's program as a user starts it, in a process of its own."""

import pathlib
import re
import subprocess
import sys
import unittest

import penumbra

# The repository's root CMakeLists.txt, whose project version is umbra's.
CMAKE_LISTS = pathlib.Path(__file__).resolve().parents[3] / "CMakeLists.txt"


def run(*arguments: str) -> subprocess.CompletedProcess[str]:
    """Runs ``python3 -m penumbra`` with arguments, and returns its result."""
    return subprocess.run(
        [sys.executable, "-m", "penumbra", *arguments],
        capture_output=True,
        text=True,
        check=False,
    )


class CommandLineTest(unittest.TestCase):
    """The program without a command: its help, usage error and version."""

    def test_help_names_the_program(self):
        """The help names the program and says what it is.

        ``penumbra --help`` exits with 0 and prints the usage line.
        """
        ran = run("--help")
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIn("usage: penumbra", ran.stdout)
        self.assertIn("umbra's render farm manager", ran.stdout)

    def test_no_command_is_a_usage_error(self):
        """penumbra without a command is a usage error, and exits with 2."""
        ran = run()
        self.assertEqual(ran.returncode, 2)

    def test_the_version_is_umbras(self):
        """penumbra's version is umbra's.

        ``__version__`` and ``penumbra --version`` both give the project version
        of the root CMakeLists.txt.
        """
        project = re.search(
            r"project\(umbra VERSION (\S+)",
            CMAKE_LISTS.read_text(encoding="utf-8"),
        )
        self.assertIsNotNone(project)
        self.assertEqual(penumbra.__version__, project.group(1))
        self.assertEqual(
            run("--version").stdout.strip(), f"penumbra {project.group(1)}"
        )


if __name__ == "__main__":
    unittest.main()
