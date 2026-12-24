# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Keeps CI's compiler caches to one per preset, architecture and ref.

The problem. Compiling umbra from nothing takes long. ccache avoids most of
it: it keeps the result of every compilation, an entry, and gives it back
when the same source is compiled again. But each job of CI runs on a new,
empty machine. So GitHub keeps a job's ccache between runs, as a cache: a
set of files under a key. Each build, sanitizer and coverage job restores the
newest ccache of its preset and architecture. The job saves a new one, under
a key that ends in the run's id and attempt, the count of its reruns::

    ccache-<arch>-<image>-<preset>-<run_id>-<run_attempt>
    ccache-<image>-coverage-<run_id>-<run_attempt>     (amd64 only)

GitHub ties a cache to the ref that saved it, a branch or a pull request. A
pull request restores its own ref's caches, or else its base branch's.

Left alone, the caches grow. Each run saves what it restored plus what it
compiled, and the caches of the runs before stay:

  run 1  ███            saved
  run 2  ███▒▒          restored from run 1, plus its own
  run 3  ███▒▒░░        restored from run 2, plus its own

The repository has 10 GB for all its caches. Beyond that, GitHub evicts the
least recently used. That is often develop's cache, which every new pull
request starts from.

The solution. Three flavors keep each ref to one cache per preset and
architecture, the size of one build:

- ``--trim`` makes the cache smaller. It runs in a build job after a
  successful build, and evicts every entry of the local ccache that the
  build did not use. ccache records when it last used an entry. The job
  zeroes ccache's statistics just before the build, which records when the
  build started. An entry last used before that was only restored. What is
  left is the size of one build. A failed build saves its cache untrimmed.
- ``--prune`` deletes the older caches. It runs in a job after the build
  jobs. A family is one preset on one architecture. Once this run saved its
  own cache of a family, ``--prune`` deletes the family's older ones on the
  run's ref, whatever image their keys name.
  - It looks only at the presets whose job passed. It reads them from NEEDS,
    the JSON of the ``needs`` context. A job that runs on both architectures
    is a success there only when both passed.
  - A failed or cancelled job deletes nothing. The last good cache then
    survives beside the untrimmed one, and the next successful run removes
    both.
  - A job that the run skips deletes nothing either. So a push to develop,
    which builds the debug preset alone, keeps the caches of the presets
    that only a nightly run builds.
  - It deletes caches of earlier runs, or of earlier attempts of this run,
    and never a newer run's.
- ``--drop`` runs when a pull request closes. It deletes every cache of the
  pull request's merge ref, ``refs/pull/<n>/merge``. Only that pull request
  restores them.

--prune and --drop need GITHUB_REPOSITORY, a GitHub Actions variable. They
need gh, authenticated by GH_TOKEN with ``actions: write``. --prune also
needs GITHUB_REF, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT and NEEDS. --drop also
needs GITHUB_EVENT_PATH.

Usage: python3 -m forge ci --trim-ccache
       python3 -m forge ci --prune-caches
       python3 -m forge ci --drop-caches
