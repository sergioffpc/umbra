# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A change to comments and documents changes no code.

A pull request that rewrites prose should not change what the program does.
Such a pull request is long, and one changed line of code among thousands of
changed comments is easy to miss. This guard looks for that line. It takes
each file before and after the change, removes the comments from both, and
compares what is left.

Before and after. The guard compares commits, as a pull request's diff does,
and does not see what is not committed. HEAD is the last commit of the branch.
The base is the branch it goes into. Both may have moved on since they parted:

  A ─── B ─── C        the base, origin/develop
  └──── D ─── E        HEAD

A is their merge base, the last commit that both hold. The guard compares A
with E. So B and C, which others wrote, do not count as changes.

What is compared, for each file changed:

- C++: the tokens of the code, once the comments are removed
  (``checks.prose``). A token is the smallest piece the compiler reads: a
  name, a number, a string or an operator. An operator of several characters,
  such as ``--``, is one token. Spaces and line breaks between tokens do not
  count, so a comment that reflows the code around it passes. A preprocessor
  directive is one token whole, each run of its spaces made one space. There,
  a line break ends the directive, and a space after a macro's name changes
  it.
- Python: the syntax tree, once the docstrings are removed. The tree is what
  Python makes of the code before it runs it, and holds no comments.
- CMake, a CMakeLists.txt or a module: the code, once the line and bracket
  comments are removed. Each run of spaces and line breaks counts as one
  space, outside quoted and bracket arguments, which stay as they are.
- Markdown: nothing. It is prose, so any change passes.
- Any other file: the guard cannot tell its comments from its code, so any
  change fails. So does a C++, Python or CMake file added, deleted or
  renamed.

What the guard does not see. Some comments are instructions to a tool, such as
a NOLINT or a ``pylint:`` line. Some docstrings are printed by the program as
its help. Both count as prose here, and a change to them passes.

Documentation pull requests run it (CONTRIBUTING.md, Writing). It is not
part of ``forge lint``'s default checks, since most pull requests change
code on purpose.

