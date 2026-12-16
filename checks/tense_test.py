# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.tense."""

import unittest

from checks import tense


def rules(path: str, text: str) -> list[tuple[int | None, str]]:
    """Returns the line and the start of the message of each failure."""
    return [
        (failure.line, failure.message.split(":")[0])
        for failure in tense.validate(path, text)
    ]


class AppliesToTest(unittest.TestCase):
    """The rules bind umbra's code and documents, not its records."""

    def test_code_and_documents_apply(self):
        for path in (
            "src/a.cc",
            "include/umbra/a.h",
            "forge/a.py",
            "README.md",
        ):
            with self.subTest(path=path):
                self.assertTrue(tense.applies_to(path))

    def test_records_and_dependencies_do_not_apply(self):
        for path in (
            "docs/adr/0001-a.md",
            "CHANGELOG.md",
            "ROADMAP.md",
            "CODE_OF_CONDUCT.md",
            "docs/research/a.md",
            "docs/reviews/a.md",
            "third_party/a/a.h",
            "CMakeLists.txt",
        ):
            with self.subTest(path=path):
                self.assertFalse(tense.applies_to(path))


class ValidateTest(unittest.TestCase):
    """Prose about the past or the future fails; the present passes."""

    def test_the_present_passes(self):
        text = "// The render node no longer holds the pass, for now.\n"
        self.assertEqual(tense.validate("src/a.cc", text), [])

    def test_a_phrase_of_the_future_fails(self):
        text = "int a;\n// Volumes are not yet supported.\n"
        self.assertEqual(
            rules("src/a.cc", text),
            [(2, "'not yet supported' tells the past or the future")],
        )

    def test_phrases_match_in_any_case(self):
        text = "# Previously, this was slow.\n"
        self.assertEqual(
            rules("forge/a.py", text),
            [(1, "'Previously' tells the past or the future")],
        )

    def test_markers_fail_in_capitals_only(self):
        self.assertEqual(
            rules("src/a.cc", "// TODO: fold it.\n"),
            [(1, "'TODO' marks work left to do")],
        )
        self.assertEqual(tense.validate("src/a.cc", "// A todo list.\n"), [])

    def test_issue_numbers_fail_in_code(self):
        text = "// Fold it (#574), as issues/12 asks (issue 818).\n"
        self.assertEqual(
            [line for line, _ in rules("src/a.cc", text)], [1, 1, 1]
        )

    def test_the_verb_issue_is_no_issue(self):
        text = "// The device may issue 4 requests at once.\n"
        self.assertEqual(tense.validate("src/a.cc", text), [])

    def test_issue_numbers_fail_in_code_spans(self):
        text = "// See `#574`.\n"
        self.assertEqual([line for line, _ in rules("src/a.cc", text)], [1])

    def test_markdown_headings_and_tables_are_checked(self):
        text = "## TODO\n\n| previously |\n"
        self.assertEqual([line for line, _ in rules("README.md", text)], [1, 3])

    def test_issue_numbers_pass_in_documents(self):
        self.assertEqual(tense.validate("README.md", "See #574.\n"), [])

    def test_stack_frames_and_entities_are_no_issues(self):
        text = "//   #0 0xffff8a024444 in Run\n// A &#123; entity.\n"
        self.assertEqual(tense.validate("src/a.cc", text), [])

    def test_strings_in_code_are_not_prose(self):
        text = 'auto message = "not yet supported";\n'
        self.assertEqual(tense.validate("src/a.cc", text), [])

    def test_docstrings_are_prose(self):
        text = 'def f():\n    """Will be added."""\n'
        self.assertEqual(
            rules("forge/a.py", text),
            [(2, "'Will be added' tells the past or the future")],
        )

    def test_code_spans_are_quotes(self):
        text = "Markers (`TODO`, ``FIXME``) fail; `not yet supported` too.\n"
        self.assertEqual(tense.validate("README.md", text), [])

    def test_markdown_code_blocks_are_not_prose(self):
        text = "```\nTODO\n```\nShipped in a future release.\n"
        self.assertEqual(
            rules("README.md", text),
            [(4, "'in a future' tells the past or the future")],
        )

    def test_allowed_lines_pass(self):
        path, lines = next(iter(tense.ALLOWED.items()))
        text = next(iter(lines)) + "\n"
        self.assertEqual(tense.validate(path, text), [])


if __name__ == "__main__":
    unittest.main()
