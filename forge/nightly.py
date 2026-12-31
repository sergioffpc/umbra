# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether the nightly run starts, and the issue of a failed night.

The problem. The full set of checks takes too long to run on every pull
request. A pull request runs the checks that find most faults, and some
faults get through to develop, the branch that every change merges into.

The solution. Once per day, at night, the ci workflow runs every check on
develop. This is the nightly run (docs/maintaining.md, Continuous
integration). A schedule starts it. So does a dispatch, a start by hand, of
the workflow with its ``nightly`` input. A fault that a pull request missed
then shows the next morning, among the commits of one day.

The workflow names both kinds of run ``nightly``, with its ``run-name``. The
command finds the nightly runs of develop by that name, among the other runs
of the workflow.

Whether a night starts. A night on a develop that has not changed since the
last one would repeat the same answer. ``--start`` decides whether a
scheduled run starts. The ci-night job of the workflow runs it, and its step
output ``starts`` is ``true`` or ``false``. The command looks at the last
nightly run that completed on develop:

  | The last nightly run      | develop since then          | Starts |
  |---------------------------|-----------------------------|--------|
  | There is none             |                             | yes    |
  | Failed, or was cancelled  | any                         | yes    |
  | Passed                    | no new commit               | no     |
  | Passed                    | only documents change       | no     |
  | Passed                    | more than documents changes | yes    |

So a night after a failed one runs, with or without a new commit, until one
passes.

A file is a document here when it needs lint-docs alone by its path
(forge/changes.py): a Markdown file, a file of docs/, or another text file. A
change of a comment in the code counts as a change of code.

A night that does not start runs no job but ci-night and ci-changes, and ends
in success. The next night then counts it as a night that passed, at the
commit it ran on.

The issue of the failed nights. A nightly run belongs to no pull request, so
no author waits for its result. ``--report`` makes a failure visible: it
keeps one GitHub issue for all the failed nights. The ci-night-report job of
the workflow runs it, after every other job of the run. It reads the run's
jobs from the GitHub API. A night fails when one of its jobs fails or is
cancelled.

  | The night | An issue labelled NIGHTLY_LABEL | The command             |
  |-----------|---------------------------------|-------------------------|
  | Fails     | None is open                    | opens one               |
  | Fails     | One is open                     | comments on it          |
  | Passes    | One is open                     | comments, and closes it |
  | Passes    | None is open                    | does nothing            |

A new issue has the title TITLE and the labels LABELS. The body, or the
comment, of a failed night names the failed jobs and links the run. It lists
the commits on develop since the head of the last nightly run that passed:
one of them is likely the cause.

The command needs the GitHub Actions variables GITHUB_REPOSITORY,
GITHUB_RUN_ID and GITHUB_SHA. ``--report`` also needs GITHUB_RUN_ATTEMPT
and GITHUB_SERVER_URL. It needs gh, authenticated by GH_TOKEN with
``actions: read``, and for ``--report`` with ``issues: write`` too.

Usage: python3 -m forge ci --nightly-start
       python3 -m forge ci --nightly-report
