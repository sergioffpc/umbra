# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Every header is included once by #pragma once, never by a guard.

A source file may include the same header by several ways, each through
another header. The compiler would then read the header's declarations twice,
and reject the second. ``#pragma once`` tells it to read the file only the
first time.

An include guard does the same by hand. It gives the header a name, and skips
the header's text once the name is defined::

    #ifndef UMBRA_BASE_CORE_BUILD_H_
    #define UMBRA_BASE_CORE_BUILD_H_

The name has to be unique, and has to change when the file moves. So umbra
uses ``#pragma once`` alone (CONTRIBUTING.md, Style and lint).

This validator checks two things:

- a header's first preprocessor directive, after its SPDX header and
  description block, is ``#pragma once``;
- the header has no guard: no ``#ifndef NAME`` or ``#if !defined(NAME)``
  whose next directive is a bare ``#define NAME``.

Usage: python3 -m checks.pragma_once [--staged] [--kind KIND] [--json FILE]
                                     [PATH...]
"""

from collections.abc import Sequence
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "pragma_once"

PRAGMA_ONCE = "#pragma once"
DIRECTIVE = re.compile(r"^\s*#")
# The opening of a guard: #ifndef NAME, or #if !defined(NAME).
IFNDEF = re.compile(
    r"^\s*#\s*(?:ifndef\s+(\w+)|if\s+!\s*defined\s*\(\s*(\w+)\s*\))\s*$"
)
DEFINE = re.compile(r"^\s*#\s*define\s+(\w+)\s*$")


def applies_to(path: str) -> bool:
    """Returns whether the file is a header, of host or device code."""
    return sources.is_header(path)


def directives(text: str) -> list[tuple[int, str]]:
    """Returns the preprocessor directives of a file.

    Args:
        text: The content of the file.

    Returns:
        Each directive's line number and its line, stripped.
    """
    return [
        (number, line.strip())
        for number, line in enumerate(text.splitlines(), 1)
        if DIRECTIVE.match(line)
    ]


def guards(text: str) -> list[tuple[int, str]]:
    """Returns the include guards of a file.

    Args:
        text: The content of the file.

    Returns:
        The line number of each guard's ``#ifndef`` and the guard's name.
    """
    found = []
    lines = directives(text)
    for (number, line), (_, following) in zip(lines, lines[1:]):
        ifndef, define = IFNDEF.match(line), DEFINE.match(following)
        name = ifndef and (ifndef.group(1) or ifndef.group(2))
        if name and define and name == define.group(1):
            found.append((number, name))
    return found


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates that a header opens with #pragma once.

    Args:
        path: The header, relative to the repository root.
        text: The content of the header.

    Returns:
        The failures; empty when the header is valid.
    """
    errors = [
        report.Failure(
            RULE,
            f"include guard {name}; '{PRAGMA_ONCE}' replaces it",
            path,
            number,
        )
        for number, name in guards(text)
    ]
    number, first = next(iter(directives(text)), (1, ""))
    if first != PRAGMA_ONCE:
        errors.insert(
            0,
            report.Failure(
                RULE,
                f"the first directive of a header is '{PRAGMA_ONCE}', after "
                "the SPDX header and description block",
                path,
                number,
            ),
        )
    return errors


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the given headers.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every header is valid, 1 otherwise.
    """
    return sources.validator_main(
        "header not included once by #pragma once", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
