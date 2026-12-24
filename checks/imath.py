# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Imath is named only in umbra::base::math and in the bridges.

Imath is a library of points, vectors and matrices. umbra computes with it,
but wraps its types in types of its own, which also say what space a point
belongs to. The compiler then refuses to take a point in an object's space for
one in the world's. Code that uses Imath's types directly loses that check
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md and
docs/adr/0067-the-rest-of-imath-carries-its-space.md). So only two places name
Imath:

- the module ``umbra::base::math``: ``include/umbra/base/math/`` and
  ``src/base/math/``;
- the bridges: ``include/umbra/base/bridge/`` and ``src/base/bridge/``.

A C++ file anywhere else fails when it:

- writes ``Imath::``;
- includes an ``Imath/`` header;
- writes ``using namespace Imath``;
- names ``imath_internal``.

``imath_internal`` is the one way to the conversions between umbra's math
types and Imath's, which the types keep private. This validator leaves out the
``//`` comments, so a comment may tell what Imath does.

Usage: python3 -m checks.imath [--staged] [--kind KIND] [--json FILE]
                               [PATH...]
"""

from collections.abc import Sequence
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "imath"

# Where Imath may be named: umbra::base::math and the bridges.
ALLOWED = (
    "include/umbra/base/math/",
    "src/base/math/",
    "include/umbra/base/bridge/",
    "src/base/bridge/",
)

# What names Imath, each with the words of its failure.
NAMES = (
    (re.compile(r"\bImath::"), "names Imath's 'Imath::'"),
    (
        re.compile(r'^\s*#\s*include\s*[<"]Imath/'),
        "includes an Imath header",
    ),
    (
        re.compile(r"\busing\s+namespace\s+Imath\b"),
        "writes 'using namespace Imath'",
    ),
    (
        re.compile(r"\bimath_internal\b"),
        "names 'imath_internal', umbra::base::math's way to Imath",
    ),
)

# A line comment, from its // to the end of the line.
COMMENT = re.compile(r"//.*$")


def applies_to(path: str) -> bool:
    """Returns whether the file is C++ outside base/math and the bridges."""
    return sources.is_cpp(path) and not path.startswith(ALLOWED)


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates that a file does not name Imath.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures, one per name of Imath on a line; empty when the file
        names none.
    """
    failures = []
    for number, line in enumerate(text.splitlines(), 1):
        code = COMMENT.sub("", line)
        for pattern, words in NAMES:
            if pattern.search(code):
                failures.append(
                    report.Failure(
                        RULE,
                        f"{words}: outside umbra::base::math and the bridges,"
                        " use umbra::base::math's types",
                        path,
                        number,
                    )
                )
    return failures


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when no file names Imath, 1 otherwise.
    """
    return sources.validator_main(
        "Imath named outside umbra::base::math", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
