# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.readability."""

import unittest

from checks import readability
from checks.prose import Line


class SentencesTest(unittest.TestCase):
    """A paragraph splits after a full stop, not after an abbreviation."""

    def test_splits_after_full_stops(self):
        """A paragraph splits after a full stop, a ! or a ?."""
        self.assertEqual(
            readability.sentences("One idea. Two ideas! Three? `Four`."),
            ["One idea.", "Two ideas!", "Three?", "`Four`."],
        )

    def test_abbreviations_end_no_sentence(self):
        """An abbreviation's dot ends no sentence."""
        text = "As in eq. 14 of Walter et al. 2007, e.g. Here. Then."
        self.assertEqual(
            readability.sentences(text),
            ["As in eq. 14 of Walter et al. 2007, e.g. Here.", "Then."],
        )

    def test_a_sentence_may_open_in_lowercase(self):
        """A sentence may open in lowercase, as with umbra."""
        self.assertEqual(
            readability.sentences("It ends. umbra then writes it."),
            ["It ends.", "umbra then writes it."],
        )

    def test_a_dot_inside_a_word_ends_no_sentence(self):
        """A dot inside a file name or a number ends no sentence."""
        self.assertEqual(
            readability.sentences("See frame_passes.h and 1.5 m. Done."),
            ["See frame_passes.h and 1.5 m.", "Done."],
        )


class WordsTest(unittest.TestCase):
    """A word holds a letter or a digit. A lone symbol is no word."""

    def test_counts_words_not_symbols(self):
        """A formula's lone symbols are no words: six of its pieces count."""
        self.assertEqual(readability.words("p_ω = p_A d² / |cos θ| — so"), 6)


def texts(paragraphs):
    """Returns the text of each paragraph."""
    return [paragraph.text for paragraph in paragraphs]


class ParagraphsTest(unittest.TestCase):
    """Lines join into paragraphs. Formulas and list markers are dropped."""

    def test_blank_lines_and_list_items_start_paragraphs(self):
        """A blank line or a list item starts a paragraph, without a marker."""
        lines = [
            Line(1, "One"),
            Line(2, "line."),
            Line(3, ""),
            Line(4, "1. A step"),
            Line(5, "   that goes on."),
            Line(6, "2. Another."),
        ]
        self.assertEqual(
            texts(readability.paragraphs("src/a.cc", lines)),
            ["One line.", "A step that goes on.", "Another."],
        )

    def test_indented_blocks_in_comments_are_left_out(self):
        """A formula, indented after a blank comment line, is dropped."""
        lines = [
            Line(1, "The angle"),
            Line(2, ""),
            Line(3, "  dω = |cos θ| dA / d²"),
            Line(4, ""),
            Line(5, "with d the distance."),
        ]
        self.assertEqual(
            texts(readability.paragraphs("src/a.cc", lines)),
            ["The angle", "with d the distance."],
        )

    def test_markdown_headings_and_tables_end_paragraphs(self):
        """A Markdown heading or table row ends a paragraph and is left out."""
        lines = [
            Line(1, "One"),
            Line(2, "## Two"),
            Line(3, "three."),
            Line(4, "| a | b |"),
        ]
        self.assertEqual(
            texts(readability.paragraphs("README.md", lines)), ["One", "three."]
        )

    def test_a_gap_in_line_numbers_starts_a_paragraph(self):
        """A gap in the line numbers starts a paragraph."""
        lines = [Line(1, "One."), Line(5, "Two.")]
        self.assertEqual(
            texts(readability.paragraphs("src/a.cc", lines)), ["One.", "Two."]
        )


class TallyTest(unittest.TestCase):
    """A file's tally counts its sentences of three words or more."""

    def test_tally_of_a_comment(self):
        """A tally drops sentences of two words or fewer, counts long ones."""
        text = "// A short one here. Ok.\n// " + "Word " * 31 + "end.\n"
        found = readability.tally("src/a.cc", text)
        self.assertEqual(found.lengths, [4, 32])
        self.assertEqual(found.over(readability.LIMIT), 1)
        self.assertEqual(found.mean, 18.0)


class GroupTest(unittest.TestCase):
    """A module's headers, sources and tests are one group."""

    def test_groups(self):
        """A module's headers, sources and tests are one group.

        Every other file groups by its app or its directory.
        """
        for path, expected in (
            ("include/umbra/device/a.h", "device"),
            ("src/device/cpu/a.cc", "device"),
            ("tests/device/a_test.cc", "device"),
            ("tests/main.cc", "tests"),
            ("apps/umbra/README.md", "apps/umbra"),
            ("tests/umbra/a_test.cc", "apps/umbra"),
            ("docs/adr/0001-a.md", "docs/adr"),
            ("README.md", "(root)"),
        ):
            with self.subTest(path=path):
                self.assertEqual(readability.group(path), expected)


class RenderTest(unittest.TestCase):
    """The report lists every group, the total and the worst files."""

    def test_render(self):
        """The report lists each group, the total, then the worst file."""
        files = {
            "src/a/a.cc": readability.Tally([10, 40]),
            "src/b/b.cc": readability.Tally([10]),
        }
        lines = readability.render(files, 5).splitlines()
        self.assertEqual(
            [line.split()[0] for line in lines[1:4]], ["a", "b", "total"]
        )
        self.assertIn("src/a/a.cc", lines[-1])
        self.assertEqual(len(lines), 7)

    def test_render_every_file(self):
        """With no limit, the report lists every file, the worst first."""
        files = {
            "src/a/a.cc": readability.Tally([10]),
            "src/b/b.cc": readability.Tally([40]),
        }
        lines = readability.render(files, None).splitlines()
        self.assertEqual(
            [line.split()[0] for line in lines[-2:]],
            ["src/b/b.cc", "src/a/a.cc"],
        )


if __name__ == "__main__":
    unittest.main()
