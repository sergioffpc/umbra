# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The copies in CLAUDE.md match what they copy.

CLAUDE.md is the page that coding agents read before their daily work. A
person writes it by hand. To be of use at a glance, it copies facts that other
files own: CLAUDE.md owns none of what it says (CONTRIBUTING.md, Pull
requests). A copy goes wrong when its owner changes and nobody updates the
copy. This validator compares the two, and fails when they differ.

CLAUDE.md copies four things:

- The function limits of ``.clang-tidy``. The validator reads them on the line
  that names ``readability-function-size``. It fails when a limit is missing
  there, or is not the number that ``.clang-tidy`` sets.
- forge's command lines. The validator fails when forge would refuse a
  ``python3 -m forge`` command line, for a command, a flavor or an option that
  it does not have.
- The ADRs. An ADR is a record of one design decision, a file of
  ``docs/adr/``. The section ``## ADRs by module`` is an index of them. The
  validator fails when a path ``docs/adr/<file>.md`` names no ADR, when an
  entry ``NNNN *Title*`` of the index names none by its number and title, and
  when an ADR is in no entry of the index.
- The revisions of each ADR. A later ADR may revise an earlier one, and the
  earlier one then says so in its header, the text before its first ``##``
  heading. An entry of the index copies them: ``NNNN *Title*, revised by
  MMMM and PPPP``. The validator fails when an entry's note names other ADRs
  than the header does. A header names a revision in two ways:

  - The words ``revised by`` or ``revised in turn by``, followed by the paths
    of the ADRs that revise it. ``as revised by`` speaks of another ADR, and
    names none.
  - A list that ``revise this one:``, ``revise or extend this one:``,
    ``revise it:`` or ``is revised by <count> ADRs:`` opens. Each item names
    the ADRs that revise it where its first path is: that path, and the paths
    that follow it with only a comma or ``and`` between them. A path further
    on in the item names none, and neither does an item that starts with
    ``Extended by``.

The rules in prose are not checked: each names its owner in CONTRIBUTING.md.

--json FILE also writes the failures as JSON records (see ``checks.report``).

