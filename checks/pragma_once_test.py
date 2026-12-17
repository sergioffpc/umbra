# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.pragma_once."""

import dataclasses
import unittest

from checks import pragma_once
from checks import report

PREAMBLE = """\
// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A header.
"""
# The failure of a header whose first directive, on line 6, is not
# #pragma once.
FIRST = report.Failure(
    "pragma_once",
    "the first directive of a header is '#pragma once', after the SPDX "
    "header and description block",
    "src/a.h",
    6,
)


def guard(line: int) -> report.Failure:
    """Returns the failure of the include guard UMBRA_A_H_ on a line."""
    return report.Failure(
        "pragma_once",
        "include guard UMBRA_A_H_; '#pragma once' replaces it",
        "src/a.h",
        line,
    )


class AppliesToTest(unittest.TestCase):
    """Every header is in scope, the templates and device code's included."""

    def test_headers_apply(self):
        """Headers apply: plain, configured and device headers."""
        for path in ("include/umbra/a.h", "src/a.h.in", "src/device/a.cuh"):
            with self.subTest(path=path):
                self.assertTrue(pragma_once.applies_to(path))

    def test_sources_do_not_apply(self):
        """Sources do not apply: C++, CUDA and Python sources."""
        for path in ("src/a.cc", "src/device/a.cu", "checks/a.py"):
            with self.subTest(path=path):
                self.assertFalse(pragma_once.applies_to(path))


class ValidateTest(unittest.TestCase):
    """A header opens with #pragma once and has no include guard."""

    def test_pragma_once_after_the_description_is_valid(self):
        """A header whose first directive is #pragma once is valid."""
        text = PREAMBLE + "\n#pragma once\n\n#include <cstdint>\n"
        self.assertEqual(pragma_once.validate("src/a.h", text), [])

    def test_header_without_pragma_once_fails(self):
        """A header whose first directive is an include fails on that line."""
        text = PREAMBLE + "\n#include <cstdint>\n"
        self.assertEqual(pragma_once.validate("src/a.h", text), [FIRST])

    def test_failure_reads_as_its_location_and_message(self):
        """A failure reads as its location and message, and records both."""
        self.assertEqual(
            str(FIRST),
            "src/a.h:6: the first directive of a header is '#pragma once',"
            " after the SPDX header and description block",
        )
        self.assertEqual(
            FIRST.record(),
            {
                "file": "src/a.h",
                "line": 6,
                "rule": "pragma_once",
                "message": FIRST.message,
            },
        )

    def test_header_without_directives_fails_on_its_first_line(self):
        """A header with no directive at all fails on its first line."""
        self.assertEqual(
            pragma_once.validate("src/a.h", PREAMBLE),
            [dataclasses.replace(FIRST, line=1)],
        )

    def test_include_guard_instead_of_pragma_once_fails(self):
        """A guard in place of #pragma once fails twice.

        The first directive is not #pragma once, and the guard is a guard.
        """
        text = PREAMBLE + "\n#ifndef UMBRA_A_H_\n#define UMBRA_A_H_\n\n#endif\n"
        self.assertEqual(
            pragma_once.validate("src/a.h", text),
            [FIRST, guard(6)],
        )

    def test_if_not_defined_guard_fails(self):
        """An ``#if !defined`` guard fails, even after #pragma once."""
        text = (
            PREAMBLE
            + "\n#pragma once\n\n#if !defined(UMBRA_A_H_)\n"
            + "#define UMBRA_A_H_\n#endif\n"
        )
        self.assertEqual(
            pragma_once.validate("src/a.h", text),
            [guard(8)],
        )

    def test_include_guard_beside_pragma_once_fails(self):
        """An ``#ifndef`` guard fails, even after #pragma once."""
        text = (
            PREAMBLE
            + "\n#pragma once\n\n#ifndef UMBRA_A_H_\n#define UMBRA_A_H_\n"
            + "\n#endif  // UMBRA_A_H_\n"
        )
        self.assertEqual(
            pragma_once.validate("src/a.h", text),
            [guard(8)],
        )

    def test_ifndef_of_another_macro_is_not_a_guard(self):
        """An ``#ifndef`` that defines another macro is no guard."""
        text = (
            PREAMBLE
            + "\n#pragma once\n\n#ifndef NDEBUG\n#define UMBRA_DEBUG 1\n"
            + "#endif\n"
        )
        self.assertEqual(pragma_once.validate("src/a.h", text), [])


if __name__ == "__main__":
    unittest.main()
