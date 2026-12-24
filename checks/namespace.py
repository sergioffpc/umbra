# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The namespace matches the directory.

A reader who sees ``umbra::base::core::Build`` should know where to find it.
So the C++ files of a module declare their code in the module's namespace, and
the namespace spells the module's directory:

  src/base/core/build.cc   declares   umbra::base::core

A module's directory is its group's and its own, under include/umbra/, src/,
tests/ and benchmarks/:

- <group>/<module>/: umbra::<group>::<module>, as umbra::base::core for
  src/base/core/;
- render/frontend/<module>/ and render/backend/<module>/:
  umbra::render::frontend::<module> and umbra::render::backend::<module>;
- base/bridge/<dependency>/: umbra::base::bridge::<dependency>;
- a directory outside the groups, as movie/ or tests/end_to_end/:
  umbra::<directory>.

The validator looks at the named namespaces that a file opens at file scope,
which are inside no other named namespace. Each must be the module's, or one
nested in it. Anonymous namespaces are allowed. Files outside a module
directory (apps/, fuzz/, tests/main.cc, benchmarks/main.cc) are not checked.

Usage: python3 -m checks.namespace [--staged] [--kind KIND] [--json FILE]
                                   [PATH...]
"""

from collections.abc import Sequence
import pathlib
import re
import sys

from checks import report
from checks import sources

# The rule that names this validator's failures.
RULE = "namespace"

MODULE_TREES = (("include", "umbra"), ("src",), ("tests",), ("benchmarks",))
# The groups of modules, by the directories that lead to them. A group's
# modules are the directories right under it. The longest match holds:
# base/bridge/usd is a module of the bridges, not of base.
GROUPS = (
    ("base", "bridge"),
    ("render", "backend"),
    ("render", "frontend"),
    ("base",),
    ("contract",),
    ("coordinator",),
    ("device",),
    ("network",),
)
# Comments, string and character literals, and preprocessor lines. The
# validator blanks them out before it reads the namespaces and braces.
NOISE = re.compile(
    r"//[^\n]*"
    r"|/\*.*?\*/"
    r'|R"(?P<delimiter>[^(\s]*)\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|(?<!\w)'(?:\\.|[^'\\\n])+'"
    r"|^[ \t]*#(?:\\\n|[^\n])*",
    re.DOTALL | re.MULTILINE,
)
# A namespace definition or alias, or a brace.
TOKEN = re.compile(
    r"\b(?:inline\s+)?namespace\b(?P<name>[\s\w:]*?)\s*(?P<open>[{=])|[{}]"
)


def expected_namespace(path: str) -> str | None:
    """Returns the namespace of the module a file belongs to, if any.

    Args:
        path: The file, relative to the repository root.

    Returns:
        For example ``"umbra::base::core"`` for src/base/core/version.cc, or
        None when the file is not in a module directory.
    """
    parts = pathlib.PurePosixPath(path).parts
    for tree in MODULE_TREES:
        if parts[: len(tree)] != tree:
            continue
        directories = parts[len(tree) : -1]
        group = next(
            (group for group in GROUPS if directories[: len(group)] == group),
            (),
        )
        module = directories[: len(group) + 1]
        if len(module) <= len(group):
            return None
        return "::".join(("umbra",) + module)
    return None


def blank(match: re.Match[str]) -> str:
    """Replaces a match with spaces, keeping its newlines."""
    return re.sub(r"[^\n]", " ", match.group())


def file_scope_namespaces(text: str) -> list[tuple[int, str]]:
    """Returns the named namespaces a C++ file opens at file scope.

    Args:
        text: The content of the file.

    Returns:
        The line number and qualified name (``inline`` dropped) of each
        named namespace definition that no other named namespace encloses.
    """
    code = NOISE.sub(blank, text)
    found = []
    # One entry per open brace: whether it opened a named namespace.
    braces: list[bool] = []
    for token in TOKEN.finditer(code):
        if token.group() == "}":
            if braces:
                braces.pop()
        elif token.group("open") == "{":
            name = re.sub(r"\binline\b|\s", "", token.group("name"))
            if name and not any(braces):
                found.append((code.count("\n", 0, token.start()) + 1, name))
            braces.append(bool(name))
        elif token.group() == "{":
            braces.append(False)
    return found


def applies_to(path: str) -> bool:
    """Returns whether the file's namespaces are checked."""
    return sources.is_cpp(path) and expected_namespace(path) is not None


def validate(path: str, text: str) -> list[report.Failure]:
    """Validates the namespaces of a C++ file against its directory.

    Args:
        path: The file, relative to the repository root.
        text: The content of the file.

    Returns:
        The failures; empty when the namespaces match.
    """
    expected = expected_namespace(path)
    return [
        report.Failure(
            RULE,
            f"namespace {name} does not match the directory; use {expected} "
            "(or a namespace nested in it)",
            path,
            number,
        )
        for number, name in file_scope_namespaces(text)
        if name != expected and not name.startswith(f"{expected}::")
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the namespaces of the given files.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    return sources.validator_main(
        "namespace does not match the directory", applies_to, validate, argv
    )


if __name__ == "__main__":
    sys.exit(main())
