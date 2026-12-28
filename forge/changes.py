# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Which checks a change needs, by the components of the repository it touches.

This file owns the affected checks: those that a change needs, by the files
it touches.

The problem. umbra has many checks: builds, tests and lints. Together they
take far longer than most changes deserve. A change to a document cannot
break the C++ build, so building it tells nothing. But a check left out by
mistake lets a fault through.

The solution. The repository is a set of components, such as the C++ code
or the documents. COMPONENTS is a table of them. Each has its paths, and the
checks that a change to it needs. For each run of CI, this command looks up
every file that changes, and adds up the checks:

  changed file ──▶ the components that name it ──▶ their checks ──┐
  changed file ──▶ the components that name it ──▶ their checks ──┼─▶ run
  changed file ──▶ no component names it ───────▶ every check ────┘

For example, a change touches src/movie/encode.cc and README.md. The first
is C++ code, which needs lint-cpp, check-umbra-debug and lint-docs. The
second is a document, which needs lint-docs alone. So the run needs
lint-cpp, check-umbra-debug and lint-docs, and checks no Python.

A mistake in the table is safe. A file that no component names needs every
check. A path that someone forgets then costs minutes, and never a missed
check.

docs/maintaining.md (Continuous integration) shows the components as a
table.

Paths. A path of a component is one of four patterns:

- a directory, which ends with a slash, names every file below it;
- ``*`` and a suffix names every file that ends with the suffix;
- a path with a slash names that file;
- a name without a slash names every file of that name, in any directory.

The checks of a file. A file takes the checks of every component that names
it. It also takes lint-docs, whose validators read every file. Some
components claim their files alone (Component.alone). Such a file takes the
checks of that component and lint-docs, and those of no other component that
names it. The documents are one: a Markdown file of src/ is no C++ code. A
release image's files are another, though they lie in docker/.
docs/maintaining.md says why.

Changes of comments. A comment cannot change what a program does. So a
change of comments only needs lint-docs alone. The comment-only guard
decides whether it is one (``checks.comment_only.same_code``). It compares
the file before and after:

- for C++, the tokens: the words and signs that the code is made of;
- for Python, the syntax tree without its docstrings;
- for CMake, the code without its comments.

Only a C++, Python or CMake file that the change modifies can pass. A file
that the change adds, deletes or renames keeps the checks its path gives.
So does a file that the guard cannot read. An unsure case thus still builds.

Scopes. lint-cpp is slow, and can read some files only. A translation unit
is a C++ source with all that it includes. With the scope ``changed``,
lint-cpp analyzes the translation units that the changed files affect. With
the scope ``every``, it analyzes them all. The other checks have no such
choice: each runs whole, or not at all.

Checks that this output does not start. The table names every check that a
component needs, also those that start in another way. deps and
vulnerabilities start by the ``paths`` of their own workflows.
ci-title-and-description runs on every pull request.

What the command writes. A step output is a value that a job passes on to
the next ones (forge/github.py). The step outputs are:

- one per check, its name with underscores, ``true`` when the change needs
  it: ``lint_cpp``, ``lint_python``, ``lint_workflows``, ``lint_docs``,
  ``check_umbra_debug``, ``check_penumbra``, ``deps``,
  ``deps_third_party``, ``vulnerabilities`` and
  ``ci_title_and_description``;
- ``lint_cpp_scope``: ``changed`` or ``every``;
- ``image``: ``true`` when a check that runs in the deps image runs. That
  image is the container with umbra's compilers and libraries
  (forge/layer_image.py). lint-docs and deps-third-party need no image, and
  run directly on the runner, the machine that GitHub lends to a job;
- ``analyze_cpp``, ``analyze_python`` and ``analyze_actions``: ``true`` when
  the change holds code of that language for CodeQL. CodeQL is the analyzer
  of the codeql workflow, which looks for security faults. Such code is a
  C++ or a Python file, or a workflow, that changes more than comments. A
  file that no component names counts as all three.

GitHub counts a required check that is skipped as passed. So a pull request
can merge without the checks it does not need.

Which files a run changes. The event that started the run says so. A renamed
file counts by both its names.

