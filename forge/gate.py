# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether the jobs that a run needs passed.

The problem. A pull request may merge into develop or main only when its
checks passed. GitHub's rulesets hold this rule: each names the jobs that a
branch requires, and GitHub waits for a job of every name. But umbra's CI
skips the jobs that a change does not need (forge/changes.py), and some of
these change their name when they are skipped.

A matrix job is one that runs once per value of a list, here once per
architecture. check-umbra-debug gives two jobs, ``check-umbra-debug (amd64)``
and ``check-umbra-debug (arm64)``. When its ``if`` skips it, GitHub never
makes the two. It reports one job, with the name as the workflow writes it:
``check-umbra-debug (${{ matrix.arch }})``. A ruleset that named
``check-umbra-debug (amd64)`` would then wait forever on a pull request that
changes no C++.

The solution. The rulesets require one job of ci.yml, ``ci-gate``, in place
of each of the others. It runs after them, and this command says whether all
is well:

  check-umbra-debug   passed   ──┐
  lint-docs           passed   ──┼──▶ ci-gate: passed
  check-umbra-asan    skipped  ──┘

It passes when each job it needs passed or was skipped. It fails when one
failed or was cancelled.

What it needs. The ci-gate job needs ci-night, ci-changes, ci-conventions,
image-deps, deps-third-party, the check jobs, the four lint jobs, and
check-penumbra. It also needs the jobs that only the nightly and release
profiles of ci.yml run: check-penumbra-databases, the sanitizer jobs,
coverage-umbra, bench-umbra,
release-branch, release-umbra-image, release-penumbra-image,
audit-umbra-repeatable, fuzz and vulnerabilities. So a release pull request
and a nightly run wait for them. A pull request into develop runs no
sanitizer job, and the gate passes with them skipped.

The ci-gate job runs whatever the jobs it needs did. If it were skipped after
a failure, GitHub would count it as passed. Only a night that does not start
leaves it out (forge/nightly.py).

The gate reads the needed jobs' results from NEEDS, which the job sets to
the JSON of the workflow's ``needs`` context: the name of each needed job,
with its result.

Usage: python3 -m forge ci --gate
"""

from collections.abc import Sequence
import json
import os
import sys

# The results of a needed job that pass the gate. Either the job ran and
# passed, or the run does not need it: its profile leaves the job out, or
# the kinds of files that the pull request changes do.
PASSING = frozenset({"success", "skipped"})


def failed(needs: dict[str, dict[str, object]]) -> list[str]:
    """Returns the needed jobs whose result does not pass the gate.

    Args:
        needs: The ``needs`` context: each job's name and its fields. Only
            ``result`` is read.

    Returns:
        ``name: result`` for each job that failed or was cancelled, sorted.
    """
    results = {name: job.get("result") for name, job in needs.items()}
    return sorted(
        f"{name}: {result}"
        for name, result in results.items()
        if result not in PASSING
    )


def main(argv: Sequence[str] | None = None) -> int:
    """Prints each needed job's result and fails when one does not pass.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status: 0 when every needed job passed or was
        skipped, 1 otherwise.
    """
    del argv  # Unused: gate takes no arguments.
    needs = json.loads(os.environ["NEEDS"])
    for name, job in sorted(needs.items()):
        result = job.get("result")
        print(f"{name}: {result}")
    bad = failed(needs)
    if bad:
        print("error: the gate's jobs did not all pass:", file=sys.stderr)
        for line in bad:
            print(f"  - {line}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
