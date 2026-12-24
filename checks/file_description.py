# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Every C++ file in scope opens with a description block.

The description block tells a newcomer what the file is, before any code. It
says the theory that the file implements. In a ``.cc``, it also says how
(CONTRIBUTING.md, Documentation). It continues the comment that holds the SPDX
header, after a bare ``//`` line:

  // SPDX-License-Identifier: Apache-2.0
  // Copyright The Umbra Authors
  //
  // A build of umbra: one version of umbra, compiled from one commit.

It comes before any blank line or code. This validator checks only that at
least one line of prose is there, never what it says. Review judges that.

The scope is umbra's own C++: ``src/``, ``include/``, ``apps/umbra/``,
``tests/`` and ``benchmarks/``. ``apps/penumbra/`` is Python.

Usage: python3 -m checks.file_description [--staged] [--kind KIND]
                                          [--json FILE] [PATH...]
"""

from collections.abc import Sequence
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "file_description"

SCOPE = ("src/", "include/", "apps/umbra/", "tests/", "benchmarks/")
SPDX = "SPDX-License-Identifier:"


def applies_to(path: str) -> bool:
    """Returns whether the file is C++ that must open with a description."""
    return sources.is_cpp(path) and path.startswith(SCOPE)


def header_comment(text: str) -> list[str]:
    """Returns the lines of the comment a file opens with.

    Args:
        text: The content of the file.

    Returns:
        The leading run of ``//`` lines, stripped of trailing whitespace.
    """
    lines = []
    for line in text.splitlines():
        if not line.startswith("//"):
            break
        lines.append(line.rstrip())
    return lines


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates that a file opens with a description block.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures; empty when the block is present.
    """
    error = [
        report.Failure(
            RULE,
            "no description block after the SPDX header: continue its comment "
            "with a bare '//' line, then the file's description",
            path,
            1,
        )
    ]
    comment = header_comment(text)
    spdx = next(
        (number for number, line in enumerate(comment) if SPDX in line),
        None,
    )
    if spdx is None:
        return error
    # The copyright lines follow the SPDX line up to the bare "//".
    rest = comment[spdx + 1 :]
    if "//" not in rest:
        return error
    prose = rest[rest.index("//") + 1 :]
    if not prose or prose[0] == "//":
        return error
    return []


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the description blocks of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main(
        "missing file description", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
