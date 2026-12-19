# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Which checks a change needs, by the components of the repository it touches.

The repository is a set of components. COMPONENTS holds them, each with its
paths and the checks a change to it needs. docs/maintaining.md (Continuous
integration) shows them as a table.

A path is one of four patterns:

- a directory, which ends with a slash, names every file below it;
- ``*`` and a suffix names every file that ends with the suffix;
- a path with a slash names that file;
- a name without a slash names every file of that name, in any directory.

A file takes the checks of every component that names it. A document is the
exception: a Markdown file, or a file of docs/, needs lint-docs alone,
wherever it lives. A file that no component names needs every check, so a
mistake in the table costs minutes, never a missing check.

A change of comments only needs lint-docs alone. Only a file that the change
modifies can be one, and only C++ or Python. The comment-only guard decides
it (``checks.comment_only.same_code``): the C++ tokens, or the Python syntax
tree without its docstrings, are the same before and after. A file that the
change adds, deletes or renames, or one the guard cannot read, keeps the
checks its path gives, so an unsure case still builds.

lint-cpp has a scope. On what changes, it analyzes the translation units
that the changed files affect. On every file, it analyzes them all. The
other checks have none: each runs whole, or not at all.

Some checks are jobs of the ci workflow, and others decide nothing there:

- deps and vulnerabilities start by the ``paths`` of their own workflows,
  and ci-title-and-description runs on every pull request. The table names
  them so that it tells every check a component needs.
- fuzz is the fuzz workflow's pull request job, whose ``paths`` choose the
  pull requests that may fuzz. Of those, it fuzzes the ones that need fuzz.

The step outputs:

- one per check, its name with underscores, ``true`` when the change needs
  it: ``lint_cpp``, ``lint_python``, ``lint_workflows``, ``lint_docs``,
  ``check_umbra_debug``, ``check_penumbra``, ``fuzz``, ``deps``,
  ``deps_third_party``, ``vulnerabilities`` and
  ``ci_title_and_description``;
- ``lint_cpp_scope``: ``changed`` or ``every``;
- ``image``: ``true`` when a check that runs in the deps image runs. Of the
  checks of a pull request, lint-docs alone runs on the runner.

A skipped required check counts as passed. The files are those of the
whole pull request, a renamed file counted by both names. A file's content
before the change is that of the first parent of the merge commit that the
job checks out: the base branch's tip. So the checkout needs a depth of 2.
Every event without a pull request needs every check, on every file: a
push, a dispatched run, and the scheduled run of a night. So does a pull
request into main from a release or a hotfix branch: a release runs every
job, whatever it changes.

The command needs the GitHub Actions variables GITHUB_EVENT_PATH and
GITHUB_REPOSITORY. It also needs gh, authenticated by GH_TOKEN.