- A pull request changes the files of the whole pull request. The job checks
  out a merge commit: the pull request merged into its base branch. The
  first parent of that commit is the tip of the base branch, which holds
  each file as it is before the change. So the checkout needs a depth of 2,
  the merge commit and its parents.
- A run dispatched on a branch, that is, started by hand or by another
  workflow, changes the files of the branch's open pull request. Without a
  pull request, it changes those of the branch since develop. Its checkout
  holds no merge commit, so there is nothing to compare a file with. Every
  change then counts as code, and lint-cpp reads every file.
- A push to a branch changes the files between the commit before the push
  and its head. When the push adds one commit, such as a merge into develop,
  the checkout holds the commit before too. The command can then tell
  comments from code.

Some runs need every check, on every file, whatever they change:

- a pull request into main from a release or a hotfix branch, and a run
  dispatched on such a branch: a release runs every job;
- a run dispatched with the ``nightly`` input, and a scheduled run;
- a run dispatched on develop or on main;
- a change that GitHub may list in part: MAX_FILES files or more for a
  comparison, MAX_PULL_FILES or more for a pull request;
- a push that creates a branch, or that GitHub cannot compare.

The command needs the GitHub Actions variables GITHUB_EVENT_NAME,
GITHUB_EVENT_PATH, GITHUB_REF_NAME, GITHUB_REPOSITORY and GITHUB_SHA. It
also needs gh, GitHub's command line, authenticated by GH_TOKEN.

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
from checks import sources
from forge import github
from forge import pull_request


class Check(enum.Enum):
    """A check that a change may need, named after the job or workflow."""

    LINT_CPP = "lint-cpp"
    LINT_PYTHON = "lint-python"
    LINT_WORKFLOWS = "lint-workflows"
    LINT_DOCS = "lint-docs"
    CHECK_UMBRA_DEBUG = "check-umbra-debug"
    CHECK_PENUMBRA = "check-penumbra"
    DEPS = "deps"
    DEPS_THIRD_PARTY = "deps-third-party"
    VULNERABILITIES = "vulnerabilities"
    CI_TITLE_AND_DESCRIPTION = "ci-title-and-description"

    @property
    def output(self) -> str:
        """The name of its step output."""
        return self.value.replace("-", "_")


class Language(enum.Enum):
    """A language that CodeQL analyzes, by the job's name and its output."""

    CPP = "cpp"
    PYTHON = "python"
    ACTIONS = "actions"

    @property
    def output(self) -> str:
        """The name of its step output."""
        return f"analyze_{self.value}"


class Scope(enum.IntEnum):
    """The files a check reads: those that change, or every file.

    The wider scope has the greater value. When two components ask for one
    check, the check takes the greater of their scopes.
    """

    CHANGED = 1
    EVERY = 2


# The checks that a change needs, each with its scope.
Needs = Mapping[Check, Scope]

# Every check, on every file. A file that no component names needs it, and so
# does a run that needs every check whatever it changes.
EVERY_CHECK: Needs = {check: Scope.EVERY for check in Check}
# What a document, or a change of comments only, needs.
DOCS_ONLY: Needs = {Check.LINT_DOCS: Scope.EVERY}
# The checks that run in the deps image. Of the others, lint-docs and
# deps-third-party run directly on the runner. The rest start no job of the
# ci workflow.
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
# The module check is one of them too: lint-cpp runs it, and it needs every
# file's includes. It stays in BUILD_ENTRIES, since the builds run it as well.
# checks/lint.py runs clang-tidy through checks/clang_tidy_cache.py by its
# path, without importing it, so the script is an entry of its own.
LINT_ENTRIES = (
    "checks/lint.py",
    "checks/clang_tidy_cache.py",
    "checks/affected.py",
    "forge/modules.py",
)
# The check of the third-party versions manifest and licenses.
THIRD_PARTY_ENTRIES = ("forge/third_party.py",)
# The branches whose dispatched runs need every check.
FULL_BRANCHES = ("develop", "main")
# The branches of a release or a hotfix, which needs every check.
RELEASE_PREFIXES = ("release/", "hotfix/")
# The branch a branch without a pull request is compared with.
BASE_BRANCH = "develop"
# The most files that GitHub's comparison of two commits lists.
MAX_FILES = 300
# The most files that GitHub lists of a pull request.
MAX_PULL_FILES = 3000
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
        """Returns whether the component names a file.

        Args:
            path: The file, relative to the repository root.
        """
        return any(matches(pattern, path) for pattern in self.paths) or (
            bool(self.entries) and path in closure_of(self.entries)
        )