"""

import argparse
from collections.abc import Iterable, Mapping, Sequence
import dataclasses
import json
import re
import subprocess
import sys
import time
from typing import Any
import urllib.parse

from forge import github

# A ccache's key holds, in order:
# - the architecture, absent from coverage's key;
# - the image, which may hold dashes;
# - the preset;
# - the run's id and attempt.
# The image is greedy, so the preset is the last word before the run.
KEY = re.compile(
    r"ccache-(?:(?P<arch>amd64|arm64)-)?.+-(?P<preset>[a-z]+)"
    r"-(?P<run>\d+)-(?P<attempt>\d+)"
)
# The jobs of ci.yml that save a ccache, and their presets.
JOB_PRESETS = {
    "check-umbra-debug": "debug",
    "check-umbra-release": "release",
    "check-umbra-asan": "asan",
    "check-umbra-tsan": "tsan",
    "check-umbra-rtsan": "rtsan",
    "coverage-umbra": "coverage",
}


@dataclasses.dataclass(frozen=True)
class Family:
    """The caches of one preset and architecture, which succeed one another.

    Each family lives on one ref.

    Attributes:
        arch: amd64 or arm64; None for coverage, which runs on amd64 only
            and whose key names none.
        preset: The CMake preset the job builds.
    """

    arch: str | None
    preset: str


@dataclasses.dataclass(frozen=True)
class Key:
    """What a ccache's key says: its family and the run that saved it.

    Attributes:
        family: Its family.
        run: The id of the workflow run that saved it.
        attempt: The attempt of that run.
    """

    family: Family
    run: int
    attempt: int

    @property
    def saved_by(self) -> tuple[int, int]:
        """The run and attempt that saved it, which order the saves."""
        return (self.run, self.attempt)


def parse_key(key: str) -> Key | None:
    """Returns what a cache's key says.

    Returns None for the key of another cache, such as clang-tidy's.
    """
    match = KEY.fullmatch(key)
    if match is None:
        return None
    return Key(
        Family(match["arch"], match["preset"]),
        int(match["run"]),
        int(match["attempt"]),
    )


def superseded(
    caches: Iterable[Mapping[str, Any]],
    presets: set[str],
    run: int,
    attempt: int,
) -> list[Mapping[str, Any]]:
    """Returns the ccaches that this run's caches supersede.

    Args:
        caches: The caches of one ref, as the GitHub API lists them.
        presets: The presets whose jobs passed in this run.
        run: This run's id.
        attempt: This run's attempt.

    Returns:
        The ccaches that meet three conditions, in the given order:
        - the family has one of those presets;
        - this attempt saved a cache of the family;
        - the ccache was saved before this attempt.
    """
    ours = (run, attempt)
    keys = [(parse_key(cache["key"]), cache) for cache in caches]
    saved = {
        key.family
        for key, _ in keys
        if key is not None and key.saved_by == ours
    }
    return [
        cache
        for key, cache in keys
        if key is not None
        and key.family.preset in presets
        and key.family in saved
        and key.saved_by < ours
    ]


def built_presets(needs: Mapping[str, Mapping[str, Any]]) -> set[str]:
    """Returns the presets whose jobs passed, from the ``needs`` context."""
    return {
        preset
        for job, preset in JOB_PRESETS.items()
        if needs.get(job, {}).get("result") == "success"
    }


def zeroed_timestamp(stats: str) -> int:
    """Returns when ccache's statistics were zeroed.

    The function reads the output of ``ccache --print-stats``. The time is in
    seconds since the epoch, or 0 when the statistics were never zeroed.
    """
    for line in stats.splitlines():
        name, _, value = line.partition("\t")
        if name == "stats_zeroed_timestamp":
            return int(value)
    return 0


def eviction_age(zeroed: int, now: float) -> int:
    """Returns the age of the entries that the build did not use.

    The age of an entry is the time since its last use. An entry older than
    the age returned, at the time ``now``, was last used before the
    statistics were zeroed. The age is in whole seconds, with one more second
    so that an entry used in the second of the zeroing is kept. For example,
    statistics zeroed at 1000 s and a ``now`` of 1600.5 s give 601 s.

    Raises:
        github.StepError: The statistics were never zeroed, so the build's
            start is unknown.
    """
    if zeroed <= 0:
        raise github.StepError(
            "ccache's statistics were never zeroed: run ccache --zero-stats"
            " before the build, so that the trim knows when it started"
        )
    return int(now) - zeroed + 1


def ccache(*args: str) -> str:
    """Runs ccache and returns its standard output.

    Raises:
        github.StepError: ccache cannot start or fails.
    """
    try:
        result = subprocess.run(
            ["ccache", *args],
            stdout=subprocess.PIPE,
            text=True,
            check=False,
        )
    except OSError as error:
        raise github.StepError(f"ccache: {error.strerror}") from error
    if result.returncode:
        raise github.StepError(
            f"ccache {args[0]} exited with status {result.returncode}"
        )
    return result.stdout


def trim() -> int:
    """Evicts the entries of the local ccache that the build did not use."""
    age = eviction_age(zeroed_timestamp(ccache("--print-stats")), time.time())
    print(f"ccache --evict-older-than {age}s", flush=True)
    ccache("--evict-older-than", f"{age}s")
    print(ccache("--show-stats"), end="", flush=True)
    return 0


def ref_caches(repository: str, ref: str, prefix: str = "") -> list[Any]:
    """Returns the caches of a ref, those whose key starts with prefix."""
    fields = {"ref": ref, "per_page": "100"}
    if prefix:
        fields["key"] = prefix
    query = urllib.parse.urlencode(fields)
    lines = github.gh(
        "api",
        "--paginate",
        f"repos/{repository}/actions/caches?{query}",
        "--jq",
        ".actions_caches[] | @json",
    )
    return [json.loads(line) for line in lines.splitlines() if line.strip()]


def delete(repository: str, caches: Sequence[Mapping[str, Any]]) -> None:
    """Deletes caches by id, printing each key and size."""
    for cache in caches:
        key, cache_id = cache["key"], cache["id"]
        megabytes = cache.get("size_in_bytes", 0) / 1e6
        print(f"delete {key} ({megabytes:.0f} MB)", flush=True)
        github.gh(
            "api",
            "--method",
            "DELETE",
            f"repos/{repository}/actions/caches/{cache_id}",
        )


def prune() -> int:
    """Deletes the ccaches on the run's ref that its own supersede."""
    repository = github.variable("GITHUB_REPOSITORY")
    ref = github.variable("GITHUB_REF")
    run = int(github.variable("GITHUB_RUN_ID"))
    attempt = int(github.variable("GITHUB_RUN_ATTEMPT"))
    presets = built_presets(json.loads(github.variable("NEEDS")))
    if not presets:
        print("No build job passed: every cache is kept.")
        return 0
    caches = ref_caches(repository, ref, "ccache-")
    old = superseded(caches, presets, run, attempt)
    if not old:
        print(f"No ccache on {ref} is superseded.")
    delete(repository, old)
    return 0


def drop() -> int:
    """Deletes every cache of the closed pull request's merge ref."""
    repository = github.variable("GITHUB_REPOSITORY")
    number = github.event()["pull_request"]["number"]
    ref = f"refs/pull/{number}/merge"
    caches = ref_caches(repository, ref)
    if not caches:
        print(f"No cache on {ref}.")
    delete(repository, caches)
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    """Trims the local ccache, or deletes the superseded or closed caches.

    Args:
        argv: The arguments without the program name: one of --trim,
            --prune and --drop.

    Returns:
        The process exit status, 0. A failure of ccache or the GitHub API
        raises github.StepError.
    """
    parser = argparse.ArgumentParser(prog="forge.ci_caches")
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--trim", action="store_true")
    modes.add_argument("--prune", action="store_true")
    modes.add_argument("--drop", action="store_true")
    args = parser.parse_args(argv)
    if args.trim:
        return trim()
    if args.prune:
        return prune()
    return drop()


if __name__ == "__main__":
    sys.exit(main())
