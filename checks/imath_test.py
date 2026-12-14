# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of checks.imath."""

import unittest

from checks import imath
from checks import report


def failure(words: str, line: int) -> report.Failure:
    """Returns the failure of a name of Imath in src/a.cc."""
    return report.Failure(
        "imath",
        f"{words}: outside umbra::math and the bridges, use umbra::math's "
        "types",
        "src/a.cc",
        line,
    )


class AppliesToTest(unittest.TestCase):
    """C++ outside umbra::math and the bridges is in scope."""

    def test_cpp_outside_math_and_ext_is_in_scope(self):
        for path in (
            "src/camera/camera_rays.cc",
            "include/umbra/device/film_layout.h",
            "tests/math/transform_test.cc",
            "benchmarks/fixtures/scenes.cc",
            "src/device/gpu/backend/placeholder.cu",
        ):
            with self.subTest(path=path):
                self.assertTrue(imath.applies_to(path))

    def test_math_ext_and_other_files_are_out_of_scope(self):
        for path in (
            "include/umbra/math/values.h",
            "src/math/CMakeLists.txt",
            "include/umbra/ext/embree/conversions.h",
            "src/ext/ocio/ocio.cc",
            "src/camera/CMakeLists.txt",
            "docs/adr/0067-the-rest-of-imath-carries-its-space.md",
        ):
            with self.subTest(path=path):
                self.assertFalse(imath.applies_to(path))


class ValidateTest(unittest.TestCase):
    """Every way of naming Imath fails; a comment about it does not."""

    def test_a_file_without_imath_is_valid(self):
        text = '#include "umbra/math/values.h"\nmath::Pointf<World> p;\n'
        self.assertEqual(imath.validate("src/a.cc", text), [])

    def test_a_comment_may_name_imath(self):
        text = "// Forwards to Imath::lerp.\nint a = 0;  // Imath::V3f\n"
        self.assertEqual(imath.validate("src/a.cc", text), [])

    def test_each_name_of_imath_fails(self):
        text = (
            "#include <Imath/ImathVec.h>\n"
            "Imath::V3f color;\n"
            "using namespace Imath;\n"
            "auto m = math::imath_internal::ToImath(t);\n"
        )
        self.assertEqual(
            imath.validate("src/a.cc", text),
            [
                failure("includes an Imath header", 1),
                failure("names Imath's 'Imath::'", 2),
                failure("writes 'using namespace Imath'", 3),
                failure(
                    "names 'imath_internal', umbra::math's way to Imath", 4
                ),
            ],
        )


if __name__ == "__main__":
    unittest.main()
