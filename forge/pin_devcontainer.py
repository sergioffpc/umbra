# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Pins the deps image in the devcontainer configuration of a branch.

The command creates the pin commit through the GraphQL API instead of
pushing it, so GitHub signs it. The commit goes on top of the branch's
current head, and edits the file as it is there.

Commits made with the workflow's token start no workflow runs, except
workflow_dispatch. So the command then dispatches the ci and pull-request
workflows on the branch, and their jobs report on the pin commit
(forge/dispatch.py). When the branch already pins the image, the command
dispatches them only when CI has something new to check:

- the run published the image (``--published``), which CI may have lacked
  when it last ran on the branch;
- the last ci run of the branch's head failed for want of the image: its
  IMAGE_JOB job, which resolves the pinned image, failed.

Otherwise it dispatches nothing: a run of the head is there already. The
command needs gh, authenticated with ``GH_TOKEN`` with ``actions: write``
and ``contents: write``.

Usage: python3 -m forge deps --pin-devcontainer IMAGE --tag TAG --branch NAME
                             [--published]
"""

import argparse
import base64
from collections.abc import Sequence
import re

from forge import dispatch
from forge import github
from forge import image

# The job of the ci workflow that resolves the pinned image, and fails when
# it is not published.
IMAGE_JOB = "image-deps"

# The "image" line, matched one line at a time: its start, the image and its
# end.
IMAGE_LINE = re.compile(
    r'^(?P<start>[^\S\n]*"image":[^\S\n]*")(?P<ref>[^"\n]*)(?P<end>".*)$',
    re.MULTILINE,
)
CREATE_COMMIT = """
mutation($repository: String!, $branch: String!, $head: GitObjectID!,
         $path: String!, $contents: Base64String!, $headline: String!,
         $body: String!) {
  createCommitOnBranch(input: {
    branch: {repositoryNameWithOwner: $repository, branchName: $branch},
    expectedHeadOid: $head,
    message: {headline: $headline, body: $body},
    fileChanges: {additions: [{path: $path, contents: $contents}]}
  }) { commit { oid url } }
}
"""


def lacked_image(repository: str, head: str) -> bool:
    """Returns whether the last ci run of a commit failed for want of the image.

    Args:
        repository: The repository, as ``owner/name``.
        head: The commit.

    Returns:
        Whether the newest ci run of the commit has an IMAGE_JOB job that
        failed. False when the commit has no ci run.

    Raises:
        StepError: gh fails.
    """
    run = github.gh(
        "api",
        f"repos/{repository}/actions/workflows/{dispatch.CI}/runs"
        f"?head_sha={head}&per_page=1",
        "--jq",
        ".workflow_runs[0].id // empty",
    ).strip()
    if not run:
        print(f"{head} has no ci run.")
        return False
    conclusions = github.gh(
        "api",
        "--paginate",
        f"repos/{repository}/actions/runs/{run}/jobs?per_page=100",
        "--jq",
        f'.jobs[] | select(.name == "{IMAGE_JOB}") | .conclusion',
    ).split()
    lacked = "failure" in conclusions
    if lacked:
        print(f"The {IMAGE_JOB} job of ci run {run} of {head} failed.")
    return lacked


def main(argv: Sequence[str] | None = None) -> int:
    """Pins the image on the branch, then dispatches its workflows.

    Args:
        argv: The arguments without the program name: ``--ref IMAGE --tag
            TAG --branch NAME [--published]``.

    Returns:
        The process exit status: 0 when the branch pins the image, 1 when
        the file has no image line.

    Raises:
        StepError: gh fails, or a GitHub Actions variable is unset.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--ref", required=True, metavar="IMAGE")
    parser.add_argument("--tag", required=True, help="the image's tag")
    parser.add_argument("--branch", required=True, metavar="NAME")
    parser.add_argument(
        "--published",
        action="store_true",
        help="the run published the image",
    )
    args = parser.parse_args(argv)
    repository = github.variable("GITHUB_REPOSITORY")
    head = github.gh(
        "api",
        f"repos/{repository}/git/ref/heads/{args.branch}",
        "--jq",
        ".object.sha",
    ).strip()
    text = github.gh(
        "api",
        "-H",
        "Accept: application/vnd.github.raw+json",
        f"repos/{repository}/contents/{image.PIN_FILE}?ref={head}",
    )
    pinned = "\n".join(match["ref"] for match in IMAGE_LINE.finditer(text))
    if not pinned:
        github.error('no "image" line to pin', file=image.PIN_FILE)
        return 1
    if pinned == args.ref:
        print(f"{image.PIN_FILE} already pins {args.ref}.")
        if args.published or lacked_image(repository, head):
            dispatch.pull_request_workflows(repository, args.branch)
        else:
            print("CI has nothing new to check: nothing is dispatched.")
        return 0
    pin = IMAGE_LINE.sub(
        lambda line: line.group("start") + args.ref + line.group("end"),
        text,
    )
    sha = github.variable("GITHUB_SHA")
    print(
        github.gh(
            "api",
            "graphql",
            "-f",
            f"repository={repository}",
            "-f",
            f"branch={args.branch}",
            "-f",
            f"head={head}",
            "-f",
            f"path={image.PIN_FILE}",
            "-f",
            f"contents={base64.b64encode(pin.encode()).decode()}",
            "-f",
            f"headline=build(devcontainer): pin umbra-deps image {args.tag}",
            "-f",
            f"body=Image {args.ref}, built from {sha}.",
            "-f",
            f"query={CREATE_COMMIT}",
            "--jq",
            r'"Pinned \(.data.createCommitOnBranch.commit.url)"',
        ),
        end="",
    )
    dispatch.pull_request_workflows(repository, args.branch)
    return 0
