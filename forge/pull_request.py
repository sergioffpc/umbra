# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The branch name, commits, title and description of a pull request.

umbra's history is read by people and by programs: git-cliff writes the
changelog from the messages of the commits. So a pull request must follow
rules that no compiler checks, on its names and messages. This command checks
them.

The pull request. On a pull request event, it is that of the event. On another
event, such as a dispatched run, it is the open pull request whose head is
the branch of the run. When there is none, the command skips the checks with
a notice.

The checks form two sets, one per flavor. The checks of a set run in order,
and stop at the first that fails.

``ci --branch-and-commits`` checks the branch and its commits. The
ci-conventions job of the ci workflow runs it:

1. The branch name follows git flow, the scheme in which a name starts with
   the kind of the branch, such as feature/ or release/. Dependabot's
   branches (dependabot/<ecosystem>/<dependency>) are exempt. Dependabot is
   GitHub's bot that updates dependencies.
2. Every commit has a signature that GitHub verified, which proves who made
   it. Every commit is a Conventional Commit: its first line has the form
   ``type(scope): summary``. It carries its author's sign-off, a line by
   which the author certifies the right to submit the work (the Developer
   Certificate of Origin). Bots, such as Dependabot and the submodules
   workflow, are exempt from the sign-off.
   a. A merge commit joins two branches. It is allowed only in release and
      hotfix pull requests, into main or develop. Such a merge commit is the
      merge of main that the branch carries into develop. The check verifies
      its signature, and not its message.
   b. A release or hotfix pull request into main checks only its commits
      that are not on develop. Those on develop passed these checks in
      their own pull requests.
   c. GitHub lists at most MAX_COMMITS commits of a pull request. So a pull
      request with that many commits or more fails, since some may be
      missing from the list.

``ci --title-and-description`` checks what the author writes on GitHub. The
pull-request workflow runs it, also when the author edits either:

1. The title is a Conventional Commit. The commits of a feature or a bugfix
   become one commit on develop as they merge, a squash merge, and the title
   becomes its first line.