Usage: python3 -m checks.comment_only [--since BASE] [--json FILE]
"""

import argparse
import ast
from collections.abc import Sequence
import re
import sys

from checks import git
from checks import prose
from checks import report
from checks import sources

# The rule that names this guard's failures.
RULE = "comment_only"
# The commit the guard compares HEAD with, by default: the branch pull
# requests target, as the remote has it.
DEFAULT_BASE = "origin/develop"
# Files that are prose whatever they say. A .txt file may be code, as
# CMakeLists.txt is, so it is not one of them.
PROSE_SUFFIXES = (".md",)

# A C++ token is one of these, in order:
# - a preprocessor directive, with its continued lines;
# - a raw string, or a string or character literal;
# - a word or a number;
# - an operator of several characters, or one character of punctuation.
CPP_TOKEN = re.compile(
    r"^[ \t]*#(?:\\\n|[^\n])*"
    r'|(?:u8|u|U|L)?R"([^ ()\\\t\n]{0,16})\((?:.|\n)*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\''
    r"|\w+"
    r"|->\*|<<=|>>=|<=>|\.\.\.|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||::"
    r"|\+=|-=|\*=|/=|%=|&=|\|=|\^=|##|\.\*"
    r"|[^\s\w]",
    re.MULTILINE,
)


# A part of CMake code is one of these, in order:
# - a bracket comment, #[[...]] with any count of = between the brackets;
# - a line comment, which ends at the line's end;
# - a bracket argument, [[...]] likewise, or a quoted argument, which may
#   span lines, or an escaped character, such as \#;
# - a run of spaces and line breaks;
# - a run of any other characters, or one character that starts none of the
#   others.
CMAKE_PART = re.compile(
    r"(?P<comment>#\[(?P<comment_level>=*)\[.*?\](?P=comment_level)\]"
    r"|#[^\n]*)"
    r"|(?P<argument>\[(?P<argument_level>=*)\[.*?\](?P=argument_level)\]"
    r'|"(?:\\.|[^"\\])*"|\\.)'
    r"|(?P<space>\s+)"
    r'|[^\s#"\[\\]+|.',
    re.DOTALL,
)


def cmake_code(text: str) -> str:
    """Returns CMake code without its comments, its spacing made one space.

    Args:
        text: The content of a CMakeLists.txt or a CMake module.

    Returns:
        The code. A comment and each run of spaces and line breaks between
        arguments count as one space. Quoted and bracket arguments stay as
        they are.
    """
    parts = []
    for part in CMAKE_PART.finditer(text):
        if part.group("comment") is not None or part.group("space"):
            if parts and parts[-1] != " ":
                parts.append(" ")
        else:
            parts.append(part.group(0))
    return "".join(parts).strip()


def is_code(path: str) -> bool:
    """Returns whether the guard reads the file's code: C++, Python or
    CMake."""
    return prose.is_code(path) or sources.is_cmake(path)


def cpp_tokens(text: str) -> list[str]:
    """Returns the tokens of C++ code, without its comments.

    Args:
        text: The content of a C++ file.

    Returns:
        The tokens, in order. Spaces and line breaks separate them and are
        not tokens.
    """
    code = prose.split_cpp(text).code
    return [_normal(token.group(0)) for token in CPP_TOKEN.finditer(code)]


def _normal(token: str) -> str:
    """Returns a token as the comparison sees it: a directive with each run
    of spaces as one space, any other token as it is."""
    if token.lstrip().startswith("#"):
        return " ".join(token.split())
    return token


def python_tree(text: str) -> str:
    """Returns a Python file's syntax tree, without its docstrings.

    Args:
        text: The content of a Python file.

    Returns:
        The tree, dumped without line numbers. A file that does not parse
        gives its text, so that any change to it counts.
    """
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return text
    for node in ast.walk(tree):
        if prose.docstring_node(node) is not None:
            node.body = node.body[1:] or [ast.Pass()]
    return ast.dump(tree, include_attributes=False)


def is_prose_file(path: str) -> bool:
    """Returns whether a file is prose, which may change freely."""
    return path.endswith(PROSE_SUFFIXES)


def same_code(path: str, before: str, after: str) -> bool:
    """Returns whether two versions of a code file hold the same code.

    Args:
        path: The file, which says whether it is C++, Python or CMake.
        before: The content at the base.
        after: The content at HEAD.

    Returns:
        Whether they differ only in comments, docstrings and spacing.
    """
    if sources.is_cpp(path):
        return cpp_tokens(before) == cpp_tokens(after)
    if sources.is_cmake(path):
        return cmake_code(before) == cmake_code(after)
    return python_tree(before) == python_tree(after)


def check_file(base: str, status: str, path: str) -> list[report.Failure]:
    """Checks one changed file.

    Args:
        base: The base commit.
        status: git's status letter for the file: A, D, M or another.
        path: The file, relative to the repository root.

    Returns:
        A failure when the file's code changed; none otherwise.
    """
    if is_prose_file(path):
        return []
    if not is_code(path):
        message = "not prose: a documentation change changes no such file"
        return [report.Failure(RULE, message, path)]
    if status != "M":
        message = "added or deleted: a documentation change changes no code"
        return [report.Failure(RULE, message, path)]
    before = git.run("show", f"{base}:{path}")
    after = git.run("show", f"HEAD:{path}")
    if same_code(path, before, after):
        return []
    message = "its code changed, not only its comments or docstrings"
    return [report.Failure(RULE, message, path)]


def changed_files(base: str) -> list[tuple[str, str]]:
    """Returns the files changed between a commit and HEAD.

    Args:
        base: The commit.

    Returns:
        Each file's status letter and path, renames counted as a deletion
        and an addition.
    """
    output = git.run(
        "diff", "--name-status", "-z", "--no-renames", base, "HEAD"
    )
    fields = [field for field in output.split("\0") if field]
    return list(zip(fields[0::2], fields[1::2]))


def run(base: str) -> int:
    """Checks every file changed since HEAD's merge base with a commit.

    Args:
        base: The commit, such as the branch a pull request targets.

    Returns:
        The process exit status: 0 when no code changed, 1 otherwise.
    """
    merge_base = git.run("merge-base", base, "HEAD").strip()
    failures = [
        failure
        for status, path in changed_files(merge_base)
        for failure in check_file(merge_base, status, path)
    ]
    return report.fail("code changed in a documentation change", failures)


def main(argv: Sequence[str] | None = None) -> int:
    """Checks the changes since the given commit.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when no code changed, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--since",
        metavar="BASE",
        default=DEFAULT_BASE,
        help=f"compare HEAD with BASE (default: {DEFAULT_BASE})",
    )
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    with report.json_records(args.json):
        return run(args.since)


if __name__ == "__main__":
    sys.exit(main())
