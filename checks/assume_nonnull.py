# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Every header assumes pointers non-null.

A pointer in C++ may be null, and to read through a null pointer crashes the
program. The type ``int*`` does not say whether null is allowed. umbra's
headers do. Between the lines UMBRA_ASSUME_NONNULL_BEGIN and
UMBRA_ASSUME_NONNULL_END, every pointer is promised to be non-null, unless it
is marked UMBRA_NULLABLE. clang then warns of code that breaks the promise
(include/umbra/base/core/safety.h).

The promise holds only in a header that has the two lines. This validator
checks that every header has them:

- each once, and alone on its line;
- the first before the second;
- with no ``#include`` between them. The promise would otherwise reach into
  the included header, which may never have made it.

The safety header, which defines the macros, is the only exception.

Usage: python3 -m checks.assume_nonnull [--staged] [--kind KIND]
                                        [--json FILE] [PATH...]
"""

from collections.abc import Sequence
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "assume_nonnull"

# Defines the macros, and declares nothing a pointer could appear in.
SAFETY_HEADER = "include/umbra/base/core/safety.h"
BEGIN = "UMBRA_ASSUME_NONNULL_BEGIN"
END = "UMBRA_ASSUME_NONNULL_END"
INCLUDE = re.compile(r"^\s*#\s*include\b")


def applies_to(path: str) -> bool:
    """Returns whether the file is a header that must assume non-null."""
    return sources.is_header(path) and path != SAFETY_HEADER


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates the assume-nonnull region of a header.

    Args:
        path: The header, relative to the repository root.
        text: The content of the header.

    Returns:
        The failures; empty when the region is valid.
    """
    lines = [line.strip() for line in text.splitlines()]
    begins = [number for number, line in enumerate(lines, 1) if line == BEGIN]
    ends = [number for number, line in enumerate(lines, 1) if line == END]
    if len(begins) != 1 or len(ends) != 1:
        return [
            report.Failure(
                RULE,
                f"a header has exactly one {BEGIN} line and one {END} line "
                f"(found {len(begins)} and {len(ends)})",
                path,
                1,
            )
        ]
    begin, end = begins[0], ends[0]
    if end < begin:
        return [report.Failure(RULE, f"{END} comes before {BEGIN}", path, end)]
    return [
        report.Failure(
            RULE,
            "#include inside the assume-nonnull region; include before "
            f"{BEGIN}",
            path,
            number,
        )
        for number, line in enumerate(lines, 1)
        if begin < number < end and INCLUDE.match(line)
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the assume-nonnull regions of the given headers.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every header is valid, 1 otherwise.
    """
    return sources.validator_main(
        "header without assume-nonnull", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