Usage: python3 -m forge ci --changes
"""

import argparse
import ast
from collections.abc import Iterable, Mapping, Sequence
import dataclasses
import enum
import functools
import pathlib
import subprocess
from typing import Any

from checks import comment_only
from checks import git
from checks import prose
from forge import github


class Check(enum.Enum):
    """A check that a change may need, by the name of the job that runs it."""

    LINT_CPP = "lint-cpp"
    LINT_PYTHON = "lint-python"
    LINT_WORKFLOWS = "lint-workflows"
    LINT_DOCS = "lint-docs"
    CHECK_UMBRA_DEBUG = "check-umbra-debug"
    CHECK_PENUMBRA = "check-penumbra"
    FUZZ = "fuzz"
    DEPS = "deps"
    DEPS_THIRD_PARTY = "deps-third-party"
    VULNERABILITIES = "vulnerabilities"
    CI_TITLE_AND_DESCRIPTION = "ci-title-and-description"

    @property
    def output(self) -> str:
        """The name of its step output."""
        return self.value.replace("-", "_")


class Scope(enum.IntEnum):
    """The files a check reads: those that change, or every file.

    The wider scope is the greater, so that the scopes of two components
    merge by their maximum.
    """

    CHANGED = 1
    EVERY = 2


# The checks that a change needs, each with its scope.
Needs = Mapping[Check, Scope]

# What every change of a run without a pull request needs, and a file that
# no component names: every check, on every file.
EVERY_CHECK: Needs = {check: Scope.EVERY for check in Check}
# What a document, or a change of comments only, needs.
DOCS_ONLY: Needs = {Check.LINT_DOCS: Scope.EVERY}
# The checks that run in the deps image. lint-docs runs on the runner, and
# the others are not jobs of a pull request in the ci workflow.
IMAGE_CHECKS = frozenset(
    {
        Check.LINT_CPP,
        Check.LINT_PYTHON,
        Check.LINT_WORKFLOWS,
        Check.CHECK_UMBRA_DEBUG,
        Check.CHECK_PENUMBRA,
    }
)

# The Python modules that the build, sanitizer and module jobs run, as
# files:
# - forge's command line: check, coverage, audit, lint --only modules;
# - the modules that audit and lint --only modules call;
# - the module that trims the jobs' compiler caches, and deletes the caches
#   that newer ones supersede.
# forge/coverage_summary.py is not one of them. Only the coverage job calls
# it, and that job runs on no pull request. So a change to it needs only
# lint-python.
BUILD_ENTRIES = (
    "forge/__main__.py",
    "forge/ci_caches.py",
    "forge/gpu_module.py",
    "forge/modules.py",
    "forge/no_gcc_runtime.py",
    "forge/no_libcuda.py",
)
# The scripts that choose the files lint-cpp analyzes, and run its linters.
LINT_ENTRIES = ("checks/lint.py", "checks/affected.py")
# The repository's Python packages, which import one another.
PACKAGES = ("forge", "checks")
ROOT = pathlib.Path(__file__).resolve().parent.parent


@dataclasses.dataclass(frozen=True)
class Component:
    """A part of the repository, and the checks that a change to it needs.

    Attributes:
        name: What it is, for the log.
        checks: The checks that a change to one of its files needs.
        paths: The patterns of its files (see the module's docstring).
        entries: Python files that are its own, with every module of
            PACKAGES they import, at any depth.
        alone: Whether its files need its checks and no other component's.
    """

    name: str
    checks: Needs
    paths: tuple[str, ...] = ()
    entries: tuple[str, ...] = ()
    alone: bool = False

    def names(self, path: str) -> bool:
        """Returns whether a file, relative to the repository root, is its."""
        return any(matches(pattern, path) for pattern in self.paths) or (
            bool(self.entries) and path in closure_of(self.entries)
        )


COMPONENTS = (
    Component("documents", DOCS_ONLY, ("*.md", "docs/"), alone=True),
    Component(
        "C++ code",
        {
            Check.LINT_CPP: Scope.CHANGED,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.FUZZ: Scope.EVERY,
        },
        ("src/", "include/", "apps/umbra/", "tests/", "benchmarks/"),
    ),
    Component(
        "build",
        {
            Check.LINT_CPP: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.FUZZ: Scope.EVERY,
        },
        ("CMakeLists.txt", "cmake/", "CMakePresets.json", "sanitizers/"),
    ),
    Component(
        "C++ lint rules",
        {Check.LINT_CPP: Scope.EVERY},
        (".clang-tidy", ".clang-format", "checks/queries/"),
    ),
    Component(
        "fuzz targets",
        {Check.LINT_CPP: Scope.CHANGED, Check.FUZZ: Scope.EVERY},
        ("fuzz/", ".clusterfuzzlite/"),
    ),
    Component(
        "reference images",
        {
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.CI_TITLE_AND_DESCRIPTION: Scope.EVERY,
            Check.LINT_DOCS: Scope.EVERY,
        },
        ("tests/references/",),
    ),
    Component(
        "example scenes",
        {Check.CHECK_UMBRA_DEBUG: Scope.EVERY},
        ("examples/",),
    ),
    Component("image inputs", EVERY_CHECK, ("docker/", ".devcontainer/")),
    Component(
        "submodules",
        {
            Check.DEPS: Scope.EVERY,
            Check.DEPS_THIRD_PARTY: Scope.EVERY,
            Check.LINT_CPP: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.FUZZ: Scope.EVERY,
        },
        ("third_party/", ".gitmodules"),
    ),
    Component(
        "Python that the builds run",
        {
            Check.LINT_PYTHON: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.FUZZ: Scope.EVERY,
        },
        entries=BUILD_ENTRIES,
    ),
    Component(
        "lint scripts",
        {Check.LINT_PYTHON: Scope.EVERY, Check.LINT_CPP: Scope.EVERY},
        entries=LINT_ENTRIES,
    ),
    Component(
        "rest of forge and checks",
        {Check.LINT_PYTHON: Scope.EVERY},
        ("forge/", "checks/", ".githooks/"),
    ),
    Component(
        "penumbra",
        {Check.LINT_PYTHON: Scope.EVERY, Check.CHECK_PENUMBRA: Scope.EVERY},
        ("apps/penumbra/", "forge/penumbra.py"),
    ),
    Component(
        "ci.yml",
        {
            Check.LINT_WORKFLOWS: Scope.EVERY,
            Check.LINT_CPP: Scope.CHANGED,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
        },
        (".github/workflows/ci.yml",),
    ),
    Component(
        "other workflows",
        {Check.LINT_WORKFLOWS: Scope.EVERY, Check.VULNERABILITIES: Scope.EVERY},
        (".github/workflows/", ".github/vulnerabilities/"),
    ),
    Component(
        "other text files",
        DOCS_ONLY,
        (
            "LICENSE",
            "AUTHORS",
            "NOTICE",
            "DCO",
            ".github/CODEOWNERS",
            ".github/ISSUE_TEMPLATE/",
            ".vscode/",
            ".claude/",
            ".editorconfig",
            "cliff.toml",
            ".out-of-scope/",
        ),
    ),
)


def matches(pattern: str, path: str) -> bool:
    """Returns whether a path pattern of a component names a file."""
    if pattern.endswith("/"):
        return path.startswith(pattern)
    if pattern.startswith("*"):
        return path.endswith(pattern[1:])
    if "/" in pattern:
        return path == pattern
    return path.rpartition("/")[2] == pattern


def imported_files(path: str) -> set[str]:
    """Returns the module files of PACKAGES that a Python file imports.

    Args:
        path: The file, relative to the repository root.

    Returns:
        The files of the modules that the file imports, and of their
        packages, relative to the repository root. An import is
        ``import forge.x``, ``from forge import x`` or
        ``from forge.x import y``.
    """
    tree = ast.parse((ROOT / path).read_text(encoding="utf-8"))
    names: list[str] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            names += [alias.name for alias in node.names]
        elif (
            isinstance(node, ast.ImportFrom) and node.module and not node.level
        ):
            names.append(node.module)
            names += [f"{node.module}.{alias.name}" for alias in node.names]
    found = set()
    for name in names:
        parts = name.split(".")
        if parts[0] not in PACKAGES:
            continue
        for end in range(1, len(parts) + 1):
            stem = "/".join(parts[:end])
            for candidate in (f"{stem}/__init__.py", f"{stem}.py"):
                if (ROOT / candidate).is_file():
                    found.add(candidate)
    return found


def closure(entries: Iterable[str]) -> set[str]:
    """Returns files with the files of PACKAGES they import, at any depth."""
    found = set(entries)
    pending = list(found)
    while pending:
        for imported in imported_files(pending.pop()):
            if imported not in found:
                found.add(imported)
                pending.append(imported)
    return found


@functools.cache
def closure_of(entries: tuple[str, ...]) -> frozenset[str]:
    """Returns the closure of entry files, computed once."""
    return frozenset(closure(entries))


def merge(needs: Iterable[Needs]) -> dict[Check, Scope]:
    """Returns the checks of several needs, each with its widest scope."""
    merged: dict[Check, Scope] = {}
    for need in needs:
        for check, scope in need.items():
            merged[check] = max(merged.get(check, scope), scope)
    return merged


def components_of(path: str) -> list[Component]:
    """Returns the components that a file takes its checks from.

    Args:
        path: The file, relative to the repository root.

    Returns:
        The components that name it, or the one that names it alone. Empty
        when no component names it.
    """
    named = [component for component in COMPONENTS if component.names(path)]
    alone = [component for component in named if component.alone]
    return alone[:1] or named


def needs_of_path(path: str) -> dict[Check, Scope]:
    """Returns the checks that a change to a file needs, by its path alone."""
    named = components_of(path)
    if not named:
        return dict(EVERY_CHECK)
    return merge(component.checks for component in named)


def is_comment_change(path: str, base: str) -> bool:
    """Returns whether a modified file's change is comments only.

    Compares the file in the working tree with its content at a commit.

    Args:
        path: The file, relative to the repository root.
        base: The commit the change starts from, which the checkout holds.

    Returns:
        Whether it is C++ or Python and holds the same code before and
        after. False when either version cannot be read or parsed.
    """
    if not prose.is_code(path):
        return False
    try:
        before = git.run("show", f"{base}:{path}")
        after = (ROOT / path).read_text(encoding="utf-8")
        return comment_only.same_code(path, before, after)
    except (
        OSError,
        UnicodeDecodeError,
        SyntaxError,
        ValueError,
        subprocess.CalledProcessError,
    ):
        return False


def needs_of_change(path: str, status: str, base: str) -> dict[Check, Scope]:
    """Returns the checks that a change to a file needs.

    Args:
        path: The file, relative to the repository root.
        status: GitHub's status of the file in the change: ``modified``,
            ``added``, ``removed``, ``renamed`` or another.
        base: The commit the change starts from, which the checkout holds.

    Returns:
        lint-docs alone for a modified file whose change is comments only;
        the checks its path gives otherwise.
    """
    needs = needs_of_path(path)
    if (
        needs != DOCS_ONLY
        and status == "modified"
        and is_comment_change(path, base)
    ):
        return dict(DOCS_ONLY)
    return needs


def changed_files(number: int) -> list[tuple[str, str]]:
    """Returns the files a pull request changes, with their status.

    Args:
        number: The pull request.

    Returns:
        Each file's path and GitHub's status of it. A renamed file is
        listed by both names, each with the status ``renamed``.
    """
    repository = github.variable("GITHUB_REPOSITORY")
    files = github.gh(
        "api",
        "--paginate",
        f"repos/{repository}/pulls/{number}/files",
        "--jq",
        '.[] | (.filename + "\\t" + .status),'
        ' (.previous_filename // empty | . + "\\trenamed")',
    )
    found = []
    for line in files.rstrip("\n").split("\n"):
        path, _, status = line.partition("\t")
        if path:
            found.append((path, status))
    return found


def is_release(pull: Mapping[str, Any]) -> bool:
    """Returns whether a pull request brings a release or a hotfix into main.

    Args:
        pull: The pull request of the event.
    """
    head = pull["head"]["ref"]
    return pull["base"]["ref"] == "main" and head.startswith(
        ("release/", "hotfix/")
    )


def classify(files: Iterable[tuple[str, str]], base: str) -> dict[Check, Scope]:
    """Returns the checks that the changes to some files need, and logs them.

    Args:
        files: Each file's path and GitHub's status of it.
        base: The commit the changes start from, which the checkout holds.
    """
    needs = []
    for path, status in files:
        need = needs_of_change(path, status, base)
        names = ", ".join(check.value for check in need) or "none"
        print(f"{path}: {names}")
        needs.append(need)
    return merge(needs)


def write_outputs(needs: Needs) -> None:
    """Writes the step outputs of the checks that a change needs."""
    for check in Check:
        github.set_output(check.output, "true" if check in needs else "false")
    scope = needs.get(Check.LINT_CPP, Scope.EVERY)
    github.set_output(
        "lint_cpp_scope", "changed" if scope == Scope.CHANGED else "every"
    )
    image = any(check in IMAGE_CHECKS for check in needs)
    github.set_output("image", "true" if image else "false")


def main(argv: Sequence[str] | None = None) -> int:
    """Writes which checks the run needs to the step outputs.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status: 0.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    pull = github.event().get("pull_request", {})
    number = pull.get("number")
    release = bool(number) and is_release(pull)
    if release:
        print("A release or a hotfix into main: every check runs.")
    if not number or release:
        write_outputs(EVERY_CHECK)
        return 0
    needs = classify(changed_files(number), "HEAD^1")
    print("Checks:", ", ".join(check.value for check in needs) or "none")
    write_outputs(needs)
    return 0
