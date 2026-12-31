# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Fetches the benchmark results of the last successful nightly run of CI.

A run's numbers say something only beside older ones of the same machine.
This command finds the older ones, the base of the comparison
(forge/bench_compare.py).

The history. The bench-umbra job of the ci workflow runs the benchmarks. It
keeps the results of each run as the ``bench-results`` artifact, a file that
a run leaves on GitHub. GitHub keeps this one for 90 days, so the artifacts
of the last 90 days are the history of the numbers. On develop, only a
nightly run runs the job (forge/nightly.py). So the history has about one
point per day.

How the command finds the base:

1. It reads the new run: the newest results file in build/bench/results
   that is not a smoke run.
2. It walks the successful nightly runs of the same workflow on develop,
   newest first. A night that did not start kept no results, and the command
   passes it over.
3. It downloads the artifact of each run into build/bench/baseline/<run>/.
   It stops at the first run that holds a results file of the new run's
   machine and suite.

When no run matches. The machines that GitHub lends to a job are not all the
same, and cases compare only on the same one. The command gives up after
MAX_RUNS runs that kept results, or when there are no more. The base is then
the newest results it found, and a notice says that they are of another
machine.

The step output ``results`` is the path of the base's results file. It is
empty when no run has kept results: on the first run, or when every
artifact has expired. A notice then says so. The command fails only when
the GitHub API fails, the new run has no results, or a results file cannot
be read.

The command needs the GitHub Actions variables GITHUB_API_URL,
GITHUB_REPOSITORY and GITHUB_RUN_ID. It also needs a token with
``actions: read`` in GH_TOKEN.

Usage: python3 -m forge bench --baseline
"""

import argparse
from collections.abc import Mapping, Sequence
import io
import json
import pathlib
import shutil
from typing import Any
import urllib.error
import urllib.parse
import urllib.request
import zipfile

from checks import git
from forge import bench
from forge import bench_compare
from forge import github
from forge import nightly

BASELINE_DIR = git.REPO_ROOT / "build" / "bench" / "baseline"
# The artifact that holds the results the bench job uploads.
ARTIFACT = "bench-results"
# The branch whose runs are the base.
BRANCH = "develop"
# How many successful runs that kept results are searched for one of the
# new run's machine.
MAX_RUNS = 20
# Seconds before a request to GitHub gives up.
TIMEOUT = 60


class NoRedirect(urllib.request.HTTPRedirectHandler):
    """Leaves a redirect to the caller instead of following it.

    A redirect is an answer that names another address to ask. GitHub answers
    the request for an artifact with the address of a file server. That
    address carries its own permission. The token is a secret between forge
    and GitHub, so the file server must not receive it.
    """

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        del req, fp, code, msg, headers, newurl  # The redirect is not taken.
        return None


def request(url: str, token: str | None) -> bytes:
    """Returns the body of a GET, sending the token when given.

    A redirect is followed once, without the token.

    Raises:
        github.StepError: The request fails.
    """
    headers = {"Accept": "application/vnd.github+json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    opener = urllib.request.build_opener(NoRedirect)
    try:
        try:
            with opener.open(
                urllib.request.Request(url, headers=headers), timeout=TIMEOUT
            ) as response:
                return response.read()
        except urllib.error.HTTPError as error:
            location = error.headers.get("Location")
            if error.code not in (301, 302, 303, 307, 308) or not location:
                raise
        with urllib.request.urlopen(location, timeout=TIMEOUT) as response:
            return response.read()
    except (urllib.error.URLError, OSError) as error:
        raise github.StepError(f"GET {url}: {error}") from error


class Api:
    """The GitHub REST API of the repository of the run."""

    def __init__(self) -> None:
        self.root = github.variable("GITHUB_API_URL")
        self.repository = github.variable("GITHUB_REPOSITORY")
        self.token = github.variable("GH_TOKEN")

    def get(self, path: str, query: Mapping[str, str] | None = None) -> Any:
        """Returns the JSON of a repository endpoint, e.g. ``actions/runs``."""
        url = f"{self.root}/repos/{self.repository}/{path}"
        if query:
            url += "?" + urllib.parse.urlencode(query)
        return json.loads(request(url, self.token))

    def download(self, url: str) -> bytes:
        """Returns the archive of an artifact."""
        return request(url, self.token)


def successful_runs(api: Api, run_id: str) -> list[int]:
    """Returns the ids of the last successful nightly runs, newest first.

    The runs are those of develop. A night that did not start is among
    them, though it kept no results.

    Args:
        api: The API.
        run_id: The current run, whose workflow is searched and which is
            left out.
    """
    workflow = api.get(f"actions/runs/{run_id}")["workflow_id"]
    found: list[int] = []
    for event in nightly.EVENTS:
        runs = api.get(
            f"actions/workflows/{workflow}/runs",
            {
                "branch": BRANCH,
                "event": event,
                "status": "success",
                "per_page": str(nightly.MAX_RUNS),
            },
        )["workflow_runs"]
        found += [
            run["id"]
            for run in runs
            if run["display_title"] == nightly.RUN_NAME
            and str(run["id"]) != run_id
        ]
    return sorted(found, reverse=True)


def results_artifact(api: Api, run: int) -> str | None:
    """Returns the archive URL of a run's results, None when it kept none."""
    artifacts = api.get(f"actions/runs/{run}/artifacts", {"name": ARTIFACT})
    for artifact in artifacts["artifacts"]:
        if not artifact["expired"]:
            return artifact["archive_download_url"]
    return None