2. The description names, by its path, every reference image
   (tests/references/*.exr) that the pull request changes, adds or removes.
   A reference image is what a test compares umbra's render with. A changed
   one means that umbra renders something else. So the description says why
   each changed, and shows the old image, the new one and their difference
   (CONTRIBUTING.md, Pull requests).

The command needs the GitHub Actions variables GITHUB_EVENT_NAME,
GITHUB_EVENT_PATH, GITHUB_REF_NAME and GITHUB_REPOSITORY. It needs gh,
authenticated by GH_TOKEN.

Usage: python3 -m forge ci --branch-and-commits
       python3 -m forge ci --title-and-description
"""

import argparse
from collections.abc import Sequence
import dataclasses
import json
import re
from typing import Any

from checks import branch_name
from checks import commit_message
from checks import reference_budget
from checks import report
from forge import github

# The pull request commits endpoint lists at most 250 commits.
MAX_COMMITS = 250
DEPENDABOT = "dependabot[bot]"


@dataclasses.dataclass(frozen=True)
class PullRequest:
    """A pull request.

    Attributes:
        number: Its number.
        title: Its title.
        base: The branch it merges into.
        head: The branch it merges.
        author: The login of its author.
        body: Its description; empty when it has none.
    """

    number: int
    title: str
    base: str
    head: str
    author: str
    body: str


def lookup() -> PullRequest | None:
    """Returns the pull request of the run, or None when there is none."""
    if github.variable("GITHUB_EVENT_NAME") == "pull_request":
        pull = github.event()["pull_request"]
        return PullRequest(
            pull["number"],
            pull["title"],
            pull["base"]["ref"],
            pull["head"]["ref"],
            pull["user"]["login"],
            pull["body"] or "",
        )
    branch = github.variable("GITHUB_REF_NAME")
    found = json.loads(
        github.gh(
            "pr",
            "list",
            "--repo",
            github.variable("GITHUB_REPOSITORY"),
            "--head",
            branch,
            "--state",
            "open",
            "--limit",
            "1",
            "--json",
            "number,title,baseRefName,author,body",
        )
    )
    if not found:
        return None
    pull = found[0]
    return PullRequest(
        pull["number"],
        pull["title"],
        pull["baseRefName"],
        branch,
        pull["author"]["login"],
        pull["body"] or "",
    )


def check_branch_name(pull: PullRequest) -> int:
    """Validates the head branch name, except Dependabot's."""
    if pull.author == DEPENDABOT:
        return 0
    errors = branch_name.validate(pull.head, pull_request=True)
    return report.fail(
        "invalid branch name", report.messages(branch_name.RULE, errors)
    )


def check_title(pull: PullRequest) -> int:
    """Validates the title as a commit message without a sign-off."""
    message = commit_message.clean(f"{pull.title}\n")
    errors = commit_message.validate(message, commit_message.allowed_scopes())
    return report.fail(
        "invalid commit message", report.messages(commit_message.RULE, errors)
    )


def commit_errors(
    commit: dict[str, Any], scopes: frozenset[str], merges_allowed: bool
) -> list[str]:
    """Returns the errors of one commit.

    Args:
        commit: The commit object of the GitHub API.
        scopes: The scopes a commit header may use.
        merges_allowed: Whether merge commits are allowed.

    Returns:
        The human-readable errors; empty when the commit is valid.
    """
    sha = commit["sha"][:12]
    message = commit["commit"]["message"]
    header = message.split("\n", 1)[0]
    errors = []
    verification = commit["commit"]["verification"]
    if not verification["verified"]:
        reason = verification["reason"]
        errors.append(f"signature not verified by GitHub ({reason})")
    if len(commit["parents"]) > 1:
        if not merges_allowed:
            errors.append("merge commits are not allowed; rebase instead")
    else:
        login = (commit.get("author") or {}).get("login") or ""
        author = None
        if not login.endswith("[bot]"):
            author = commit["commit"]["author"]["email"]
        errors.extend(
            commit_message.validate(message.strip(), scopes, author=author)
        )
    return [f"{sha} {header!r}: {error}" for error in errors]


def check_commits(pull: PullRequest) -> int:
    """Validates the commits of the pull request."""
    repository = github.variable("GITHUB_REPOSITORY")
    merges_allowed = pull.base in ("main", "develop") and pull.head.startswith(
        ("release/", "hotfix/")
    )
    if pull.base == "main" and merges_allowed:
        endpoint = f"repos/{repository}/compare/develop...{pull.head}"
        jq = ".commits[] | @json"
    else:
        endpoint = f"repos/{repository}/pulls/{pull.number}/commits"
        jq = ".[] | @json"
    lines = github.gh("api", "--paginate", endpoint, "--jq", jq)
    commits = [json.loads(line) for line in lines.splitlines() if line.strip()]
    scopes = commit_message.allowed_scopes()
    errors = []
    if len(commits) >= MAX_COMMITS:
        errors.append(
            f"the pull request has {len(commits)} commits or more; "
            f"only the first {MAX_COMMITS} can be verified"
        )
    for commit in commits:
        errors.extend(commit_errors(commit, scopes, merges_allowed))
    return report.fail(
        "invalid pull request commits",
        report.messages(commit_message.RULE, errors),
    )


def unnamed_references(files: Sequence[str], body: str) -> list[str]:
    """Returns the reference images that the description does not name.

    The description names an image by its path. A path that a longer path
    merely contains does not count.
    """
    return [
        path
        for path in files
        if reference_budget.applies_to(path)
        and not re.search(rf"(?<![\w./-]){re.escape(path)}(?![\w./-])", body)
    ]


def check_reference_names(pull: PullRequest) -> int:
    """Validates that the description names every changed reference image."""
    repository = github.variable("GITHUB_REPOSITORY")
    files = github.gh(
        "api",
        "--paginate",
        f"repos/{repository}/pulls/{pull.number}/files",
        "--jq",
        ".[] | .filename, (.previous_filename // empty)",
    ).splitlines()
    failures = [
        report.Failure(
            "reference_names",
            "changed, and the description does not name it: say why, with"
            " the old image, the new one and their difference",
            path,
        )
        for path in unnamed_references(files, pull.body)
    ]
    return report.fail("unreviewed reference images", failures)


def main(argv: Sequence[str] | None = None) -> int:
    """Runs one set of checks on the pull request of the run, if any.

    Args:
        argv: The arguments without the program name: one of
            --branch-and-commits and --title-and-description.

    Returns:
        The process exit status: 0 when every check passes or there is no
        pull request, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sets = parser.add_mutually_exclusive_group(required=True)
    sets.add_argument("--branch-and-commits", action="store_true")
    sets.add_argument("--title-and-description", action="store_true")
    args = parser.parse_args(argv)
    if args.branch_and_commits:
        skipped = "the branch name and commit checks"
        checks = (check_branch_name, check_commits)
    else:
        skipped = "the title and description checks"
        checks = (check_title, check_reference_names)
    pull = lookup()
    if pull is None:
        branch = github.variable("GITHUB_REF_NAME")
        github.notice(
            f"{branch} has no open pull request: {skipped} are skipped",
            title="No pull request",
        )
        return 0
    print(f"Pull request #{pull.number}: {pull.title}", flush=True)
    for check in checks:
        status = check(pull)
        if status:
            return status
    return 0
