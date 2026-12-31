# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Dispatches the ci and pull-request workflows on a branch.

A workflow is a set of jobs that GitHub Actions runs when something happens,
an event. Two workflows check a pull request: ci builds and tests it, and
pull-request checks its title and description. An event of the pull request,
such as a push to its branch, starts them. Two changes start no run of the ci
workflow, although it has something new to check:

- A commit made with a workflow's token starts no run of either workflow.
  GitHub sets that rule. The deps workflow's pin commit is one such commit.
  ``deps --pin-devcontainer`` dispatches both workflows after it
  (forge/pin_devcontainer.py).
- A change of the base branch, the branch that the pull request merges into.
  Its event, ``edited``, starts only the pull-request workflow. GitHub changes
  the base of a stacked pull request, one whose base is the branch of another,
  when that other one merges. What the merge would give is then new, so it has
  to be built again. ``ci --dispatch`` dispatches the ci workflow.

To dispatch a workflow is to start it by request, on a branch. The jobs of
such a run have the same names as on a pull request, and report on the same
commit, the branch's newest. So they count for the pull request. The command
needs GITHUB_REPOSITORY, and gh, authenticated by GH_TOKEN with ``actions:
write``.

Usage: python3 -m forge ci --dispatch --branch NAME
"""

import argparse
from collections.abc import Sequence

from forge import github

# The workflows of a pull request, by their files in .github/workflows/.
CI = "ci.yml"
PULL_REQUEST = "pull-request.yml"


def workflow(repository: str, branch: str, file: str) -> None:
    """Dispatches one workflow on a branch.

    Args:
        repository: The repository, as ``owner/name``.
        branch: The branch that the run has as its ref.
        file: The workflow's file, CI or PULL_REQUEST.

    Raises:
        StepError: gh fails.
    """
    github.gh("workflow", "run", file, "--repo", repository, "--ref", branch)
    print(f"Dispatched {file} on {branch}.", flush=True)


def pull_request_workflows(repository: str, branch: str) -> None:
    """Dispatches both workflows of a pull request on its head branch.

    Args:
        repository: The repository, as ``owner/name``.
        branch: The head branch.

    Raises:
        StepError: gh fails.
    """
    for file in (CI, PULL_REQUEST):
        workflow(repository, branch, file)


def main(argv: Sequence[str] | None = None) -> int:
    """Dispatches the ci workflow on a branch.

    Args:
        argv: The arguments without the program name: ``--branch NAME``.

    Returns:
        The process exit status, 0.

    Raises:
        StepError: gh fails, or GITHUB_REPOSITORY is unset.
    """
    parser = argparse.ArgumentParser(prog="forge.dispatch")
    parser.add_argument("--branch", required=True, metavar="NAME")
    args = parser.parse_args(argv)
    workflow(github.variable("GITHUB_REPOSITORY"), args.branch, CI)
    return 0