COMPONENTS = (
    Component(
        "versions manifest",
        {Check.DEPS: Scope.EVERY, Check.DEPS_THIRD_PARTY: Scope.EVERY},
        ("third_party/versions.md",),
        alone=True,
    ),
    Component("documents", DOCS_ONLY, ("*.md", "docs/"), alone=True),
    Component(
        "C++ code",
        {
            Check.LINT_CPP: Scope.CHANGED,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
        },
        ("src/", "include/", "apps/umbra/", "tests/", "benchmarks/"),
    ),
    Component(
        "build",
        {
            Check.LINT_CPP: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
        },
        ("CMakeLists.txt", "cmake/", "CMakePresets.json", "sanitizers/"),
    ),
    Component(
        "C++ lint rules",
        {Check.LINT_CPP: Scope.EVERY},
        (".clang-tidy", ".clang-format"),
    ),
    Component(
        "fuzz targets",
        {Check.LINT_CPP: Scope.CHANGED},
        ("fuzz/", ".clusterfuzzlite/"),
    ),
    Component(
        "fuzz runner",
        {Check.LINT_PYTHON: Scope.EVERY},
        ("forge/fuzz_code_change.py",),
    ),
    Component(
        "reference images",
        {
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
            Check.CI_TITLE_AND_DESCRIPTION: Scope.EVERY,
        },
        ("*.exr",),
        alone=True,
    ),
    Component(
        "example scenes",
        {Check.CHECK_UMBRA_DEBUG: Scope.EVERY},
        ("examples/",),
    ),
    Component(
        "release images",
        DOCS_ONLY,
        (
            "docker/umbra.Dockerfile",
            "docker/umbra.Dockerfile.dockerignore",
            "docker/penumbra.Dockerfile",
            "docker/penumbra.Dockerfile.dockerignore",
            "docker/chisel/",
        ),
        alone=True,
    ),
    Component("image inputs", EVERY_CHECK, ("docker/", ".devcontainer/")),
    Component(
        "submodules",
        {
            Check.DEPS: Scope.EVERY,
            Check.DEPS_THIRD_PARTY: Scope.EVERY,
            Check.LINT_CPP: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
        },
        ("third_party/", ".gitmodules"),
    ),
    Component(
        "Python that the builds run",
        {
            Check.LINT_PYTHON: Scope.EVERY,
            Check.CHECK_UMBRA_DEBUG: Scope.EVERY,
        },
        entries=BUILD_ENTRIES,
    ),
    Component(
        "third-party check",
        {Check.LINT_PYTHON: Scope.EVERY, Check.DEPS_THIRD_PARTY: Scope.EVERY},
        entries=THIRD_PARTY_ENTRIES,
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
    """Returns files with the files of PACKAGES they import, at any depth.

    At any depth means that an imported file's own imports count too.
    """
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
    """Returns the checks that a change to a file needs, by its path alone.

    lint-docs is one of them, whatever the file: its validators read every
    file.
    """
    named = components_of(path)
    if not named:
        return dict(EVERY_CHECK)
    return merge([DOCS_ONLY, *(component.checks for component in named)])


def is_comment_change(path: str, base: str) -> bool:
    """Returns whether a modified file's change is comments only.

    Compares the file in the working tree with its content at a commit.

    Args:
        path: The file, relative to the repository root.
        base: The commit the change starts from, which the checkout holds.

    Returns:
        Whether it is C++, Python or CMake and holds the same code before
        and after. False when either version cannot be read or parsed.
    """
    if not comment_only.is_code(path):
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


def needs_of_change(
    path: str, status: str, base: str | None
) -> dict[Check, Scope]:
    """Returns the checks that a change to a file needs.

    Args:
        path: The file, relative to the repository root.
        status: GitHub's status of the file in the change: ``modified``,
            ``added``, ``removed``, ``renamed`` or another.
        base: The commit the change starts from, which the checkout holds;
            None when it holds none, and comments then count as code.

    Returns:
        lint-docs alone for a modified file whose change is comments only;
        the checks its path gives otherwise.
    """
    needs = needs_of_path(path)
    if (
        base is not None
        and needs != DOCS_ONLY
        and status == "modified"
        and is_comment_change(path, base)
    ):
        return dict(DOCS_ONLY)
    return needs


# The jq program that lists each changed file of GitHub's ``files`` as
# ``path<TAB>status``, a renamed file by both names.
FILES_JQ = (
    '(.filename + "\\t" + .status),'
    ' (.previous_filename // empty | . + "\\trenamed")'
)


@dataclasses.dataclass(frozen=True)
class Change:
    """The files that a run changes.

    Attributes:
        files: Each file's path and GitHub's status of it.
        base: The commit the change starts from, when the checkout holds
            it; None otherwise.
        merged: Whether the checkout is the merge of a pull request into its
            base, so that lint-cpp can read only what changes, since HEAD^1.
    """

    files: list[tuple[str, str]]
    base: str | None = None
    merged: bool = False


def parse_files(text: str) -> list[tuple[str, str]]:
    """Returns the files of FILES_JQ's lines, each with its status."""
    found = []
    for line in text.splitlines():
        path, _, status = line.partition("\t")
        if path:
            found.append((path, status))
    return found


def changed_files(number: int) -> list[tuple[str, str]] | None:
    """Returns the files a pull request changes, with their status.

    Args:
        number: The pull request.

    Returns:
        Each file's path and GitHub's status of it. A renamed file is
        listed by both names, each with the status ``renamed``. None when
        GitHub lists MAX_PULL_FILES files or more, and so maybe not all.
    """
    repository = github.variable("GITHUB_REPOSITORY")
    files = parse_files(
        github.gh(
            "api",
            "--paginate",
            f"repos/{repository}/pulls/{number}/files",
            "--jq",
            f".[] | {FILES_JQ}",
        )
    )
    if len({path for path, _ in files}) >= MAX_PULL_FILES:
        print(f"GitHub lists {MAX_PULL_FILES} files or more: every check runs.")
        return None
    return files


def compared_files(base: str, head: str) -> list[tuple[str, str]] | None:
    """Returns the files that head changes since its merge base with base.

    Args:
        base: The older commit or branch.
        head: The newer commit.

    Returns:
        Each file's path and GitHub's status of it, a renamed file by both
        names. None when GitHub lists MAX_FILES files or more, and so maybe
        not all of them.
    """
    repository = github.variable("GITHUB_REPOSITORY")
    lines = github.gh(
        "api",
        f"repos/{repository}/compare/{base}...{head}",
        "--jq",
        f"(.files | length), (.files[] | {FILES_JQ})",
    ).split("\n", 1)
    if int(lines[0]) >= MAX_FILES:
        print(f"GitHub lists {MAX_FILES} files or more: every check runs.")
        return None
    return parse_files(lines[1] if len(lines) > 1 else "")


def is_release(base: str, head: str) -> bool:
    """Returns whether a pull request brings a release or a hotfix into main.

    Args:
        base: The branch it merges into.
        head: The branch it merges.
    """
    return base == "main" and head.startswith(RELEASE_PREFIXES)


def pull_request_change(event: Mapping[str, Any]) -> Change | None:
    """Returns the change of a pull request event; None for a release."""
    pull = event["pull_request"]
    if is_release(pull["base"]["ref"], pull["head"]["ref"]):
        print("A release or a hotfix into main: every check runs.")
        return None
    files = changed_files(pull["number"])
    return None if files is None else Change(files, "HEAD^1", merged=True)


def dispatched_change(event: Mapping[str, Any]) -> Change | None:
    """Returns the change of a dispatched run; None when it needs all."""
    if str((event.get("inputs") or {}).get("nightly")).lower() == "true":
        print("A nightly run: every check runs.")
        return None
    branch = github.variable("GITHUB_REF_NAME")
    if branch in FULL_BRANCHES or branch.startswith(RELEASE_PREFIXES):
        print(f"A run dispatched on {branch}: every check runs.")
        return None
    pull = pull_request.lookup()
    if pull is None:
        print(f"The files of {branch} since {BASE_BRANCH}.")
        files = compared_files(BASE_BRANCH, github.variable("GITHUB_SHA"))
        return None if files is None else Change(files)
    if is_release(pull.base, pull.head):
        print(f"#{pull.number} is a release or a hotfix: every check runs.")
        return None
    print(f"The files of pull request #{pull.number}.")
    files = changed_files(pull.number)
    return None if files is None else Change(files)


def pushed_change(event: Mapping[str, Any]) -> Change | None:
    """Returns the change of a push; None when it needs every check."""
    before, after = event.get("before", ""), event.get("after", "")
    if not before.strip("0") or not after.strip("0"):
        print("A push that creates or deletes a branch: every check runs.")
        return None
    print(f"The files of the push, {before}...{after}.")
    try:
        files = compared_files(before, after)
    except github.StepError as error:
        github.warning(f"cannot compare the push: {error}")
        return None
    return None if files is None else Change(files, before)


def run_change() -> Change | None:
    """Returns the change of the run; None when the run needs every check."""
    event = github.event()
    name = github.variable("GITHUB_EVENT_NAME")
    if name == "pull_request":
        return pull_request_change(event)
    if name == "workflow_dispatch":
        return dispatched_change(event)
    if name == "push":
        return pushed_change(event)
    print(f"A {name} run: every check runs.")
    return None


def languages_of(path: str, needs: Needs) -> set[Language]:
    """Returns the languages CodeQL analyzes in a changed file.

    Args:
        path: The file, relative to the repository root.
        needs: The checks its change needs.

    Returns:
        Its language, if CodeQL analyzes it, and the change is more than
        comments. Every language for a file that no component names.
    """
    if needs == DOCS_ONLY:
        return set()
    if not components_of(path):
        return set(Language)
    if sources.is_cpp(path):
        return {Language.CPP}
    if sources.is_python(path):
        return {Language.PYTHON}
    if sources.is_workflow(path):
        return {Language.ACTIONS}
    return set()


def classify(
    files: Iterable[tuple[str, str]], base: str | None
) -> tuple[dict[Check, Scope], set[Language]]:
    """Returns what the changes to some files need, and logs it.

    Args:
        files: Each file's path and GitHub's status of it.
        base: The commit the changes start from, which the checkout holds;
            None when it holds none.

    Returns:
        The checks that the changes need, and the languages they hold.
    """
    needs = []
    languages: set[Language] = set()
    for path, status in files:
        need = needs_of_change(path, status, base)
        names = ", ".join(check.value for check in need) or "none"
        print(f"{path}: {names}")
        needs.append(need)
        languages |= languages_of(path, need)
    return merge(needs), languages


def write_outputs(
    needs: Needs, merged: bool, languages: Iterable[Language] = Language
) -> None:
    """Writes the step outputs of the checks that a change needs.

    Args:
        needs: The checks.
        merged: Whether the checkout is the merge of a pull request, so
            that lint-cpp can read what changes alone.
        languages: The languages that CodeQL analyzes.
    """
    analyzed = set(languages)
    for language in Language:
        github.set_output(
            language.output, "true" if language in analyzed else "false"
        )
    for check in Check:
        github.set_output(check.output, "true" if check in needs else "false")
    scope = needs.get(Check.LINT_CPP, Scope.EVERY)
    changed = merged and scope == Scope.CHANGED
    github.set_output("lint_cpp_scope", "changed" if changed else "every")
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
    change = run_change()
    if change is None:
        write_outputs(EVERY_CHECK, merged=False)
        return 0
    needs, languages = classify(change.files, change.base)
    print("Checks:", ", ".join(check.value for check in needs) or "none")
    write_outputs(needs, change.merged, languages)
    return 0
