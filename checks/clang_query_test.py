# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.clang_query."""

import unittest

from checks import clang_query


def note(path: str, rule: str) -> str:
    """Returns clang-query's note of a match of a rule on line 1 of a file."""
    return f'{path}:1:1: note: "{rule}" binds here\n'


class ViolationsTest(unittest.TestCase):
    """The matches in umbra's code, less the exempt ones."""

    def test_a_unit_rule_exempts_the_bridges_and_the_encoders(self):
        """A unit rule matches nothing in the bridges and the encoders."""
        for path in (
            "src/ext/ffmpeg/encoder.cc",
            "include/umbra/ext/embree/conversions.h",
            "src/remote/wire.h",
            "src/remote/protocol.cc",
            "src/resume/checkpoint_file.cc",
        ):
            with self.subTest(path=path):
                found = clang_query.violations(note(path, "umbra-unit-field"))
                self.assertEqual(found, set())

    def test_the_bool_rules_exempt_no_bridge(self):
        """The bool rules exempt no bridge or encoder: a match in one stays."""
        found = clang_query.violations(
            note("src/remote/protocol.cc", "umbra-bool-field")
        )
        self.assertEqual(
            [(f.file, f.rule) for f in found],
            [("src/remote/protocol.cc", "umbra-bool-field")],
        )


class PartitionTest(unittest.TestCase):
    """Unit rules warn, but geometry fails in a migrated module.

    Other rules fail.
    """

    def test_the_unit_rules_are_warnings(self):
        """Outside the migrated modules, unit rules warn and bool rules fail."""
        found = clang_query.violations(
            note("src/core/quantity_format.cc", "umbra-unit-parameter")
            + note("src/core/quantity_format.cc", "umbra-unit-return")
            + note("src/core/quantity_format.cc", "umbra-bool-parameter")
        )
        errors, warnings = clang_query.partition(found)
        self.assertEqual([f.rule for f in errors], ["umbra-bool-parameter"])
        self.assertEqual(
            sorted(f.rule for f in warnings),
            ["umbra-unit-parameter", "umbra-unit-return"],
        )

    def test_the_geometry_rule_fails_in_the_migrated_modules(self):
        """The geometry rule fails in a migrated module and warns elsewhere.

        Another unit rule warns even in a migrated module.
        """
        found = clang_query.violations(
            note("src/delegate/light.cc", "umbra-unit-geometry")
            + note("include/umbra/light/light_shapes.h", "umbra-unit-geometry")
            + note("src/device/image.cc", "umbra-unit-geometry")
            + note("src/delegate/light.cc", "umbra-unit-field")
        )
        errors, warnings = clang_query.partition(found)
        self.assertEqual(
            [f.file for f in errors],
            ["include/umbra/light/light_shapes.h", "src/delegate/light.cc"],
        )
        self.assertEqual(
            [(f.file, f.rule) for f in warnings],
            [
                ("src/delegate/light.cc", "umbra-unit-field"),
                ("src/device/image.cc", "umbra-unit-geometry"),
            ],
        )


if __name__ == "__main__":
    unittest.main()
