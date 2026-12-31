# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs every file validator.

A file validator checks one rule of the project's files (``checks``). This
module runs them one after the other, all of them even when one fails, so that
one run shows every mistake. The validators check:

- SPDX headers;
- the NOLINT format;
- SAFETY comments;
- assume-nonnull headers;
- #pragma once in headers;
- namespaces that match their directory;
- Imath named only in umbra::base::math and the bridges;
- the default visibility of the files that reach oneTBB;
- the limits of lines of sources and headers;
- prose in the present tense;
- the size budget of the reference images.

One is not here: file_description, which ``forge lint --only descriptions``
runs.

This module validates the given files, or all tracked files when none is
given. With --staged, it reads the staged content instead, and takes the
staged files when none is given (``checks.sources``). The pre-commit hook does
the same through ``run``. --kind keeps the files of one kind. --json FILE also
writes the failures as JSON records (see ``checks.report``).

Usage: python3 -m checks.conventions [--staged] [--kind KIND] [--json FILE]
                                     [PATH...]
"""

from collections.abc import Sequence
import sys

from checks import assume_nonnull
from checks import default_visibility
from checks import file_length
from checks import imath
from checks import namespace
from checks import nolint
from checks import pragma_once
from checks import reference_budget
from checks import report
from checks import safety_comment
from checks import sources
from checks import spdx
from checks import tense

# Each validator: the subject of its errors, and its module.
VALIDATORS = (
    ("missing SPDX header", spdx),
    ("invalid NOLINT", nolint),
    ("unjustified unsafe region", safety_comment),
    ("header without assume-nonnull", assume_nonnull),
    ("header not included once by #pragma once", pragma_once),
    ("namespace does not match the directory", namespace),
    ("Imath named outside umbra::base::math", imath),
    (
        "default visibility not kept where oneTBB is reached",
        default_visibility,
    ),
    ("file over its limit of lines", file_length),
    ("prose about the past or the future", tense),
)


def run(paths: Sequence[str], read: sources.Reader) -> int:
    """Runs every validator over the files.

    Args:
        paths: The files, relative to the repository root.
        read: Reads the content of a file.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    status = 0
    for subject, validator in VALIDATORS:
        failures = sources.validate_files(
            paths, validator.applies_to, validator.validate, read
        )
        status = report.fail(subject, failures) or status
    # The budget reads the files' sizes, not their text: a reference image
    # is binary.
    budget = reference_budget.validate(paths, read is sources.read_staged)
    return report.fail(reference_budget.SUBJECT, budget) or status


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the files given on the command line.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every file is valid, 1 otherwise.
    """
    args = sources.parse_file_arguments(argv)
    with report.json_records(args.json):
        return run(args.paths, args.read)


if __name__ == "__main__":
    sys.exit(main())
