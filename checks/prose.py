# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The prose of a file: the text people read, apart from the code.

Two checks need prose and code apart. The tense check (``checks.tense``) reads
the prose. The comment-only guard (``checks.comment_only``) reads a C++ file's
code with the comments removed. This module cuts a file in two for them.

What is prose depends on the kind of file:

- C++: its comments;
- Python: its comments and its docstrings, the strings that open a module, a
  class or a function;
- Markdown: its text, headings and tables included. Code blocks, HTML
  comments, link definitions and the front matter are left out.

A search for ``//`` does not find the comments of a C++ file, because a string
may hold one, as "https://..." does. So the module walks the text from its
start, and knows at each place whether it is in a comment, a string or code.

Each line of prose keeps its line number in the file, so a check can point at
it.

Helper module: it has no entry point.
"""

import ast
import io
import re
import tokenize
from typing import NamedTuple

from checks import sources


class Line(NamedTuple):
    """One line of prose.

    Attributes:
        number: The line's number in the file, from 1.
        text: The prose on that line, without the comment's marker.
    """

    number: int
    text: str


class CppSplit(NamedTuple):
    """A C++ file cut into its comments and its code.

    Attributes:
        comments: The text of each comment line, in order.
        code: The file with every comment replaced by a space. The line
            breaks of a ``/* */`` comment stay, so the lines of the code keep
            their numbers.
    """

    comments: list[Line]
    code: str


# A raw string literal's opening: R"delimiter(, with an optional prefix.
RAW_OPEN = re.compile(r'(?:u8|u|U|L)?R"([^ ()\\\t\n]{0,16})\(')


def split_cpp(text: str) -> CppSplit:
    """Cuts C++ source into its comments and its code.

    The scan walks the text once. It skips string and character literals,
    raw strings included, so a ``//`` inside a string is not a comment.

    Args:
        text: The content of the file.

    Returns:
        The comment lines and the code. A ``//`` comment gives one line. A
        ``/* */`` comment gives one line per line it spans.
    """
    comments: list[Line] = []
    code: list[str] = []
    index, line = 0, 1
    while index < len(text):
        end = _cpp_token_end(text, index)
        token = text[index:end]
        if token.startswith("//"):
            comments.append(Line(line, _strip_marker(token[2:])))
            code.append(" ")
        elif token.startswith("/*"):
            for offset, part in enumerate(token[2:-2].split("\n")):
                comments.append(Line(line + offset, _strip_block(part)))
            code.append(" " + "\n" * token.count("\n"))
        else:
            code.append(token)
        line += token.count("\n")
        index = end
    return CppSplit(comments, "".join(code))


def _cpp_token_end(text: str, start: int) -> int:
    """Returns where the comment, literal or code character at start ends.

    Args:
        text: The C++ source.
        start: Where the token starts.

    Returns:
        The index just past the token. Plain code is one character long.
    """
    if text.startswith("//", start):
        end = text.find("\n", start)
        return len(text) if end < 0 else end
    if text.startswith("/*", start):
        end = text.find("*/", start + 2)
        return len(text) if end < 0 else end + 2
    raw = RAW_OPEN.match(text, start)
    if raw is not None and _starts_literal(text, start):
        close = text.find(")" + raw.group(1) + '"', raw.end())
        return len(text) if close < 0 else close + len(raw.group(1)) + 2
    if text[start] in "\"'" and _starts_literal(text, start):
        return _quoted_end(text, start)
    return start + 1


def _starts_literal(text: str, start: int) -> bool:
    """Returns whether a literal can start at start.

    A quote inside a number is a digit separator, as in ``1'000`` or
    ``0xFF'FF``. A number starts with a digit. A literal's prefix, as in
    ``u8'a'``, does not.
    """
    word = start
    while word > 0 and (text[word - 1].isalnum() or text[word - 1] in "'."):
        word -= 1
    return not text[word:start][:1].isdigit()


def _quoted_end(text: str, start: int) -> int:
    """Returns the index just past a quoted literal that opens at start."""
    quote = text[start]
    index = start + 1
    while index < len(text) and text[index] not in (quote, "\n"):
        index += 2 if text[index] == "\\" else 1
    return min(index + 1, len(text))


def _strip_marker(text: str) -> str:
    """Returns a ``//`` comment's text without its one leading space.

    Further spaces stay: they mark a formula, a diagram or a list item's
    continuation.
    """
    return text[1:] if text.startswith(" ") else text


def _strip_block(text: str) -> str:
    """Returns a line of a ``/* */`` comment without its leading ``*``."""
    stripped = text.strip()
    return stripped[1:].strip() if stripped.startswith("*") else stripped


def python_prose(text: str) -> list[Line]:
    """Returns the comments and the docstrings of a Python file.

    The first line, when it is a ``#!`` line, is not prose.

    Args:
        text: The content of the file.

    Returns:
        The lines, in order of their numbers. A file that does not parse
        gives only the comments the tokenizer reaches.
    """
    lines = _python_comments(text) + _python_docstrings(text)
    return sorted(lines)


def _python_comments(text: str) -> list[Line]:
    """Returns the ``#`` comments of a Python file."""
    lines = []
    try:
        for token in tokenize.generate_tokens(io.StringIO(text).readline):
            if token.type != tokenize.COMMENT:
                continue
            if token.start[0] == 1 and token.string.startswith("#!"):
                continue
            lines.append(Line(token.start[0], token.string[1:].strip()))
    except (tokenize.TokenError, SyntaxError):
        pass
    return lines


