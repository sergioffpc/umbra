# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether the jobs that a pull request needs passed.

The jobs are the build, sanitizer, lint and penumbra jobs, and the jobs
that only the whole and release profiles of ci.yml run. The rulesets of
develop and main require one check, ``gate``, in place of each
architecture's build and sanitizer job. A matrix job that its ``if`` skips
is reported under its unexpanded name, such as
``build-debug (${{ matrix.arch }})``. It is never reported as
``build-debug (amd64)``. A ruleset that named the architectures' jobs then
waits forever on a pull request that changes no C++.

The gate job needs the build and sanitizer jobs, lint's jobs on both
architectures, and penumbra's job. It also needs coverage, bench, release,
release-image, repeatable, fuzz and vulnerabilities, so that a release pull
request waits for them. It runs whatever they did. It passes
when each job passed or was skipped. It fails when one failed or was
cancelled.

The gate reads the needed jobs' results from NEEDS, which the job sets to
the JSON of the workflow's ``needs`` context.

Usage: python3 -m forge ci --gate
"""

from collections.abc import Sequence
import json
import os
import sys

# The results of a needed job that pass the gate. Either the job ran and
# passed, or the kinds of files that the pull request changes do not need
# it.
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
