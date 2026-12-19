# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether the jobs that a run needs passed.

The jobs are the check, lint and penumbra jobs, and the jobs that only the
nightly and release profiles of ci.yml run, the sanitizer jobs among them.
The rulesets of develop and main require one check of ci.yml, ``ci-gate``,
in place of each of them. A matrix job that its ``if`` skips is reported
under its unexpanded name, such as
``check-umbra-debug (${{ matrix.arch }})``. It is never reported as
``check-umbra-debug (amd64)``. A ruleset that named the architectures' jobs
then waits forever on a pull request that changes no C++.

The ci-gate job needs ci-night, ci-changes, ci-conventions, image-deps,
deps-third-party, the check jobs, the four lint jobs, and check-penumbra.
It also needs the sanitizer jobs, coverage-umbra, bench-umbra,
release-branch, release-umbra-image, release-penumbra-image,
audit-umbra-repeatable, fuzz and vulnerabilities. So a release pull request
and a nightly run wait for them. A pull request into develop runs no
sanitizer job, and the gate passes with them skipped. The ci-gate job runs
whatever the jobs it needs did. It passes when each of them passed or was
skipped. It fails when one failed or was cancelled.

The gate reads the needed jobs' results from NEEDS, which the job sets to
the JSON of the workflow's ``needs`` context.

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
