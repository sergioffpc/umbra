# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.prose."""

import unittest

from checks import prose
from checks.prose import Line


class SplitCppTest(unittest.TestCase):
    """C++ comments are found, and literals that look like them are not."""

    def test_line_comments_keep_their_line_numbers(self):
        """A ``//`` comment keeps its line number, after code or alone."""
        text = "int a;  // One.\n// Two.\nint b;\n"
        self.assertEqual(
            prose.split_cpp(text).comments, [Line(1, "One."), Line(2, "Two.")]
        )

    def test_indent_after_the_marker_is_kept(self):
        """Spaces past the first after ``//`` stay: they mark a formula."""
        text = "//   x = 1\n"
        self.assertEqual(prose.split_cpp(text).comments, [Line(1, "  x = 1")])

    def test_block_comments_give_one_line_each(self):
        """A ``/* */`` comment gives one line per line it spans."""
        text = "/* One.\n * Two.\n */ int a;\n"
        self.assertEqual(
            prose.split_cpp(text).comments,
            [Line(1, "One."), Line(2, "Two."), Line(3, "")],
        )

    def test_comment_markers_in_strings_are_code(self):
        """A comment marker inside a string or a character is code."""
        text = "auto url = \"https://a.b\"; char c = '/';\n"
        split = prose.split_cpp(text)
        self.assertEqual(split.comments, [])
        self.assertEqual(split.code, text)

    def test_raw_strings_are_code(self):
        """A comment marker inside a raw string is code."""
        text = 'auto s = R"x(// not a comment)x";  // A comment.\n'
        self.assertEqual(
            prose.split_cpp(text).comments, [Line(1, "A comment.")]
        )

    def test_digit_separators_open_no_literal(self):
        """A digit separator opens no character literal."""
        text = "int n = 1'000;  // A thousand.\n"
        self.assertEqual(
            prose.split_cpp(text).comments, [Line(1, "A thousand.")]
        )

    def test_hex_digit_separators_open_no_literal(self):
        """A hex digit separator opens no literal. A prefixed character does."""
        text = "auto m = 0xFF'FF;  // A mask.\nchar c = u8'a';  // A char.\n"
        self.assertEqual(
            prose.split_cpp(text).comments,
            [Line(1, "A mask."), Line(2, "A char.")],
        )

    def test_code_keeps_its_lines(self):
        """The code keeps every line break, those inside comments included."""
        text = "/* a\n b */ int a;\n// c\nint b;\n"
        self.assertEqual(prose.split_cpp(text).code.count("\n"), 4)


class PythonProseTest(unittest.TestCase):
    """Python prose is its comments and its docstrings, not its strings."""

    def test_comments_and_docstrings_are_prose(self):
        """Comments and docstrings are prose, and a returned string is not."""
        text = (
            '"""The module."""\n'
            "\n"
            "# A comment.\n"
            "def f():\n"
            '    """The function.\n'
            "\n"
            "    More.\n"
            '    """\n'
            '    return "not prose"\n'
        )
        self.assertEqual(
            prose.python_prose(text),
            [
                Line(1, "The module."),
                Line(3, "A comment."),
                Line(5, "The function."),
                Line(6, ""),
                Line(7, "More."),
                Line(8, ""),
            ],
        )

    def test_docstring_lines_keep_their_numbers_past_escapes(self):
        """A docstring's lines keep their numbers past an escaped newline."""
        text = 'def f():\n    """One.\\nStill one.\n    Two.\n    """\n'
        self.assertEqual(
            prose.python_prose(text),
            [Line(2, "One.\\nStill one."), Line(3, "Two."), Line(4, "")],
        )

    def test_a_shebang_is_not_prose(self):
        """A ``#!`` first line is not prose, and the comment after it is."""
        text = "#!/usr/bin/env python3\n# A comment.\n"
        self.assertEqual(prose.python_prose(text), [Line(2, "A comment.")])


class MarkdownProseTest(unittest.TestCase):
    """Markdown prose leaves out code, tables, headings and comments."""

    def test_only_prose_lines_are_kept(self):
        """Markdown prose keeps the text, headings and tables.

        It leaves out code blocks, HTML comments and link definitions.
        """
        text = (
            "# A heading\n"
            "\n"
            "A sentence.\n"
            "\n"
            "```sh\n"
            "python3 -m forge build\n"
            "```\n"
            "| a | b |\n"
            "<!-- hidden -->\n"
            "Shown <!-- hidden --> too.\n"
            "[label]: https://example.com\n"
        )
        self.assertEqual(
            prose.markdown_prose(text),
            [
                Line(1, "# A heading"),
                Line(3, "A sentence."),
                Line(8, "| a | b |"),
                Line(10, "Shown  too."),
            ],
        )

    def test_a_longer_fence_holds_a_shorter_one(self):
        """A longer fence holds a shorter one inside its code block."""
        text = "````md\n```\nTODO\n```\n````\nAfter.\n"
        self.assertEqual(prose.markdown_prose(text), [Line(6, "After.")])

    def test_indented_code_blocks_are_not_prose(self):
        """An indented block after a paragraph is code.

        After a list item, the indented block continues the item and is prose.
        """
        text = "A paragraph.\n\n    code here\n\n- An item\n\n    more of it\n"
        self.assertEqual(
            prose.markdown_prose(text),
            [
                Line(1, "A paragraph."),
                Line(5, "- An item"),
                Line(7, "    more of it"),
            ],
        )

    def test_running_text(self):
        """Running text is neither a heading nor a table's row."""
        self.assertTrue(prose.is_running_text("A sentence."))
        self.assertFalse(prose.is_running_text("## A heading"))
        self.assertFalse(prose.is_running_text("| a | b |"))

    def test_front_matter_is_not_prose(self):
        """A ``---`` front matter block is not prose."""
        text = "---\nname: a\n---\nA sentence.\n"
        self.assertEqual(prose.markdown_prose(text), [Line(4, "A sentence.")])


class ProseTest(unittest.TestCase):
    """prose() reads each kind of file, without its directives."""

    def test_license_and_directives_are_left_out(self):
        """The license header and a NOLINT directive are not prose."""
        text = (
            "// SPDX-License-Identifier: Apache-2.0\n"
            "// Copyright The Umbra Authors\n"
            "// NOLINTNEXTLINE(misc-x): a reason.\n"
            "// A comment.\n"
        )
        self.assertEqual(prose.prose("src/a.cc", text), [Line(4, "A comment.")])

    def test_other_files_have_no_prose(self):
        """A file that is neither C++, Python nor Markdown has no prose."""
        self.assertEqual(prose.prose("CMakeLists.txt", "# A comment.\n"), [])


if __name__ == "__main__":
    unittest.main()
