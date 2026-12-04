# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Keeps CI's compiler caches to one per preset, architecture and ref.

Each build, sanitizer and coverage job restores the newest ccache of its
preset and architecture and saves a new one under a key that ends in the
run's id and attempt::

    ccache-<arch>-<image>-<preset>-<run_id>-<run_attempt>
    ccache-<image>-coverage-<run_id>-<run_attempt>     (amd64 only)

GitHub scopes a cache to the ref that saved it, and a pull request restores
its own ref's caches, then its base branch's. Left alone, every run would
add a copy, each the one before plus this run's misses, until the
repository's 10 GB quota made GitHub evict the least recently used, often
develop's, which every new pull request starts from. Three flavors keep the
caches to the size of one build each:

- ``--trim``, in a build job after a successful build: evicts every entry of
  the local ccache that the build did not use. ccache touches an entry on
  each hit, and the job zeroes the statistics just before the build, so an
  entry last used before that time was only restored. What is left is this
  build's, the size of one build. A failed build saves its cache untrimmed.
- ``--prune``, in a job that runs after the build jobs: for each preset
  whose job passed (its result in NEEDS, the JSON of the ``needs`` context,
  which for a matrix job is a success only when every architecture passed),
  deletes every other ccache of the same architecture and preset on the
  run's ref, whatever image its key names, once the run's own cache of that
  family is there. A failed or cancelled job deletes nothing, so the last
  good cache survives beside the untrimmed one; the next successful run
  removes both. Only caches of earlier runs, or earlier attempts of this
  one, are deleted, never a newer run's.
- ``--drop``, when a pull request closes: deletes every cache of its merge
  ref, ``refs/pull/<n>/merge``, since only that pull request restores them.

--prune and --drop need the GitHub Actions variables GITHUB_REPOSITORY and
GITHUB_REF (--prune also GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT and NEEDS; --drop
GITHUB_EVENT_PATH), and gh, authenticated by GH_TOKEN with ``actions:
write``.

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

# A ccache's key: the architecture (absent from coverage's), the image,
# which may hold dashes, the preset, the run's id and attempt. The image is
# greedy, so the preset is the last word before the run.
KEY = re.compile(
    r"ccache-(?:(?P<arch>amd64|arm64)-)?.+-(?P<preset>[a-z]+)"
    r"-(?P<run>\d+)-(?P<attempt>\d+)"
)
# The jobs of ci.yml that save a ccache, and their presets.
JOB_PRESETS = {
    "build-debug": "debug",
    "build-release": "release",
    "sanitize-address": "asan",
    "sanitize-thread": "tsan",
    "sanitize-realtime": "rtsan",
    "coverage": "coverage",
}


@dataclasses.dataclass(frozen=True)
class Family:
    """The caches that succeed one another on a ref: one preset's, on one
    architecture.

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
    """Returns what a cache's key says, or None for a key of another cache,
    such as clang-tidy's."""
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
        Each ccache of a family of those presets, saved before this run's
        attempt, when this attempt saved one of that family, in the given
        order.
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
    """Returns when ccache's statistics were zeroed, from ``ccache
    --print-stats``, in seconds since the epoch; 0 when never."""
    for line in stats.splitlines():
        name, _, value = line.partition("\t")
        if name == "stats_zeroed_timestamp":
            return int(value)
    return 0


def eviction_age(zeroed: int, now: float) -> int:
    """Returns the age, in whole seconds, past which an entry was last used
    before the statistics were zeroed, at the time ``now``.

    The age is rounded up, so that an entry used in the second of the
    zeroing is kept.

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
        The process exit status, 0; a failure of ccache or the GitHub API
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
