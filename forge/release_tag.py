# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The release tag that publishes the release image, and the image's tags.

Pushing a tag vX.Y.Z publishes a release: the release workflow builds the
images and gives them to the world. What is published cannot be taken back
from those who have it. So this command checks the tag first, before the
workflow builds anything.

It checks five rules of the tag:

- It is named vX.Y.Z.
- It is annotated and signed. The command checks only that a signature is
  there, since no file of the allowed signers is committed.
- It points to a commit on main.
- The CMakeLists.txt of that commit declares the version X.Y.Z.
- The ci workflow's run for the push of that commit to main ended in success.

The fifth rule reads the run from GitHub, through gh:

- Only a run of the push event on main, for exactly the tagged commit, counts.
  A dispatched run and a pull request's run do not.
- A rerun is a new attempt of the same run. The latest attempt's conclusion
  counts.
- When that commit was pushed to main more than once, the newest run counts.
- While the run is queued or in progress, the command looks again every
  minute. It sets no limit of its own. In GitHub Actions, the job's timeout
  ends the wait. By hand, the wait lasts until the run ends or someone
  interrupts the command.
- When the run failed or was cancelled, the command fails and names the run
  by its URL. When there is no run, the command fails and names the commit.

The command checks the fifth rule last, and only when the other four hold. It
never waits for a tag that fails anyway.

The tag is --tag, or in GitHub Actions the tag of the run. The command needs
the whole history, the tags and origin/main. It also needs gh with a token,
GH_TOKEN or gh's own login, and GITHUB_REPOSITORY, which names the repository.
By hand, the command checks the fifth rule as in GitHub Actions. Without gh, a
token or GITHUB_REPOSITORY the command fails: it never skips the rule.

The image's tags. A user may want exactly one version, or the newest of a
series. So the image gets four tags. For 1.4.2 they are ``1.4.2``, ``1.4``,
``1`` and ``latest``. The next release moves the ones that fit it too. 1.4.3
moves ``1.4``, ``1`` and ``latest``, and ``1.4.2`` stays.

On success, the command writes these step outputs:

- ``version``, X.Y.Z;
- ``image``, the image's repository, ghcr.io/<owner>/<repository> in
  lowercase, from GITHUB_REPOSITORY;
- ``tags``, the image with its tags X.Y.Z, X.Y, X and latest, separated by
  commas;
- ``penumbra``, the penumbra image's repository, ghcr.io/<owner>/penumbra;
- ``penumbra_tags``, the penumbra image with the same tags.

The penumbra image is released with umbra, in the same registry
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