def extract(archive: bytes, directory: pathlib.Path) -> list[pathlib.Path]:
    """Extracts the results files of an archive, other entries skipped.

    Returns:
        The results files, oldest first. Only a member at the archive's top
        level, named as a results file, is written.
    """
    directory.mkdir(parents=True, exist_ok=True)
    paths = []
    with zipfile.ZipFile(io.BytesIO(archive)) as members:
        for name in sorted(members.namelist()):
            if not bench_compare.RESULTS_NAME.match(name):
                continue
            path = directory / name
            path.write_bytes(members.read(name))
            paths.append(path)
    return paths


def newest_run(paths: Sequence[pathlib.Path]) -> pathlib.Path | None:
    """Returns the newest results file that is not a smoke run, if any."""
    for path in sorted(paths, key=lambda path: path.name, reverse=True):
        if bench_compare.load(path).get("suite") != "smoke":
            return path
    return None


def same_machine(
    paths: Sequence[pathlib.Path], like: Mapping[str, Any]
) -> pathlib.Path | None:
    """Returns the newest results file of a run's machine and suite."""
    for path in sorted(paths, key=lambda path: path.name, reverse=True):
        results = bench_compare.load(path)
        if results["machine"] == like["machine"] and results.get(
            "suite"
        ) == like.get("suite"):
            return path
    return None


def search(
    api: Api, new: Mapping[str, Any]
) -> tuple[pathlib.Path | None, pathlib.Path | None]:
    """Downloads the results of the last nightly runs, to find the base.

    It walks the successful nightly runs, newest first, and passes over a
    run that kept no results. It stops at the first run that holds results
    of the new run's machine and suite, or after MAX_RUNS runs with results.

    Args:
        api: The API.
        new: The new run's results.

    Returns:
        The results of the new run's machine, or None when no run searched
        holds them. Then the newest results found, or None when no run kept
        any.

    Raises:
        UnreadableError: A results file cannot be read.
    """
    shutil.rmtree(BASELINE_DIR, ignore_errors=True)
    fallback = None
    searched = 0
    for run in successful_runs(api, github.variable("GITHUB_RUN_ID")):
        url = results_artifact(api, run)
        if url is None:
            continue
        paths = extract(api.download(url), BASELINE_DIR / str(run))
        fallback = fallback or newest_run(paths)
        found = same_machine(paths, new)
        searched += 1
        if found is not None or searched == MAX_RUNS:
            return found, fallback
    return None, fallback


def main(argv: Sequence[str] | None = None) -> int:
    """Fetches the base of the comparison and sets the step output.

    Args:
        argv: No arguments.

    Returns:
        The process exit status: 0, or 1 when the new run has no results
        or a results file cannot be read.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    try:
        new_path = newest_run(sorted(bench.RESULTS_DIR.glob("*.json")))
        if new_path is None:
            github.error(
                f"{bench.RESULTS_DIR.relative_to(git.REPO_ROOT)} has no"
                " results: run forge bench first"
            )
            return 1
        new = bench_compare.load(new_path)
        found, fallback = search(Api(), new)
    except bench_compare.UnreadableError as error:
        github.error(str(error))
        return 1
    base = found or fallback
    if base is None:
        github.notice(
            f"No successful nightly run on {BRANCH} kept benchmark"
            " results: nothing to compare with.",
            title="Benchmarks",
        )
        github.set_output("results", "")
        return 0
    if found is None:
        github.notice(
            f"None of the last {MAX_RUNS} successful nightly runs on"
            f" {BRANCH} that kept results ran on this machine: the base,"
            f" {base.name}, is of another one.",
            title="Benchmarks",
        )
    print(f"Base: {base.relative_to(git.REPO_ROOT)}")
    github.set_output("results", str(base.relative_to(git.REPO_ROOT)))
    return 0