# A string literal's prefix and opening quotes, or its closing quotes.
STRING_OPEN = re.compile(r"^[rRbBuUfF]*(\"\"\"|'''|\"|')")
STRING_CLOSE = re.compile(r"(\"\"\"|'''|\"|')$")


def _python_docstrings(text: str) -> list[Line]:
    """Returns the docstrings of a Python file's module, classes and
    functions.

    Each line is the docstring's line as the file has it, without the
    quotes, so its number is right even when the string holds an escape
    such as ``\\n``.
    """
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return []
    source = text.splitlines()
    lines = []
    for node in ast.walk(tree):
        docstring = docstring_node(node)
        if docstring is None or docstring.end_lineno is None:
            continue
        for number in range(docstring.lineno, docstring.end_lineno + 1):
            part = source[number - 1].strip()
            if number == docstring.lineno:
                part = STRING_OPEN.sub("", part)
            if number == docstring.end_lineno:
                part = STRING_CLOSE.sub("", part)
            lines.append(Line(number, part.strip()))
    return lines


def docstring_node(node: ast.AST) -> ast.Constant | None:
    """Returns the docstring of a module, class or function, if it has one.

    Args:
        node: Any node of the tree.

    Returns:
        The string constant that opens the node's body; None when the node
        has no body or its body opens with something else.
    """
    kinds = (ast.Module, ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)
    if not isinstance(node, kinds) or not node.body:
        return None
    first = node.body[0]
    if not isinstance(first, ast.Expr):
        return None
    value = first.value
    if isinstance(value, ast.Constant) and isinstance(value.value, str):
        return value
    return None


# A fenced code block's fence: three backticks or tildes or more, maybe
# indented.
FENCE = re.compile(r"^\s*(`{3,}|~{3,})")
# A link reference definition: [label]: target.
LINK_DEFINITION = re.compile(r"^\s*\[[^\]]+\]:\s")


def markdown_prose(text: str) -> list[Line]:
    """Returns the text lines of a Markdown file.

    The lines leave out a front matter block, code blocks (fenced or
    indented), HTML comments and link reference definitions. Headings and
    tables stay.

    Args:
        text: The content of the file.

    Returns:
        The lines, each as the file has it.
    """
    lines = []
    fence: str | None = None
    in_comment = False
    raw = text.splitlines()
    skip = _front_matter_length(raw)
    for number, line in enumerate(raw, start=1):
        if number <= skip:
            continue
        opened = FENCE.match(line)
        if fence is not None:
            if _closes(opened, line, fence):
                fence = None
            continue
        if opened is not None:
            fence = opened.group(1)
            continue
        if _is_indented_code(raw, number - 1):
            continue
        in_comment, line = _outside_html_comments(line, in_comment)
        if line.strip() and LINK_DEFINITION.match(line) is None:
            lines.append(Line(number, line))
    return lines