Usage: python3 -m forge release --tag [NAME]
"""

import argparse
from collections.abc import Sequence
import json
import os
import re
import time
from typing import Any
import urllib.parse

from checks import git
from forge import github
from forge import release

# A release tag: vX.Y.Z, without leading zeros (Semantic Versioning).
RELEASE_TAG = re.compile(
    r"v(?P<major>0|[1-9][0-9]*)\.(?P<minor>0|[1-9][0-9]*)"
    r"\.(?P<patch>0|[1-9][0-9]*)"
)
# The branch that releases are tagged on, and its ref in the checkout.
MAIN_BRANCH = "main"
MAIN = f"refs/remotes/origin/{MAIN_BRANCH}"
REGISTRY = "ghcr.io"
# The workflow whose run on main a release needs, by its file's name.
CI_WORKFLOW = "ci.yml"
# The seconds between two looks at a ci run that has not ended.
CI_POLL_SECONDS = 60


def tag_of_run() -> str:
    """Returns the tag of the GitHub Actions run.

    Raises:
        github.StepError: The run is not for a tag.
    """
    if os.environ.get("GITHUB_REF_TYPE") != "tag":
        raise github.StepError(
            "give --tag, or run in a GitHub Actions job for a tag push"
            " (GITHUB_REF_TYPE and GITHUB_REF_NAME)"
        )
    return github.variable("GITHUB_REF_NAME")


def image_tags(image: str, match: re.Match[str]) -> list[str]:
    """Returns the image with each of its tags: X.Y.Z, X.Y, X and latest.

    Args:
        image: The image's repository.
        match: The release tag, matched by RELEASE_TAG.
    """
    major, minor, patch = match["major"], match["minor"], match["patch"]
    tags = (f"{major}.{minor}.{patch}", f"{major}.{minor}", major, "latest")
    return [f"{image}:{tag}" for tag in tags]


def tagged_commit(tag: str) -> str:
    """Returns the commit that a tag points to.

    Args:
        tag: The tag's name, which exists in the repository.
    """
    return git.run("rev-parse", f"refs/tags/{tag}^{{commit}}").strip()


def commit_errors(tag: str, version: str) -> list[str]:
    """Returns the errors of the commit of a release tag.

    Args:
        tag: The tag's name, which exists in the repository.
        version: The tag's version, X.Y.Z.
    """
    errors = []
    commit = tagged_commit(tag)
    if git.call(
        ["git", "rev-parse", "-q", "--verify", MAIN], quiet=True
    ).returncode:
        errors.append("origin/main is not fetched: check out the whole history")
    elif git.call(
        ["git", "merge-base", "--is-ancestor", commit, MAIN]
    ).returncode:
        errors.append(f"{tag} points to {commit}, which is not on main")
    cmake_lists = git.call(
        ["git", "show", f"{commit}:CMakeLists.txt"], capture=True
    )
    cmake_version = release.project_version(cmake_lists.stdout)
    if cmake_version != version:
        errors.append(
            f"the CMake project version of {tag} is"
            f" '{cmake_version}', not {version}"
        )
    return errors


def ci_run(repository: str, commit: str) -> dict[str, Any] | None:
    """Returns the ci run of the push of a commit to main, or None.

    GitHub gives each run with its latest attempt. The query asks for the
    push runs of the commit on main. The function checks each run again, so
    that a filter GitHub ignores cannot pass the rule. Of several such runs,
    the newest counts.

    Args:
        repository: The repository, <owner>/<name>.
        commit: The commit's full hash.

    Returns:
        The run as GitHub's REST API gives it, or None when there is none.

    Raises:
        github.StepError: gh cannot start or fails, for example without a
            token.
    """
    query = urllib.parse.urlencode(
        {
            "head_sha": commit,
            "event": "push",
            "branch": MAIN_BRANCH,
            "per_page": "100",
        }
    )
    listed = json.loads(
        github.gh(
            "api",
            f"repos/{repository}/actions/workflows/{CI_WORKFLOW}/runs?{query}",
            "--jq",
            ".workflow_runs",
        )
    )
    runs = [
        run
        for run in listed
        if run["event"] == "push"
        and run["head_branch"] == MAIN_BRANCH
        and run["head_sha"] == commit
    ]
    return max(runs, key=lambda run: run["run_number"], default=None)


def ci_error(repository: str, commit: str) -> str:
    """Returns why the ci run of a commit on main did not pass, or "".

    Waits while the run is queued or in progress, a look every
    CI_POLL_SECONDS, and prints the run's state at each look. The wait has no
    limit of its own.

    Args:
        repository: The repository, <owner>/<name>.
        commit: The commit's full hash.

    Raises:
        github.StepError: gh cannot start or fails, for example without a
            token.
    """
    while True:
        run = ci_run(repository, commit)
        if run is None:
            return (
                f"the ci workflow has no run for the push of {commit} to"
                f" {MAIN_BRANCH}"
            )
        url, attempt = run["html_url"], run["run_attempt"]
        ended = run["status"] == "completed"
        state = run["conclusion"] if ended else run["status"]
        print(f"ci run {url}, attempt {attempt}: {state}", flush=True)
        if ended:
            break
        time.sleep(CI_POLL_SECONDS)
    if state == "success":
        return ""
    return (
        f"the ci run of the push of {commit} to {MAIN_BRANCH} ended in"
        f" {state}, not success: {url}"
    )


def write_outputs(repository: str, match: re.Match[str]) -> None:
    """Writes the step outputs: the version, the images and their tags.

    Args:
        repository: The repository, <owner>/<name>.
        match: The release tag, matched by RELEASE_TAG.
    """
    repository = repository.lower()
    image = f"{REGISTRY}/{repository}"
    github.set_output("version", match[0].removeprefix("v"))
    github.set_output("image", image)
    github.set_output("tags", ",".join(image_tags(image, match)))
    owner = repository.partition("/")[0]
    penumbra = f"{REGISTRY}/{owner}/penumbra"
    github.set_output("penumbra", penumbra)
    github.set_output("penumbra_tags", ",".join(image_tags(penumbra, match)))


def main(argv: Sequence[str] | None = None) -> int:
    """Checks the release tag and writes the image and its tags.

    Args:
        argv: The arguments without the program name: ``[--tag NAME]``.

    Returns:
        The process exit status: 0 when the tag can publish the release
        image, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--tag",
        metavar="NAME",
        help="the release tag, vX.Y.Z; by default, the tag of the run",
    )
    tag = parser.parse_args(argv).tag or tag_of_run()
    print(f"Release tag: {tag}", flush=True)
    match = RELEASE_TAG.fullmatch(tag)
    if not match:
        github.error(f"{tag} is not a release tag, vX.Y.Z")
        return 1
    if git.call(
        ["git", "rev-parse", "-q", "--verify", f"refs/tags/{tag}"], quiet=True
    ).returncode:
        github.error(f"{tag} is not fetched: check out the tags")
        return 1
    version = tag.removeprefix("v")
    signature = release.signature_error(tag)
    errors = [*([signature] if signature else []), *commit_errors(tag, version)]
    for message in errors:
        github.error(message)
    if errors:
        return 1
    repository = github.variable("GITHUB_REPOSITORY")
    ci = ci_error(repository, tagged_commit(tag))
    if ci:
        github.error(ci)
        return 1
    write_outputs(repository, match)
    return 0
