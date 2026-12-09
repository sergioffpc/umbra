# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether the build, sanitizer, lint and penumbra jobs a pull request needs
passed.

The rulesets of develop and main require one check, ``gate``, in place of
each architecture's build and sanitizer job. A matrix job that its ``if``
skips is reported under its unexpanded name, such as ``build-debug (${{
matrix.arch }})``, never as ``build-debug (amd64)``, so a ruleset that named
the architectures' jobs would wait forever on a pull request that changes no
C++. The gate job needs those jobs, lint's on both architectures, and
penumbra's, and
runs whatever they did: it passes when each passed or was skipped, and fails
when one failed or was cancelled.

It reads the needed jobs' results from NEEDS, the JSON of the workflow's
``needs`` context, set by the job.

Usage: python3 -m forge ci --gate
"""

from collections.abc import Sequence
import json
import os
import sys

# The results of a needed job that pass the gate: it ran and passed, or the
# kinds of files the pull request changes did not need it.
PASSING = frozenset({"success", "skipped"})


def failed(needs: dict[str, dict[str, object]]) -> list[str]:
    """Returns the needed jobs whose result does not pass the gate.

    Args:
        needs: The ``needs`` context: each job's name and its fields, of
            which ``result`` is read.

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
