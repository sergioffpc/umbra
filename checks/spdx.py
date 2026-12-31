# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""SPDX license headers.

A file may be copied out of the repository, away from its LICENSE file. So
every source file says its own license, in a comment within its first lines:
``SPDX-License-Identifier: Apache-2.0``. SPDX is a public standard of short
names for licenses, which programs that check licenses read
(https://spdx.org/licenses/).

Source files are code, build and tool configuration (see
``sources.is_source``).

Usage: python3 -m checks.spdx [--staged] [--kind KIND] [--json FILE]
                              [PATH...]
"""

from collections.abc import Sequence
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "spdx"

# The header may follow a shebang and a file-type comment.
HEAD_LINES = 5
HEADER = re.compile(r"SPDX-License-Identifier: Apache-2\.0(?![\w.+-])")


def applies_to(path: str) -> bool:
    """Returns whether the file must carry an SPDX header."""
    return sources.is_source(path)


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates the SPDX header of a file.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures; empty when the header is present.
    """
    head = text.splitlines()[:HEAD_LINES]
    if any(HEADER.search(line) for line in head):
        return []
    return [
        report.Failure(
            RULE,
            "no 'SPDX-License-Identifier: Apache-2.0' comment in the first "
            f"{HEAD_LINES} lines",
            path,
            1,
        )
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the SPDX headers of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main(
        "missing SPDX header", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
