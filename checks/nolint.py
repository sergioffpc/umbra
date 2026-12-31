# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""NOLINT suppressions that name their checks and give a reason.

A linter is sometimes wrong, or right about code that has to stay. A NOLINT
comment tells clang-tidy to say nothing of a line. A bare ``// NOLINT`` hides
every check on that line, the next mistake there included, and does not say
why. So umbra asks for the full name of each suppressed check, with no
wildcard, and for a reason after a colon::

    // NOLINT(bugprone-narrowing-conversions): <reason>
    // NOLINTNEXTLINE(custom-umbra-bool-parameter): <reason>

The four forms are:

- NOLINT suppresses on its own line;
- NOLINTNEXTLINE suppresses on the line after it;
- NOLINTBEGIN suppresses from its line on;
- NOLINTEND ends what a NOLINTBEGIN began. It names the same checks, and
  needs no reason. This validator does not compare the two.

umbra's own rules are custom checks of clang-tidy (``checks.umbra_rules``),
which it names ``custom-umbra-<rule>``. A NOLINT suppresses them as any
other check, but for one: ``custom-umbra-raw-arithmetic`` takes no NOLINT.
Its exceptions are the reviewed list in its query in ``.clang-tidy``, so
this validator rejects a NOLINT that names it.

Usage: python3 -m checks.nolint [--staged] [--kind KIND] [--json FILE]
                                [PATH...]
"""

from collections.abc import Sequence
import dataclasses
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "nolint"

DIRECTIVE = re.compile(
    r"\bNOLINT(?P<kind>NEXTLINE|BEGIN|END)?"
    r"(?:\((?P<checks>[^()]*)\))?"
    r"(?P<reason>:\s*\S.*)?"
)
# A full check name, for example readability-function-size or
# clang-analyzer-core.NullDereference.
CHECK = re.compile(r"[a-z][a-z0-9]*(?:-[A-Za-z0-9.]+)+")
# The checks that no NOLINT may name.
UNSUPPRESSIBLE = ("custom-umbra-raw-arithmetic",)


@dataclasses.dataclass(frozen=True)
class Directive:
    """A NOLINT directive of a line.

    Attributes:
        kind: "", "NEXTLINE", "BEGIN" or "END".
        checks: The names inside the parentheses; empty when there are none.
        reason: The text after the colon; empty when there is none.
    """

    kind: str
    checks: tuple[str, ...]
    reason: str


def directives(line: str) -> list[Directive]:
    """Returns the NOLINT directives of a line."""
    found = []
    for match in DIRECTIVE.finditer(line):
        names = match.group("checks") or ""
        found.append(
            Directive(
                kind=match.group("kind") or "",
                checks=tuple(
                    name.strip() for name in names.split(",") if name.strip()
                ),
                reason=(match.group("reason") or "").lstrip(":").strip(),
            )
        )
    return found


def applies_to(path: str) -> bool:
    """Returns whether NOLINT directives are checked in the file."""
    return sources.is_cpp(path)


def directive_errors(directive: Directive) -> list[str]:
    """Returns what is wrong with a NOLINT directive."""
    name = f"NOLINT{directive.kind}"
    if not directive.checks:
        return [f"{name} must name the suppressed checks: {name}(<check>)"]
    errors = [
        f"{name}: '{check}' is not a full check name"
        for check in directive.checks
        if not CHECK.fullmatch(check)
    ]
    errors += [
        f"{name}: '{check}' takes no NOLINT; list the exception in its query"
        " in .clang-tidy"
        for check in directive.checks
        if check in UNSUPPRESSIBLE
    ]
    if directive.kind != "END" and not directive.reason:
        errors.append(f"{name} must give a reason: {name}(<check>): <reason>")
    return errors


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates the NOLINT directives of a C++ file.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures; empty when every directive is valid.
    """
    return [
        report.Failure(RULE, error, path, number)
        for number, line in enumerate(text.splitlines(), start=1)
        for directive in directives(line)
        for error in directive_errors(directive)
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the NOLINT directives of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main("invalid NOLINT", applies_to, validate, argv)


if __name__ == "__main__":
    sys.exit(main())
