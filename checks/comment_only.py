# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A change to comments and documents changes no code.

A pull request that rewrites prose should not change what the program does.
This guard proves it. It compares HEAD with its merge base with a base
commit, as a pull request's diff does. For each file changed:

- C++: the tokens of the code are the same before and after, once the
  comments are removed (``checks.prose``). Spaces and line breaks between
  tokens do not count, so a comment that reflows the code around it
  passes. Operators of several characters, such as ``--``, are one token.
  A preprocessor directive is one token, its spaces collapsed, since a
  line break ends it and a space after a macro's name changes it.
- Python: the syntax tree is the same before and after, once the
  docstrings are removed. The tree holds no comments.
- Markdown: anything goes, since it is prose.
- Any other file, or a C++ or Python file added, deleted or renamed: the
  guard fails, since that is a change to code.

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
        path: The file, which says whether it is C++ or Python.
        before: The content at the base.
        after: The content at HEAD.

    Returns:
        Whether they differ only in comments, docstrings and spacing.
    """
    if sources.is_cpp(path):
        return cpp_tokens(before) == cpp_tokens(after)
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
    if not prose.is_code(path):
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
