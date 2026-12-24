# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Comments and documents say what the code is, not what it was or will be.

A comment that tells how the code used to be is of no help to a reader of the
code as it is. One that tells a plan is false once the plan changes, and
nothing makes its author come back to it (CONTRIBUTING.md, Writing). History
lives in git, CHANGELOG.md and the ADRs, the records of the design decisions.
Plans live in issues and ROADMAP.md. This validator fails on:

- an issue number in a C++ or Python comment or docstring, written after
  a hash or in an issue's URL (ISSUE);
- a phrase that is almost always about the past or the future (PHRASES),
  or a marker of work left to do (MARKER), in any prose.

Text in backticks quotes code, so a document may name a marker or a phrase
in a code span. An issue number in code fails even there.

The list of phrases is short on purpose. umbra uses words such as "no
longer", "for now" and "later" for what happens as a program runs ("the
render node no longer holds the pass"). Those are present tense, so this
validator does not flag them. Review judges the rest.

``checks.prose`` reads the prose and says which files are in the rules'
scope. The records are left out too, since they may speak of the past and
the future: ``docs/adr/``, ``CHANGELOG.md`` and ``ROADMAP.md``.

A line that must keep its wording, such as a comment that quotes a message
umbra prints, is listed in ALLOWED with the reason.

Usage: python3 -m checks.tense [--staged] [--kind KIND] [--json FILE]
                               [PATH...]
"""

from collections.abc import Sequence
import re
import sys

from checks import prose
from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "tense"

# The records, which may speak of the past and the future.
RECORD_DIRS = ("docs/adr/",)
RECORD_FILES = ("CHANGELOG.md", "ROADMAP.md")

# Phrases about the code's past or future, matched whole and in any case.
PHRASES = (
    "not yet supported",
    "not supported yet",
    "not yet implemented",
    "not implemented yet",
    "will be added",
    "will be supported",
    "will support",
    "in the future",
    "in a future",
    "for the time being",
    "no longer supported",
    "previously",
    "formerly",
    "this PR",
    "this pull request",
)
PHRASE = re.compile(
    r"\b(" + "|".join(re.escape(phrase) for phrase in PHRASES) + r")\b",
    re.IGNORECASE,
)
# Markers of work left to do, in capitals only: "todo" is a word.
MARKER = re.compile(r"\b(TODO|FIXME|XXX)\b")
# An issue's number, written as one of:
# - a hash and three digits or more;
# - an issue's URL;
# - the word issue, then a hash and digits;
# - the word issue and digits, in parentheses.
# A hash after & starts an HTML entity, not an issue's number. Shorter
# numbers after a hash are a stack trace's frames. The word issue alone
# before a number may be the verb.
ISSUE = re.compile(
    r"(?<![\w&])#\d{3,}\b|\bissues/\d+\b|\b[Ii]ssue #\d+\b" r"|\([Ii]ssue \d+\)"
)

# A code span: text between runs of backticks of one length. It quotes
# code, so its words are not prose.
CODE_SPAN = re.compile(r"(`+)(.+?)\1")

# Lines that keep their wording, by file, each with the reason.
ALLOWED: dict[str, dict[str, str]] = {
    "include/umbra/render/frontend/commit/commit_warnings.h": {
        (
            '// "warning: usd: 2 volume prims not supported yet;'
            " left out (first"
        ): "quotes the warning umbra prints, which the code owns",
    },
}


def applies_to(path: str) -> bool:
    """Returns whether the file's prose is bound to the present tense."""
    if path.startswith(RECORD_DIRS) or path in RECORD_FILES:
        return False
    return prose.is_in_scope(path)


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates that a file's prose says what the code is.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        One failure per phrase, marker or issue number found.
    """
    allowed = ALLOWED.get(path, {})
    source = text.splitlines()
    failures = []
    for line in prose.prose(path, text):
        if line.number <= len(source):
            if source[line.number - 1].strip() in allowed:
                continue
        failures += line_failures(path, line, prose.is_code(path))
    return failures


def line_failures(
    path: str, line: prose.Line, is_code: bool
) -> list[report.Failure]:
    """Returns the failures of one line of prose.

    Args:
        path: The file, relative to the repository root.
        line: The line.
        is_code: Whether the file is code, in which an issue number is a
            failure too.

    Returns:
        The failures, in the order they appear on the line.
    """
    found = []
    # A code span quotes a phrase or a marker. It becomes spaces of its
    # length, so the positions still order the failures. An issue number
    # in code fails even in a span.
    text = CODE_SPAN.sub(lambda span: " " * len(span.group(0)), line.text)
    for match in PHRASE.finditer(text):
        found.append((match.start(), phrase_message(match.group(1))))
    for match in MARKER.finditer(text):
        found.append((match.start(), marker_message(match.group(1))))
    if is_code:
        for match in ISSUE.finditer(line.text):
            found.append((match.start(), issue_message(match.group(0))))
    return [
        report.Failure(RULE, message, path, line.number)
        for _, message in sorted(found)
    ]


def phrase_message(phrase: str) -> str:
    """Returns the message for a phrase about the past or the future."""
    return (
        f"'{phrase}' tells the past or the future: say what the code is"
        " (CONTRIBUTING.md, Writing)"
    )


def marker_message(marker: str) -> str:
    """Returns the message for a marker of work left to do."""
    return (
        f"'{marker}' marks work left to do: open an issue for it, and say"
        " what the code is (CONTRIBUTING.md, Writing)"
    )


def issue_message(issue: str) -> str:
    """Returns the message for an issue number in code."""
    return (
        f"issue number '{issue}' in code: the issue tracker holds plans;"
        " say what the code is (CONTRIBUTING.md, Writing)"
    )


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the tense of the prose of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main(
        "prose about the past or the future", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
