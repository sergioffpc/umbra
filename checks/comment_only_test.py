# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.comment_only."""

import unittest
from unittest import mock

from checks import comment_only

CPP = """\
// The sum of two numbers.
int Sum(int a, int b) {
  return a + b;  // No overflow check.
}
"""

PYTHON = '''\
"""A module."""


def f(a):
    """Returns a doubled."""
    # Twice.
    return 2 * a
'''


class SameCodeTest(unittest.TestCase):
    """Comments, docstrings and spacing may change. Code may not."""

    def test_cpp_comments_and_spacing_may_change(self):
        """C++ comments and line breaks may change around the same code."""
        after = (
            "// Adds two integers.\n"
            "int Sum(int a,\n"
            "        int b) { return a + b; }\n"
        )
        self.assertTrue(comment_only.same_code("src/a.cc", CPP, after))

    def test_cpp_code_may_not_change(self):
        """A changed C++ operator is a change to the code."""
        after = CPP.replace("a + b", "a - b")
        self.assertFalse(comment_only.same_code("src/a.cc", CPP, after))

    def test_cpp_operators_are_whole(self):
        """A C++ operator is one token: ``- -b`` and ``--b`` differ."""
        self.assertFalse(
            comment_only.same_code("src/a.cc", "x = a - -b;\n", "x = a --b;\n")
        )

    def test_cpp_directives_keep_their_spaces_and_lines(self):
        """A directive keeps its line break and the space after a macro's name.

        Other runs of spaces collapse, and a comment after it may change.
        """
        before = "#define F(x) x\nint a = F(1);\n"
        after = "#define F (x) x\nint a = F(1);\n"
        self.assertFalse(comment_only.same_code("src/a.cc", before, after))
        joined = "#define F(x) x int a = F(1);\n"
        self.assertFalse(comment_only.same_code("src/a.cc", before, joined))
        spaced = "#define  F(x)  x  // A macro.\nint a = F(1);\n"
        self.assertTrue(comment_only.same_code("src/a.cc", before, spaced))

    def test_cpp_raw_strings_are_code(self):
        """A C++ raw string is code: a space removed from it is a change."""
        before = 'auto s = R"(a  b)";\n'
        after = 'auto s = R"(a b)";\n'
        self.assertFalse(comment_only.same_code("src/a.cc", before, after))

    def test_cpp_strings_are_code(self):
        """A C++ string is code: a space removed from it is a change."""
        before = 'auto s = "a  b";\n'
        after = 'auto s = "a b";\n'
        self.assertFalse(comment_only.same_code("src/a.cc", before, after))

    def test_python_comments_and_docstrings_may_change(self):
        """Python comments and docstrings may change, and grow."""
        after = (
            PYTHON.replace("Returns a doubled.", "Doubles a.")
            .replace("# Twice.", "# Two times.")
            .replace('"""A module."""', '"""A module.\n\nMore."""')
        )
        self.assertTrue(comment_only.same_code("forge/a.py", PYTHON, after))

    def test_a_docstring_may_be_removed(self):
        """A Python docstring may be removed without changing the code."""
        after = PYTHON.replace('    """Returns a doubled."""\n', "")
        self.assertTrue(comment_only.same_code("forge/a.py", PYTHON, after))

    def test_python_code_may_not_change(self):
        """A changed Python expression is a change to the code."""
        after = PYTHON.replace("2 * a", "3 * a")
        self.assertFalse(comment_only.same_code("forge/a.py", PYTHON, after))

    def test_other_strings_are_python_code(self):
        """A Python string that is no docstring is code."""
        before = 'x = "a"\n'
        after = 'x = "b"\n'
        self.assertFalse(comment_only.same_code("forge/a.py", before, after))


class CheckFileTest(unittest.TestCase):
    """Each changed file is prose, or code whose comments alone changed."""

    def test_prose_files_pass(self):
        """Markdown files pass whatever they say, even when added."""
        for path in ("README.md", "docs/a.md"):
            with self.subTest(path=path):
                self.assertEqual(comment_only.check_file("b", "A", path), [])

    def test_other_files_fail(self):
        """A file that is not Markdown, C++ or Python fails: CMakeLists.txt."""
        failures = comment_only.check_file("b", "M", "CMakeLists.txt")
        self.assertEqual([f.file for f in failures], ["CMakeLists.txt"])

    def test_added_code_fails(self):
        """An added C++ file fails: it is new code."""
        failures = comment_only.check_file("b", "A", "src/a.cc")
        self.assertEqual([f.file for f in failures], ["src/a.cc"])

    def test_modified_code_is_compared(self):
        """A modified C++ file fails when its code differs between versions."""
        versions = {"b:src/a.cc": CPP, "HEAD:src/a.cc": CPP + "int x;\n"}
        with mock.patch.object(
            comment_only.git, "run", side_effect=lambda _, ref: versions[ref]
        ):
            failures = comment_only.check_file("b", "M", "src/a.cc")
        self.assertEqual([f.file for f in failures], ["src/a.cc"])


if __name__ == "__main__":
    unittest.main()
