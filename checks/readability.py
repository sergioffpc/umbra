# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Reports how long the sentences of the comments and documents are.

Long sentences are the main thing that makes umbra's prose hard to read
(docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md). The
rules aim for 20 words or fewer a sentence, and none over 30
(CONTRIBUTING.md, Writing). This report shows where the prose stands. It
never fails: review applies the limit.

How it measures:

1. It reads the prose of each C++, Python and Markdown file with
   ``checks.prose``.
2. It joins the lines into paragraphs. A blank line or a list item starts
   a new one. A heading or a table's row ends one and is left out. In a
   comment, an indented block after a blank line is a formula or a
   diagram, and is left out.
3. It splits each paragraph into sentences after a ``.``, ``!`` or ``?``
   followed by a space and a letter, a digit or a quote. Sentences may
   open in lowercase, as with "umbra". It does not split after common
   abbreviations, such as "e.g." and "et al.".
4. It counts the words of each sentence: the pieces between spaces that hold
   a letter or a digit. A lone ``=`` or ``—`` is no word.

It prints one row per group, then the files with the most sentences over 30
words. A group is a module (its headers, sources and tests together), an app,
or a directory of documents.

The files out of the rules' scope are left out (``prose.is_in_scope``).

Usage: python3 -m checks.readability [--files N|all] [PATH...]
"""

import argparse
from collections.abc import Iterable, Sequence
import dataclasses
import posixpath
import re
import sys

from checks import prose
from checks import sources

# A sentence over this many words breaks the rule (CONTRIBUTING.md, Writing).
LIMIT = 30
# A sentence over this many words is very long.
VERY_LONG = 50

# The modules whose headers, sources and tests are grouped under the
# module's name.
MODULE_ROOTS = ("include/umbra/", "src/", "tests/", "benchmarks/")
# The value of --files that lists every file.
ALL = "all"
# The tests of the umbra app, which group with the app.
APP_TESTS = "tests/umbra/"

# A list item's marker: -, * or +, or a number or a letter and a dot or a
# parenthesis.
LIST_ITEM = re.compile(r"^\s*(?:[-*+]|\d+[.)]|[a-z][.)])\s+")
# Abbreviations whose dot ends no sentence.
ABBREVIATIONS = re.compile(
    r"\b(?:e\.g|i\.e|et al|etc|eq|Eq|eqs|Eqs|fig|Fig|sec|Sec|vs|cf|ch|Ch"
    r"|approx|resp|no|No)\.$"
)
# Where a sentence may end: a ., ! or ?, maybe closing a quote or a
# parenthesis, before a space and what can open a sentence.
SENTENCE_END = re.compile(r"(?<=[.!?])[\"')\]]*\s+(?=[A-Za-z0-9`\"'(*_\[])")
# A word: a piece between spaces that holds a letter or a digit.
WORD = re.compile(r"\w")


def applies_to(path: str) -> bool:
    """Returns whether the report reads the file."""
    return prose.is_in_scope(path)


def paragraphs(path: str, lines: Sequence[prose.Line]) -> list[str]:
    """Joins lines of prose into paragraphs.

    Args:
        path: The file, which says whether the lines are comments.
        lines: The lines, in order.

    Returns:
        The paragraphs, each as one string, without list markers.
    """
    found: list[list[str]] = []
    current: list[str] = []
    previous = 0
    in_block = False
    for line in lines:
        text = line.text.rstrip()
        if prose.is_markdown(path) and not prose.is_running_text(text):
            text = ""
        gap = line.number != previous + 1
        previous = line.number
        if not text.strip() or gap:
            _close(found, current)
            current = []
            in_block = False
            if not text.strip():
                continue
        if prose.is_code(path) and not current and text.startswith("  "):
            in_block = True
        if in_block:
            continue
        if LIST_ITEM.match(text):
            _close(found, current)
            current = []
        current.append(LIST_ITEM.sub("", text, count=1).strip())
    _close(found, current)
    return [" ".join(paragraph) for paragraph in found]


def _close(found: list[list[str]], current: list[str]) -> None:
    """Adds a paragraph to those found, when it holds any text."""
    if current:
        found.append(current)


def sentences(paragraph: str) -> list[str]:
    """Splits a paragraph into sentences.

    Args:
        paragraph: The paragraph, on one line.

    Returns:
        The sentences, in order. A dot after an abbreviation ends none.
    """
    found = []
    start = 0
    for match in SENTENCE_END.finditer(paragraph):
        head = paragraph[start : match.start()].rstrip("\"')]")
        if ABBREVIATIONS.search(head):
            continue
        found.append(paragraph[start : match.start()].strip())
        start = match.end()
    found.append(paragraph[start:].strip())
    return [sentence for sentence in found if sentence]


def words(sentence: str) -> int:
    """Returns how many words a sentence has."""
    return sum(1 for piece in sentence.split() if WORD.search(piece))


@dataclasses.dataclass
class Tally:
    """The lengths of the sentences of a file or a group.

    Attributes:
        lengths: The words of each sentence.
    """

    lengths: list[int] = dataclasses.field(default_factory=list)

    @property
    def mean(self) -> float:
        """The mean words a sentence; 0 for no sentence."""
        return sum(self.lengths) / len(self.lengths) if self.lengths else 0.0

    def over(self, limit: int) -> int:
        """Returns how many sentences have more words than limit."""
        return sum(1 for length in self.lengths if length > limit)


def tally(path: str, text: str) -> Tally:
    """Measures the sentences of a file.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The length of every sentence of the file's prose. Sentences of two
        words or fewer are left out: they are labels, not sentences.
    """
    found = Tally()
    for paragraph in paragraphs(path, prose.prose(path, text)):
        for sentence in sentences(paragraph):
            length = words(sentence)
            if length > 2:
                found.lengths.append(length)
    return found


def group(path: str) -> str:
    """Returns the group a file is reported in.

    Args:
        path: The file, relative to the repository root.

    Returns:
        One of:

        - the module, for its headers, sources, tests and benchmarks;
        - the app, for an app;
        - the ADRs together;
        - otherwise the file's directory, or "(root)" for a file at the root.
    """
    if path.startswith(APP_TESTS):
        return "apps/umbra"
    for root in MODULE_ROOTS:
        if path.startswith(root):
            rest = path[len(root) :]
            if "/" in rest:
                return rest.split("/", 1)[0]
            return root.split("/", maxsplit=1)[0]
    parts = path.split("/")
    if parts[0] == "apps" and len(parts) > 2:
        return "/".join(parts[:2])
    directory = posixpath.dirname(path)
    return directory or "(root)"


def measure(paths: Iterable[str]) -> dict[str, Tally]:
    """Measures the sentences of files.

    Args:
        paths: The files, relative to the repository root.

    Returns:
        The tally of each file the report reads, by path.
    """
    return {
        path: tally(path, sources.read_working_tree(path))
        for path in paths
        if applies_to(path)
    }


def by_group(files: dict[str, Tally]) -> dict[str, Tally]:
    """Adds up the tallies of files by their group."""
    groups: dict[str, Tally] = {}
    for path, found in files.items():
        groups.setdefault(group(path), Tally()).lengths.extend(found.lengths)
    return groups


def row(name: str, found: Tally, width: int) -> str:
    """Returns one row of the report's table.

    Args:
        name: The group or the file.
        found: Its tally.
        width: The width of the name's column.

    Returns:
        The row: the name, the sentences, their mean words, and how many
        are over LIMIT and over VERY_LONG words, as counts and shares.
    """
    count = len(found.lengths)
    over, very = found.over(LIMIT), found.over(VERY_LONG)
    over_share = 100.0 * over / count if count else 0.0
    very_share = 100.0 * very / count if count else 0.0
    return (
        f"{name:<{width}} {count:>9} {found.mean:>6.1f}"
        f" {over:>6} {over_share:>4.0f}% {very:>6} {very_share:>4.0f}%"
    )


def render(files: dict[str, Tally], worst: int | None) -> str:
    """Returns the report: a row per group, the total, and the worst files.

    Args:
        files: The tally of each file, by path.
        worst: How many files to list, those with the most sentences over
            LIMIT words; None for every file.

    Returns:
        The report, as lines of text.
    """
    groups = by_group(files)
    ranked = sorted(
        files.items(), key=lambda item: (-item[1].over(LIMIT), item[0])
    )
    if worst is not None:
        ranked = [item for item in ranked[:worst] if item[1].over(LIMIT)]
    width = max(len(name) for name in [*groups, *dict(ranked), "group"])
    over, very = f">{LIMIT}", f">{VERY_LONG}"
    lines = [
        "group".ljust(width)
        + f" {"sentences":>9} {"mean":>6} {over:>6} {"":>5} {very:>6}"
    ]
    for name in sorted(groups):
        lines.append(row(name, groups[name], width))
    total = Tally([n for found in files.values() for n in found.lengths])
    lines.append(row("total", total, width))
    if ranked:
        lines += ["", f"files, those with most sentences over {LIMIT} first:"]
        lines += [row(path, found, width) for path, found in ranked]
    return "\n".join(lines)


def file_count(given: str) -> int | None:
    """Parses --files: a number of files, or None for all of them."""
    return None if given == ALL else int(given)


def main(argv: Sequence[str] | None = None) -> int:
    """Prints the report for the given files, or every tracked file.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        0: the report never fails.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--files",
        type=file_count,
        default=10,
        metavar="N",
        help="list the N files with the most long sentences, or every file"
        " with all (default: 10)",
    )
    parser.add_argument(
        "paths",
        nargs="*",
        metavar="PATH",
        help="file relative to the repository root (default: all)",
    )
    args = parser.parse_args(argv)
    print(render(measure(args.paths or sources.tracked()), args.files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
