# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What kinds of files a pull request changes, and so which CI jobs it needs.

Each changed file is of one kind:

- ``docs``: the Markdown files and docs/;
- ``python``: the Python of forge/, checks/ and the git hooks, and the
  clang-query rules, which only the lint job reads; except the modules the
  build jobs run: the entry points of BUILD_ENTRIES and every module of
  forge/ and checks/ they import, directly or not, packages included;
- ``penumbra``: penumbra's project, apps/penumbra/, and the forge module
  that runs its tests, which only the penumbra job runs, besides lint;
- ``workflows``: the workflows other than ci.yml, which lint checks with
  actionlint, and the scanners' configurations of the vulnerabilities
  workflow, .github/vulnerabilities/, which only that workflow reads;
- ``cpp``: everything else, the C++ code and what builds it: its sources,
  tests, CMake files, dependencies, Dockerfiles, sanitizer settings, ci.yml
  and the Python modules the build jobs run. A file of no other kind is of
  this one, so that a file nothing names still builds.

The step outputs are ``code``, ``true`` when the pull request changes a file
other than documentation, which the image job and lint, which needs only
it, run on; ``cpp``, ``true`` when it changes a ``cpp`` file, which the
build and sanitizer jobs run on, as does the coverage job, which runs on
pushes and dispatched runs only; and ``penumbra``, ``true`` when it changes
a ``penumbra`` file, which the penumbra job runs on. A skipped required
check counts as passed. The files are those of the whole pull request,
renames counted by both names. Every event without a pull request (a push,
a dispatched run) sets all three to ``true``. Needs the GitHub Actions variables
GITHUB_EVENT_PATH and GITHUB_REPOSITORY, and gh (authenticated by GH_TOKEN).

Usage: python3 -m forge ci --changes
"""

import argparse
import ast
from collections.abc import Iterable, Sequence
import enum
import functools
import pathlib

from forge import github


class Kind(enum.Enum):
    """The kind of a changed file: which jobs check it."""

    DOCS = "docs"
    PYTHON = "python"
    PENUMBRA = "penumbra"
    WORKFLOWS = "workflows"
    CPP = "cpp"


# The workflow of the build jobs: a change to it changes how they build.
CI_WORKFLOW = ".github/workflows/ci.yml"
# The Python modules the build, sanitizer and module jobs run, as files:
# forge's command line (check, coverage, audit, lint --only modules), the
# modules that audit and lint --only modules call, and the one that trims
# their compiler caches and deletes those they supersede. The
# module that only the coverage job calls, forge/coverage_summary.py, is not
# one: that job runs on no pull request, so a change to it needs only lint.
BUILD_ENTRIES = (
    "forge/__main__.py",
    "forge/ci_caches.py",
    "forge/gpu_module.py",
    "forge/modules.py",
    "forge/no_gcc_runtime.py",
    "forge/no_libcuda.py",
)
# The repository's Python packages, which import one another.
PACKAGES = ("forge", "checks")
# What only the penumbra job runs, besides lint: penumbra's project, and the
# forge module that installs its dependencies and runs its tests.
PENUMBRA_PATHS = ("apps/penumbra/", "forge/penumbra.py")
# The directories of what only the lint job reads.
LINT_ONLY_DIRS = ("forge/", "checks/", ".githooks/")
ROOT = pathlib.Path(__file__).resolve().parent.parent


def imported_files(path: str) -> set[str]:
    """Returns the module files of PACKAGES that a Python file imports.

    Args:
        path: The file, relative to the repository root.

    Returns:
        The files of the modules it imports with ``import forge.x``,
        ``from forge import x`` or ``from forge.x import y``, and of their
        packages, relative to the repository root.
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
def build_modules() -> frozenset[str]:
    """Returns the Python files the build jobs run."""
    return frozenset(closure(BUILD_ENTRIES))


def kind_of(path: str) -> Kind:
    """Returns the kind of a changed file."""
    if path.startswith("docs/") or path.endswith(".md"):
        return Kind.DOCS
    if path == CI_WORKFLOW or path in build_modules():
        return Kind.CPP
    if path.startswith(PENUMBRA_PATHS):
        return Kind.PENUMBRA
    if path.startswith((".github/workflows/", ".github/vulnerabilities/")):
        return Kind.WORKFLOWS
    if path.startswith(LINT_ONLY_DIRS):
        return Kind.PYTHON
    return Kind.CPP


def changed_files(number: int) -> list[str]:
    """Returns the files a pull request changes, renames by both names."""
    repository = github.variable("GITHUB_REPOSITORY")
    files = github.gh(
        "api",
        "--paginate",
        f"repos/{repository}/pulls/{number}/files",
        "--jq",
        ".[] | .filename, (.previous_filename // empty)",
    )
    return files.rstrip("\n").split("\n")


def main(argv: Sequence[str] | None = None) -> int:
    """Writes which jobs the pull request needs to the outputs.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status: 0.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    number = github.event().get("pull_request", {}).get("number")
    if not number:
        github.set_output("code", "true")
        github.set_output("cpp", "true")
        github.set_output("penumbra", "true")
        return 0
    kinds = set()
    for path in changed_files(number):
        kind = kind_of(path)
        print(f"{kind.value}: {path}")
        kinds.add(kind)
    code = kinds != {Kind.DOCS}
    cpp = Kind.CPP in kinds
    if not code:
        print("Documentation only: the image and the build jobs are skipped.")
    elif not cpp:
        print("No C++: the build, sanitizer and module jobs are skipped.")
    github.set_output("code", "true" if code else "false")
    github.set_output("cpp", "true" if cpp else "false")
    github.set_output("penumbra", "true" if Kind.PENUMBRA in kinds else "false")
    return 0
