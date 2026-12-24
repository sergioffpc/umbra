# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Source files within their limit of lines.

People and coding agents read a long file in pieces. What one piece promises,
such as "the list is sorted", is then easy to miss in another. So umbra keeps
a file short enough to read at once (CONTRIBUTING.md, Style and lint). A
longer file is split along clean boundaries, one concept per file.

The limits are:

- a ``.cc`` or ``.cu`` of src/ and apps/umbra/, or the ``.cc.in`` a
  build configures into one: 800 lines;
- a header of include/ and src/ (``.h``, ``.cuh``, or the ``.h.in`` a
  build configures into one): 500 lines;
- tests/, benchmarks/, fuzz/ and every other tree: no limit.

Every line counts, comments and blank lines included, since the reader takes
them in too. The count is that of ``wc -l``, plus a last line that does not
end in a line feed, which ``wc`` leaves out.

A file that is one concept, such as a table of data, cannot be cut cleanly.
Such a file goes in ``EXCEPTIONS``, with the reason it cannot be split.

Usage: python3 -m checks.file_length [--staged] [--kind KIND] [--json FILE]
                                     [PATH...]
"""

from collections.abc import Sequence
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "file_length"

IMPLEMENTATION_SUFFIXES = (".cc", ".cc.in", ".cu")
SOURCE_TREES = ("src/", "apps/umbra/")
SOURCE_LIMIT = 800
HEADER_TREES = ("include/", "src/")
HEADER_LIMIT = 500
# The files allowed over their limit, each mapped to why it cannot be split.
EXCEPTIONS: dict[str, str] = {}


def limit_of(path: str) -> int | None:
    """Returns the most lines a file may have.

    Args:
        path: The file, relative to the repository root.

    Returns:
        The file's limit; None when it has none or is an exception.
    """
    if path in EXCEPTIONS:
        return None
    if path.endswith(IMPLEMENTATION_SUFFIXES) and path.startswith(SOURCE_TREES):
        return SOURCE_LIMIT
    if sources.is_header(path) and path.startswith(HEADER_TREES):
        return HEADER_LIMIT
    return None


def applies_to(path: str) -> bool:
    """Returns whether the file has a limit and is not an exception."""
    return limit_of(path) is not None


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates that a file is within its limit of lines.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures; empty when the file is within its limit.
    """
    limit = limit_of(path)
    lines = text.count("\n") + (bool(text) and not text.endswith("\n"))
    if limit is None or lines <= limit:
        return []
    return [
        report.Failure(
            RULE,
            f"{lines} lines, over the limit of {limit}; split it along clean "
            "boundaries (CONTRIBUTING.md, Style and lint)",
            path,
            limit + 1,
        )
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the lengths of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is within its limit, 1
        otherwise.
    """
    return sources.validator_main(
        "file over its limit of lines", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