Usage: python3 -m checks.claude_md [--staged] [--json FILE]
"""

import argparse
from collections.abc import Iterator, Sequence
import contextlib
import io
import re
import shlex
import sys
from typing import NamedTuple

from checks import git
from checks import report
from checks import sources
from forge import cli

CLAUDE_MD = "CLAUDE.md"
CLANG_TIDY = ".clang-tidy"
ADR_DIR = "docs/adr/"
INDEX_HEADING = "## ADRs by module"

# An ADR's file: its number, a dash and a slug.
ADR_FILE = re.compile(r"^docs/adr/(\d{4})-[\w.-]+\.md$")
# A path to an ADR cited anywhere in CLAUDE.md.
ADR_PATH = re.compile(r"docs/adr/[\w.-]+\.md")
# An entry of the index: an ADR's number, its title in italics, and the
# numbers of the ADRs that revise it, if any.
INDEX_ENTRY = re.compile(
    r"\b(\d{4}) \*([^*]+)\*" r"(?:, revised by (\d{4}(?:(?:, | and )\d{4})*))?"
)
# The number of an ADR in its path.
ADR_NUMBER = re.compile(r"docs/adr/(\d{4})-[\w.-]+\.md")
# The paths of one or more ADRs, with only a comma or ``and`` between them.
ADR_PATHS = (
    ADR_NUMBER.pattern
    + r"(?:(?:,\s+(?:and\s+)?|\s+and\s+)"
    + ADR_NUMBER.pattern
    + r")*"
)
# A note of an ADR's header, with its whitespace collapsed, that names the
# ADRs that revise it. The first group holds their paths.
REVISED_BY = re.compile(
    r"(?<!\bas )\brevised(?: in turn)? by (" + ADR_PATHS + r")",
    re.IGNORECASE,
)
# A list of an ADR's header whose items name the ADRs that revise it. The
# first group holds the items, each from its ``- `` to its last indented
# line.
REVISIONS_LIST = re.compile(
    r"(?:revise(?:\s+or\s+extend)?\s+(?:this\s+one|it)"
    r"|is\s+revised\s+by\s+\w+\s+ADRs):[ \t]*\n(?:[ \t]*\n)*"
    r"((?:(?:- |  ).*\n?)+)"
)
# Where an item of such a list starts.
ITEM_START = re.compile(r"^- ", re.MULTILINE)
# The paths that an item names where its first path is.
ITEM_PATHS = re.compile(ADR_PATHS)
# What opens an item that adds to an ADR without revising it.
EXTENDED_BY = "Extended by"
# The first heading of an ADR after its title: where its header ends.
HEADER_END = re.compile(r"^## ", re.MULTILINE)
# The number of an ADR in a "revised by" note of the index.
INDEX_NUMBER = re.compile(r"\d{4}")
# A forge command line, in an inline code span or on a line of a code block.
FORGE_SPAN = re.compile(r"`python3 -m forge\b([^`]*)`")
FORGE_LINE = re.compile(r"^\s*python3 -m forge\b(.*)$")
# The options of .clang-tidy that hold a number, by name.
CLANG_TIDY_OPTION = re.compile(r"^\s*(readability-[\w.-]+):\s*(\d+)\s*$")


class Limit(NamedTuple):
    """A function limit, as CLAUDE.md words it and .clang-tidy sets it.

    Attributes:
        name: What it limits, for the messages.
        wording: Finds its number in CLAUDE.md, as the first group.
        option: The option of .clang-tidy that sets it.
    """

    name: str
    wording: re.Pattern[str]
    option: str


# The prefix of the .clang-tidy options that set the function size limits.
FUNCTION_SIZE = "readability-function-size."
# The rule that names this validator's failures.
RULE = "claude_md"
# What the line of CLAUDE.md that copies the function limits names. Only
# that line is read for the limits. A number of lines or parameters
# elsewhere in CLAUDE.md is not taken for a limit.
LIMITS_RULE = "readability-function-size"
LIMITS = (
    Limit(
        "lines", re.compile(r"\b(\d+) lines\b"), FUNCTION_SIZE + "LineThreshold"
    ),
    Limit(
        "statements",
        re.compile(r"\b(\d+) statements\b"),
        FUNCTION_SIZE + "StatementThreshold",
    ),
    Limit(
        "branches",
        re.compile(r"\b(\d+) branches\b"),
        FUNCTION_SIZE + "BranchThreshold",
    ),
    Limit(
        "nesting depth",
        re.compile(r"\bnesting depth (\d+)\b"),
        FUNCTION_SIZE + "NestingThreshold",
    ),
    Limit(
        "parameters",
        re.compile(r"\b(\d+) parameters\b"),
        FUNCTION_SIZE + "ParameterThreshold",
    ),
    Limit(
        "variables",
        re.compile(r"\b(\d+) variables\b"),
        FUNCTION_SIZE + "VariableThreshold",
    ),
    Limit(
        "cognitive complexity",
        re.compile(r"\bcognitive complexity (\d+)\b"),
        "readability-function-cognitive-complexity.Threshold",
    ),
)


def numbered_lines(text: str) -> Iterator[tuple[int, str]]:
    """Yields each line of a text with its number, from 1."""
    yield from enumerate(text.splitlines(), 1)


def limit_errors(claude: str, clang_tidy: str) -> list[report.Failure]:
    """Returns where CLAUDE.md's function limits differ from .clang-tidy's.

    Args:
        claude: The content of CLAUDE.md.
        clang_tidy: The content of .clang-tidy.

    Returns:
        An error for each limit CLAUDE.md misses or numbers otherwise.
    """
    options = {}
    for line in clang_tidy.splitlines():
        found = CLANG_TIDY_OPTION.match(line)
        if found:
            options[found.group(1)] = found.group(2)
    errors = []
    for limit in LIMITS:
        expected = options.get(limit.option)
        cited = [
            (number, found)
            for number, line in numbered_lines(claude)
            if LIMITS_RULE in line
            for found in limit.wording.finditer(line)
        ]
        if not cited:
            errors.append(
                report.Failure(
                    RULE,
                    f"its line that names {LIMITS_RULE} gives no limit of"
                    f" {limit.name}; {CLANG_TIDY} sets {limit.option} to"
                    f" {expected}",
                    CLAUDE_MD,
                )
            )
        errors.extend(
            report.Failure(
                RULE,
                f"'{found.group(0)}', but {CLANG_TIDY} sets {limit.option}"
                f" to {expected}",
                CLAUDE_MD,
                number,
            )
            for number, found in cited
            if found.group(1) != expected
        )
    return errors


def forge_command_lines(claude: str) -> list[tuple[int, list[str]]]:
    """Returns the forge command lines CLAUDE.md cites.

    Args:
        claude: The content of CLAUDE.md.

    Returns:
        Each command line's line number and its arguments after
        ``python3 -m forge``, split as the shell splits them, a code block's
        comment left out.
    """
    found = []
    in_block = False
    for number, line in numbered_lines(claude):
        if line.lstrip().startswith("```"):
            in_block = not in_block
            continue
        if in_block:
            command = FORGE_LINE.match(line)
            if command:
                found.append(
                    (number, shlex.split(command.group(1), comments=True))
                )
            continue
        found.extend(
            (number, shlex.split(span, comments=True))
            for span in FORGE_SPAN.findall(line)
        )
    return found


def forge_refusal(argv: list[str]) -> str | None:
    """Returns why forge refuses a command line, or None if it takes it.

    forge's own command line parses it and checks its flavors and options.
    Its execute runs nothing. Only a usage error refuses it. A flavor that
    only CI runs is still a command forge has, though its variables are not
    set here.

    Args:
        argv: The arguments after ``python3 -m forge``.
    """
    errors = io.StringIO()
    with contextlib.redirect_stderr(errors):
        with contextlib.redirect_stdout(io.StringIO()):
            try:
                cli.main(argv, execute=lambda _: 0)
            except SystemExit as status:
                if status.code:
                    lines = errors.getvalue().strip().splitlines()
                    return lines[-1] if lines else "a usage error"
    return None


def forge_errors(claude: str) -> list[report.Failure]:
    """Returns the forge command lines of CLAUDE.md that forge refuses."""
    errors = []
    for number, argv in forge_command_lines(claude):
        refusal = forge_refusal(argv)
        if refusal is not None:
            cited = shlex.join(["python3", "-m", "forge", *argv])
            errors.append(
                report.Failure(RULE, f"'{cited}': {refusal}", CLAUDE_MD, number)
            )
    return errors


def adr_titles(
    paths: Sequence[str], read: sources.Reader
) -> dict[str, tuple[str, str]]:
    """Returns the ADRs, by path.

    Args:
        paths: The files of docs/adr/, relative to the repository root.
        read: Reads the content of a file.

    Returns:
        Each ADR's number and title (its first line without the ``#``).
    """
    titles = {}
    for path in paths:
        found = ADR_FILE.match(path)
        if found:
            first = next(iter(read(path).splitlines()), "")
            titles[path] = (found.group(1), first.lstrip("#").strip())
    return titles


def header_revisers(adr: str) -> frozenset[str]:
    """Returns the numbers of the ADRs that an ADR's header says revise it.

    Args:
        adr: The content of the ADR.
    """
    heading = HEADER_END.search(adr)
    header = adr[: heading.start()] if heading else adr
    found = set()
    for note in REVISED_BY.finditer(" ".join(header.split())):
        found.update(ADR_NUMBER.findall(note.group(1)))
    for listed in REVISIONS_LIST.finditer(header):
        for item in ITEM_START.split(listed.group(1)):
            named = ITEM_PATHS.search(item)
            if named and not item.startswith(EXTENDED_BY):
                found.update(ADR_NUMBER.findall(named.group(0)))
    return frozenset(found)


def adr_revisers(
    titles: dict[str, tuple[str, str]], read: sources.Reader
) -> dict[str, frozenset[str]]:
    """Returns the ADRs that revise each ADR, by the number of the revised.

    Args:
        titles: The ADRs, by path (adr_titles).
        read: Reads the content of a file.

    Returns:
        For each ADR's number, the numbers of the ADRs that its header says
        revise it.
    """
    return {
        number: header_revisers(read(path))
        for path, (number, _) in titles.items()
    }


def listed_numbers(numbers: frozenset[str]) -> str:
    """Returns ADR numbers as an entry of the index lists them.

    Args:
        numbers: The numbers, in any order.

    Returns:
        ``0078``, ``0078 and 0088``, ``0078, 0088 and 0092``, or ``no ADR``.
    """
    ordered = sorted(numbers)
    if not ordered:
        return "no ADR"
    if len(ordered) == 1:
        return ordered[0]
    leading = ", ".join(ordered[:-1])
    return f"{leading} and {ordered[-1]}"


def revision_errors(
    claude: str, revisers: dict[str, frozenset[str]]
) -> list[report.Failure]:
    """Returns the entries of the index whose revisions differ from the ADR's.

    Args:
        claude: The content of CLAUDE.md.
        revisers: The ADRs that revise each ADR, by the number of the revised.

    Returns:
        An error for each entry of the index that says an ADR is revised by
        other ADRs than its header names. An entry of no ADR gives none here.
    """
    errors = []
    for number, line in index_section(claude):
        for entry in INDEX_ENTRY.finditer(line):
            named = revisers.get(entry.group(1))
            cited = frozenset(INDEX_NUMBER.findall(entry.group(3) or ""))
            if named is not None and cited != named:
                errors.append(
                    report.Failure(
                        RULE,
                        f"ADR {entry.group(1)} *{entry.group(2).strip()}* is"
                        f" revised by {listed_numbers(named)}, as its"
                        f" header says; the entry says"
                        f" {listed_numbers(cited)}",
                        CLAUDE_MD,
                        number,
                    )
                )
    return errors


def index_section(claude: str) -> list[tuple[int, str]]:
    """Returns the numbered lines of the index of the ADRs by module."""
    lines = []
    inside = False
    for number, line in numbered_lines(claude):
        if line.startswith("## "):
            inside = line.strip() == INDEX_HEADING
            continue
        if inside:
            lines.append((number, line))
    return lines


def adr_errors(
    claude: str, titles: dict[str, tuple[str, str]]
) -> list[report.Failure]:
    """Returns the ADRs CLAUDE.md cites wrongly or leaves out of the index.

    Args:
        claude: The content of CLAUDE.md.
        titles: Each ADR's number and title, by path.

    Returns:
        An error for each path that names no ADR, each index entry that
        names no ADR by its number and title, and each ADR in no entry.
    """
    errors = [
        report.Failure(RULE, f"{path} is no ADR", CLAUDE_MD, number)
        for number, line in numbered_lines(claude)
        for path in ADR_PATH.findall(line)
        if path not in titles
    ]
    section = index_section(claude)
    if not section:
        errors.append(
            report.Failure(RULE, f"has no section '{INDEX_HEADING}'", CLAUDE_MD)
        )
    known = set(titles.values())
    indexed = set()
    for number, line in section:
        for entry in INDEX_ENTRY.finditer(line):
            cited = (entry.group(1), entry.group(2).strip())
            indexed.add(cited)
            if cited not in known:
                errors.append(
                    report.Failure(
                        RULE,
                        f"ADR {cited[0]} *{cited[1]}* names no ADR of"
                        f" {ADR_DIR} by its number and title",
                        CLAUDE_MD,
                        number,
                    )
                )
    errors.extend(
        report.Failure(
            RULE,
            f"ADR {adr[0]} *{adr[1]}* is in no entry of the index of"
            f" {CLAUDE_MD} ('{INDEX_HEADING}')",
            path,
        )
        for path, adr in sorted(titles.items())
        if adr not in indexed
    )
    return errors


def adr_paths(staged: bool) -> list[str]:
    """Returns the files of docs/adr/ in the index, or in the working tree.

    Args:
        staged: Whether to list the index's files; otherwise the tracked
            files that are in the working tree.
    """
    listed = [
        path
        for path in git.run("ls-files", "-z", "--", ADR_DIR).split("\0")
        if path
    ]
    if staged:
        return listed
    return [path for path in listed if (git.REPO_ROOT / path).is_file()]


def run(read: sources.Reader, paths: Sequence[str]) -> int:
    """Checks CLAUDE.md against what it copies.

    Args:
        read: Reads the content of a file.
        paths: The files of docs/adr/.

    Returns:
        The process exit status: 0 when every copy is true, 1 otherwise.
    """
    claude = read(CLAUDE_MD)
    titles = adr_titles(paths, read)
    errors = [
        *limit_errors(claude, read(CLANG_TIDY)),
        *forge_errors(claude),
        *adr_errors(claude, titles),
        *revision_errors(claude, adr_revisers(titles, read)),
    ]
    return report.fail(f"{CLAUDE_MD} differs from what it copies", errors)


def main(argv: Sequence[str] | None = None) -> int:
    """Checks CLAUDE.md, in the working tree or with --staged in the index.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every copy is true, 1 otherwise.
    """
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--staged",
        action="store_true",
        help="check the staged content of CLAUDE.md and what it copies",
    )
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    read: sources.Reader = (
        sources.read_staged if args.staged else sources.read_working_tree
    )
    with report.json_records(args.json):
        return run(read, adr_paths(args.staged))


if __name__ == "__main__":
    sys.exit(main())