"""

import argparse
from collections.abc import Callable, Mapping, Sequence
import json
import sys
from typing import Any
import urllib.parse

from forge import changes
from forge import github

# The workflow of the nightly run, by its file in .github/workflows/.
WORKFLOW = "ci.yml"
# The branch that the nightly run checks.
BRANCH = "develop"
# The name the workflow gives a nightly run, its ``run-name``.
RUN_NAME = "nightly"
# The events that start a nightly run.
EVENTS = ("schedule", "workflow_dispatch")
# How many runs of each event are read, the newest ones. An older nightly
# run is not found.
MAX_RUNS = 100
# The title of the issue of the failed nights.
TITLE = "The nightly run on develop fails"
# The label that the command finds the open issue by.
NIGHTLY_LABEL = "nightly"
LABEL_COLOR = "5319e7"
LABEL_DESCRIPTION = "The nightly run of CI on develop"
# The labels of the issue.
LABELS = ("bug", "needs-triage", NIGHTLY_LABEL)
# The job whose result is the result of the jobs it needs. It fails with
# them, so the report names it only when no other job failed.
GATE = "ci-gate"
# The conclusions of a job that do not fail a night. A job that still runs
# has none: the job that reports is one.
PASSING = frozenset({"success", "skipped", "neutral", None})
# A commit's subject is written as a Markdown code span, between backticks. A
# backtick inside the subject would end the span, so a quote replaces it.
TICK = "`"
QUOTE = "'"
# How many commits the report lists, the oldest ones. One request to the
# GitHub API asks for that many.
MAX_COMMITS = 100


def json_lines(text: str) -> list[Any]:
    """Returns the JSON values of a text that holds one per line."""
    return [json.loads(line) for line in text.splitlines() if line.strip()]


def nightly_runs(repository: str, current: int) -> list[dict[str, Any]]:
    """Returns the completed nightly runs on develop, newest first.

    Args:
        repository: The repository, as ``owner/name``.
        current: The id of the run that asks, which is left out.

    Returns:
        Each run's ``id``, ``run_number``, ``head_sha``, ``conclusion`` and
        ``html_url``, among the MAX_RUNS newest runs of each event.

    Raises:
        StepError: gh fails.
    """
    runs = []
    for event in EVENTS:
        query = urllib.parse.urlencode(
            {
                "branch": BRANCH,
                "event": event,
                "status": "completed",
                "per_page": str(MAX_RUNS),
            }
        )
        runs += json_lines(
            github.gh(
                "api",
                f"repos/{repository}/actions/workflows/{WORKFLOW}/runs?{query}",
                "--jq",
                ".workflow_runs[] | {id, run_number, display_title,"
                " head_branch, head_sha, conclusion, html_url} | @json",
            )
        )
    nightly = [
        run
        for run in runs
        if run["display_title"] == RUN_NAME
        and run["head_branch"] == BRANCH
        and run["id"] != current
    ]
    return sorted(nightly, key=lambda run: run["run_number"], reverse=True)


def documents_only(base: str, head: str) -> bool:
    """Returns whether the commits from base to head change only documents.

    Args:
        base: The older commit.
        head: The newer commit.

    Returns:
        Whether every file they change needs lint-docs alone by its path.
        False when GitHub lists the files in part.

    Raises:
        StepError: gh fails.
    """
    files = changes.compared_files(base, head)
    return files is not None and all(
        changes.needs_of_path(path) == changes.DOCS_ONLY for path, _ in files
    )


def start_decision(
    runs: Sequence[Mapping[str, Any]],
    head: str,
    only_documents: Callable[[str, str], bool],
) -> tuple[bool, str]:
    """Returns whether a scheduled nightly run starts, and why.

    Args:
        runs: The completed nightly runs on develop, newest first.
        head: The commit of the run that asks.
        only_documents: Returns whether the commits from its first
            argument to its second change only documents.

    Returns:
        Whether the run starts, and a sentence that says why.
    """
    if not runs:
        return True, f"No nightly run has completed on {BRANCH}."
    url, conclusion, last_head = (
        runs[0]["html_url"],
        runs[0]["conclusion"],
        runs[0]["head_sha"],
    )
    if conclusion != "success":
        return True, f"The last nightly run, {url}, ended in {conclusion}."
    if last_head != head and only_documents(last_head, head):
        return False, (
            f"{BRANCH} changes only documents since {last_head}, the head of"
            f" the last nightly run that passed, {url}."
        )
    if last_head != head:
        return True, (
            f"{BRANCH} holds commits newer than {last_head}, the head of"
            f" the last nightly run that passed, {url}."
        )
    return False, (
        f"{BRANCH} holds no commit newer than {head}, the head of the last"
        f" nightly run that passed, {url}."
    )


def start() -> int:
    """Sets the step output ``starts`` of a scheduled nightly run."""
    repository = github.variable("GITHUB_REPOSITORY")
    runs = nightly_runs(repository, int(github.variable("GITHUB_RUN_ID")))
    starts, why = start_decision(
        runs, github.variable("GITHUB_SHA"), documents_only
    )
    print(why)
    if not starts:
        github.notice(f"The nightly run does not start. {why}", title=RUN_NAME)
    github.set_output("starts", "true" if starts else "false")
    return 0


def run_jobs(repository: str, run: int, attempt: int) -> list[dict[str, Any]]:
    """Returns the jobs of an attempt of a run, as the GitHub API lists them.

    Raises:
        StepError: gh fails.
    """
    return json_lines(
        github.gh(
            "api",
            "--paginate",
            f"repos/{repository}/actions/runs/{run}/attempts/{attempt}/jobs"
            "?per_page=100",
            "--jq",
            ".jobs[] | {name, conclusion, html_url} | @json",
        )
    )


def failed_jobs(jobs: Sequence[Mapping[str, Any]]) -> list[Mapping[str, Any]]:
    """Returns the jobs that fail a night, sorted by name.

    The ci-gate job is left out when another job failed, since it only repeats
    their failure.
    """
    failed = [job for job in jobs if job["conclusion"] not in PASSING]
    causes = [job for job in failed if job["name"] != GATE]
    return sorted(causes or failed, key=lambda job: job["name"])


def last_passed(
    runs: Sequence[Mapping[str, Any]],
) -> Mapping[str, Any] | None:
    """Returns the newest nightly run that passed, if any."""
    return next((run for run in runs if run["conclusion"] == "success"), None)


def commits_since(
    repository: str, base: str, head: str
) -> tuple[int, list[dict[str, str]]]:
    """Returns the commits of head that base does not hold.

    Args:
        repository: The repository, as ``owner/name``.
        base: The older commit.
        head: The newer commit.

    Returns:
        How many they are, and the MAX_COMMITS oldest of them, oldest
        first: each one's ``sha`` and ``subject``.

    Raises:
        StepError: gh fails.
    """
    compared = json.loads(
        github.gh(
            "api",
            f"repos/{repository}/compare/{base}...{head}"
            f"?per_page={MAX_COMMITS}",
            "--jq",
            "{total: .total_commits, commits: [.commits[] | {sha: .sha,"
            ' subject: (.commit.message | split("\\n")[0])}]}',
        )
    )
    return compared["total"], compared["commits"]


def commit_line(commit: Mapping[str, str]) -> str:
    """Returns the list item of a commit: its hash, then its subject."""
    sha, subject = commit["sha"], commit["subject"].replace(TICK, QUOTE)
    return f"- {sha} `{subject}`\n"


def commits_section(
    repository: str, server: str, passed: Mapping[str, Any] | None, head: str
) -> str:
    """Returns the part of the report that lists the commits since a night.

    Args:
        repository: The repository, as ``owner/name``.
        server: The URL of GitHub, GITHUB_SERVER_URL.
        passed: The last nightly run that passed, if any.
        head: The commit of the night that failed.

    Returns:
        Markdown. A subject is a code span, so that an issue number in it
        links nothing. When GitHub cannot compare the two commits, the
        section links the comparison and lists nothing.
    """
    if passed is None:
        return f"No nightly run on `{BRANCH}` has passed.\n"
    base, url = passed["head_sha"], passed["html_url"]
    where = f"the last nightly run that passed, {url}"
    if base == head:
        return f"`{BRANCH}` holds no commit since {where}.\n"
    compare = f"{server}/{repository}/compare/{base}...{head}"
    try:
        total, commits = commits_since(repository, base, head)
    except github.StepError as error:
        github.warning(str(error))
        return f"Commits on `{BRANCH}` since {where}: {compare}\n"
    count = (
        f"{total}" if len(commits) == total else f"{len(commits)} of {total}"
    )
    lines = "".join(commit_line(commit) for commit in commits)
    return (
        f"Commits on `{BRANCH}` since {where} ([{count}]({compare})):\n\n"
        f"{lines}"
    )


def job_line(job: Mapping[str, Any]) -> str:
    """Returns the list item of a job: its name, page and conclusion."""
    name, url, conclusion = job["name"], job["html_url"], job["conclusion"]
    return f"- [{name}]({url}): {conclusion}\n"


def failure_report(run_url: str, failed: Sequence[Mapping[str, Any]]) -> str:
    """Returns the part of the report that names the run and its failed jobs.

    Args:
        run_url: The page of the run.
        failed: The jobs that failed.

    Returns:
        Markdown, one list item per job, with its page and its conclusion.
    """
    jobs = "".join(job_line(job) for job in failed)
    return (
        f"The nightly run on `{BRANCH}` failed: {run_url}\n\n"
        f"Failed jobs:\n\n{jobs}\n"
    )


def open_issue(repository: str) -> str:
    """Finds the open issue of the failed nights.

    Returns:
        The number of the oldest open issue labelled NIGHTLY_LABEL, or an
        empty string when there is none.

    Raises:
        StepError: gh fails.
    """
    listed = json.loads(
        github.gh(
            "issue",
            "list",
            "--repo",
            repository,
            "--state",
            "open",
            "--label",
            NIGHTLY_LABEL,
            "--limit",
            "100",
            "--json",
            "number",
        )
    )
    numbers = sorted(issue["number"] for issue in listed)
    return str(numbers[0]) if numbers else ""


def ensure_label(repository: str) -> None:
    """Creates NIGHTLY_LABEL when the repository lacks it."""
    try:
        github.gh("api", f"repos/{repository}/labels/{NIGHTLY_LABEL}")
    except github.StepError:
        github.gh(
            "label",
            "create",
            NIGHTLY_LABEL,
            "--repo",
            repository,
            "--color",
            LABEL_COLOR,
            "--description",
            LABEL_DESCRIPTION,
        )


def report_failure(repository: str, number: str, body: str) -> None:
    """Comments on the open issue, or opens it when there is none.

    Raises:
        StepError: gh fails.
    """
    if number:
        github.gh(
            "issue",
            "comment",
            number,
            "--repo",
            repository,
            "--body-file",
            "-",
            stdin=body,
        )
        print(f"Commented on issue #{number}.")
        return
    ensure_label(repository)
    labels = [flag for label in LABELS for flag in ("--label", label)]
    created = github.gh(
        "issue",
        "create",
        "--repo",
        repository,
        "--title",
        TITLE,
        *labels,
        "--body-file",
        "-",
        stdin=body,
    )
    print(created, end="")


def report() -> int:
    """Opens, updates or closes the issue of the failed nights."""
    repository = github.variable("GITHUB_REPOSITORY")
    server = github.variable("GITHUB_SERVER_URL")
    run = int(github.variable("GITHUB_RUN_ID"))
    attempt = int(github.variable("GITHUB_RUN_ATTEMPT"))
    head = github.variable("GITHUB_SHA")
    run_url = f"{server}/{repository}/actions/runs/{run}/attempts/{attempt}"
    failed = failed_jobs(run_jobs(repository, run, attempt))
    number = open_issue(repository)
    if failed:
        passed = last_passed(nightly_runs(repository, run))
        body = failure_report(run_url, failed) + commits_section(
            repository, server, passed, head
        )
        print(body, end="", flush=True)
        report_failure(repository, number, body)
        return 0
    print("Every job of the nightly run passed or was skipped.")
    if number:
        github.gh(
            "issue",
            "close",
            number,
            "--repo",
            repository,
            "--comment",
            f"The nightly run on `{BRANCH}` passes: {run_url}",
        )
        print(f"Closed issue #{number}.")
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    """Decides whether the nightly run starts, or reports how it ended.

    Args:
        argv: The arguments without the program name: one of --start and
            --report.

    Returns:
        The process exit status, 0. A failure of the GitHub API raises
        github.StepError.
    """
    parser = argparse.ArgumentParser(prog="forge.nightly")
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--start", action="store_true")
    modes.add_argument("--report", action="store_true")
    args = parser.parse_args(argv)
    if args.start:
        return start()
    return report()


if __name__ == "__main__":
    sys.exit(main())