def _closes(fence: re.Match[str] | None, line: str, opening: str) -> bool:
    """Returns whether a line closes the fenced block that opening opened.

    The closing fence is of the same character, at least as long, and
    alone on its line.
    """
    if fence is None or fence.group(1)[0] != opening[0]:
        return False
    return (
        len(fence.group(1)) >= len(opening) and not line[fence.end() :].strip()
    )


def _is_indented_code(lines: list[str], index: int) -> bool:
    """Returns whether a line belongs to an indented code block.

    A code block is indented by four spaces or more, and follows a blank
    line. Above that blank line is either more of the block, or text that
    is neither indented nor a list item. Inside a list, an indented line
    continues the item.
    """
    while True:
        if not lines[index].startswith("    ") or not lines[index].strip():
            return False
        start = index
        while start > 0 and lines[start - 1].startswith("    "):
            start -= 1
        if start == 0:
            return True
        if lines[start - 1].strip():
            return False
        above = start - 1
        while above >= 0 and not lines[above].strip():
            above -= 1
        if above < 0:
            return True
        text = lines[above]
        if not text.startswith("    "):
            return not text.startswith(" ") and LIST_MARKER.match(text) is None
        index = above


def _front_matter_length(lines: list[str]) -> int:
    """Returns how many lines a ``---`` front matter block takes; 0 when
    the file has none."""
    if not lines or lines[0].strip() != "---":
        return 0
    for index in range(1, len(lines)):
        if lines[index].strip() == "---":
            return index + 1
    return 0


def _outside_html_comments(line: str, in_comment: bool) -> tuple[bool, str]:
    """Removes the parts of a line that lie inside HTML comments.

    Args:
        line: The line.
        in_comment: Whether a comment opened on an earlier line is still
            open.

    Returns:
        Whether a comment is still open at the end of the line, and the
        line without its commented parts.
    """
    kept = []
    rest = line
    while rest:
        if in_comment:
            end = rest.find("-->")
            if end < 0:
                return True, "".join(kept)
            rest = rest[end + 3 :]
            in_comment = False
            continue
        start = rest.find("<!--")
        if start < 0:
            kept.append(rest)
            break
        kept.append(rest[:start])
        rest = rest[start + 4 :]
        in_comment = True
    return in_comment, "".join(kept)


# A list item's marker: -, * or +, or a number and a dot or a parenthesis.
LIST_MARKER = re.compile(r"^\s*(?:[-*+]|\d+[.)])\s+")


# The files out of the writing rules' scope: dependencies, the Contributor
# Covenant's text, and the dated reviews written by their own skill.
OUT_OF_SCOPE_DIRS = ("third_party/", "docs/reviews/")
OUT_OF_SCOPE_FILES = ("CODE_OF_CONDUCT.md",)


def is_in_scope(path: str) -> bool:
    """Returns whether the writing rules bind a file's prose."""
    if path.startswith(OUT_OF_SCOPE_DIRS) or path in OUT_OF_SCOPE_FILES:
        return False
    return is_code(path) or is_markdown(path)


# A comment that is no prose: the license header, or a directive to a tool.
DIRECTIVE = re.compile(
    r"^\s*(?:SPDX-License-Identifier:|Copyright |NOLINT|pylint:"
    r"|clang-format |isort:|type:|noqa|pyink:)"
)


def prose(path: str, text: str) -> list[Line]:
    """Returns the prose of a file of any kind this module reads.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The lines of prose; none when the file is neither C++, Python nor
        Markdown. Comments that are a license header or a directive to a
        tool are left out.
    """
    if sources.is_cpp(path):
        lines = split_cpp(text).comments
    elif sources.is_python(path):
        lines = python_prose(text)
    elif is_markdown(path):
        return markdown_prose(text)
    else:
        return []
    return [line for line in lines if not DIRECTIVE.match(line.text)]


def is_markdown(path: str) -> bool:
    """Returns whether the file is Markdown."""
    return path.endswith(".md")


def is_code(path: str) -> bool:
    """Returns whether the file is C++ or Python, whose prose is comments."""
    return sources.is_cpp(path) or sources.is_python(path)
