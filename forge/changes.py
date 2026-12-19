# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What kinds of files a pull request changes, and so which CI jobs it needs.

Each changed file is of one kind:

- ``docs``: the Markdown files and docs/.
- ``python``: the Python of forge/, checks/ and the git hooks, and the
  clang-query rules. Only the lint job reads them. The modules that the
  build jobs run are not of this kind. Those are the entry points of
  BUILD_ENTRIES, and every module of forge/ and checks/ that they import,
  directly or not, packages included.
- ``penumbra``: penumbra's project, apps/penumbra/, and the forge module
  that runs its tests. Only the penumbra job runs them, besides lint.
- ``workflows``: the workflows other than ci.yml, which lint checks with
  actionlint. The kind also holds the scanners' configurations in
  .github/vulnerabilities/. Only the vulnerabilities workflow reads them.
- ``cpp``: everything else, the C++ code and what builds it. That is its
  sources, tests, CMake files, dependencies, Dockerfiles, sanitizer
  settings, ci.yml and the Python modules that the build jobs run. A file
  of no other kind is of this one, so a file that nothing names still
  builds.
- ``comments``: a file that would be ``cpp``, C++ or Python, whose change
  is comments only. The comment-only guard decides it
  (``checks.comment_only.same_code``): the C++ tokens, or the Python syntax
  tree without its docstrings, are the same before and after. Lint still
  checks such a file, since a comment can break it. clang-tidy counts a
  function's comment lines, and the file length limits count them too.
  Only a file that the pull request modifies can be of this kind. A file it
  adds, deletes or renames, or one the guard cannot read, keeps the kind
  its path gives, so an unsure case still builds.

The step outputs:

- ``code``: ``true`` when the pull request changes a file other than
  documentation, ``comments`` files included. The image job and lint run
  on it.
- ``cpp``: ``true`` when the pull request changes a ``cpp`` file. The build
  jobs run on it. So do the sanitizer, coverage and bench jobs, in the
  profiles of ci.yml that run them.
- ``penumbra``: ``true`` when the pull request changes a ``penumbra`` file.
  The penumbra job runs on it.

A skipped required check counts as passed. The files are those of the
whole pull request, a renamed file counted by both names. A file's content
before the change is that of the first parent of the merge commit that the
job checks out: the base branch's tip. So the checkout needs a depth of 2.
Every event without a pull request sets all three outputs to ``true``: a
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
import enum
import functools
import pathlib
import subprocess
from typing import Any

from checks import comment_only
from checks import git
from checks import prose
from forge import github


class Kind(enum.Enum):
    """The kind of a changed file: which jobs check it."""

    DOCS = "docs"
    PYTHON = "python"
    PENUMBRA = "penumbra"
    WORKFLOWS = "workflows"
    CPP = "cpp"
    COMMENTS = "comments"


# The workflow of the build jobs. A change to it changes how they build.
CI_WORKFLOW = ".github/workflows/ci.yml"
# The Python modules that the build, sanitizer and module jobs run, as
# files:
# - forge's command line: check, coverage, audit, lint --only modules;
# - the modules that audit and lint --only modules call;
# - the module that trims the jobs' compiler caches, and deletes the caches
#   that newer ones supersede.
# forge/coverage_summary.py is not one of them. Only the coverage job calls
# it, and that job runs on no pull request. So a change to it needs only
# lint.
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
# What only the penumbra job runs, besides lint: penumbra's project, and
# the forge module that installs its dependencies and runs its tests.
PENUMBRA_PATHS = ("apps/penumbra/", "forge/penumbra.py")
# The directories of what only the lint job reads.
LINT_ONLY_DIRS = ("forge/", "checks/", ".githooks/")
ROOT = pathlib.Path(__file__).resolve().parent.parent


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
def build_modules() -> frozenset[str]:
    """Returns the Python files the build jobs run."""
    return frozenset(closure(BUILD_ENTRIES))


def kind_of(path: str) -> Kind:
    """Returns the kind a changed file's path gives it."""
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


def is_comment_change(path: str) -> bool:
    """Returns whether a modified file's change is comments only.

    Compares the file in the working tree with its content at the first
    parent of HEAD, the base branch's tip when HEAD is a pull request's
    merge commit.

    Args:
        path: The file, relative to the repository root.

    Returns:
        Whether it is C++ or Python and holds the same code before and
        after. False when either version cannot be read or parsed.
    """
    if not prose.is_code(path):
        return False
    try:
        before = git.run("show", f"HEAD^1:{path}")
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


def change_kind(path: str, status: str) -> Kind:
    """Returns the kind of a changed file, by its path and its change.

    Args:
        path: The file, relative to the repository root.
        status: GitHub's status of the file in the pull request:
            ``modified``, ``added``, ``removed``, ``renamed`` or another.

    Returns:
        COMMENTS for a modified file of kind CPP whose change is comments
        only; the kind its path gives otherwise.
    """
    kind = kind_of(path)
    if kind == Kind.CPP and status == "modified" and is_comment_change(path):
        return Kind.COMMENTS
    return kind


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
    pull = github.event().get("pull_request", {})
    number = pull.get("number")
    release = bool(number) and is_release(pull)
    if release:
        print("A release or a hotfix into main: every job runs.")
    if not number or release:
        github.set_output("code", "true")
        github.set_output("cpp", "true")
        github.set_output("penumbra", "true")
        return 0
    kinds = set()
    for path, status in changed_files(number):
        kind = change_kind(path, status)
        print(f"{kind.value}: {path}")
        kinds.add(kind)
    code = kinds != {Kind.DOCS}
    cpp = Kind.CPP in kinds
    if not code:
        print("Documentation only: the image and the build jobs are skipped.")
    elif not cpp:
        print("No C++ code: the build, sanitizer and module jobs are skipped.")
    github.set_output("code", "true" if code else "false")
    github.set_output("cpp", "true" if cpp else "false")
    github.set_output("penumbra", "true" if Kind.PENUMBRA in kinds else "false")
    return 0
