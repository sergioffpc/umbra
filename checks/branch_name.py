# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""git flow branch names.

umbra develops with git flow, where the first word of a branch's name says
what the branch is for (CONTRIBUTING.md, Git flow). A branch name is one of:

- main, the released code, and develop, the next release in the making;
- feature/<name> for new work and bugfix/<name> for a fix, where <name> is
  kebab-case: lowercase words and digits joined by dashes, as in
  feature/wrapping-arithmetic;
- release/X.Y.Z to prepare a release and hotfix/X.Y.Z for an urgent fix of
  one. X.Y.Z is the version: three whole numbers with no leading zero.

research/<name> and prototype/<name> are for work that is thrown away once it
has answered its question. Such a branch may be pushed, but it never heads a
pull request, so --pull-request rejects it.

--current validates the checked-out branch. git may also have a commit
checked out with no branch, a detached HEAD. There is then no name to
validate, and the check passes.

--json FILE also writes the failures as JSON records (see ``checks.report``).

Usage: python3 -m checks.branch_name [--pull-request] [--json FILE]
                                     (--current | NAME...)
"""

import argparse
from collections.abc import Sequence
import re
import sys

from checks import git
from checks import report

# The rule that names this validator's failures.
RULE = "branch_name"
# Lowercase words and digits, joined by single dashes.
KEBAB_CASE = r"[a-z0-9]+(?:-[a-z0-9]+)*"
# A version X.Y.Z: each number is 0, or does not start with 0.
VERSION = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
BRANCH = re.compile(
    r"^(?:main|develop"
    rf"|(?:feature|bugfix)/{KEBAB_CASE}"
    rf"|(?:release|hotfix)/{VERSION})$"
)
DISPOSABLE_BRANCH = re.compile(rf"^(?:research|prototype)/{KEBAB_CASE}$")


def validate(name: str, pull_request: bool = False) -> list[str]:
    """Validates a branch name.

    Args:
        name: The branch name, without the ``refs/heads/`` prefix.
        pull_request: Whether the branch heads a pull request, which rules
            out the disposable research and prototype branches.

    Returns:
        The human-readable errors; empty when the name is valid.
    """
    if BRANCH.match(name):
        return []
    if DISPOSABLE_BRANCH.match(name):
        if not pull_request:
            return []
        return [
            f"branch {name!r} is disposable: research and prototype "
            "branches are never opened as pull requests"
        ]
    return [
        f"branch {name!r} does not follow git flow: use main, develop, "
        "feature/<kebab-case>, bugfix/<kebab-case>, release/X.Y.Z or "
        "hotfix/X.Y.Z (research/<kebab-case> and prototype/<kebab-case> "
        "may be pushed but not opened as pull requests)"
    ]


def main(argv: Sequence[str] | None = None) -> int:
    """Validates the branch names given on the command line.

    Args:
        argv: The arguments without the program name; ``sys.argv[1:]`` when
            None.

    Returns:
        The process exit status: 0 when every name is valid, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--pull-request",
        action="store_true",
        help="reject disposable research and prototype branches",
    )
    parser.add_argument(
        "--current",
        action="store_true",
        help="validate the checked-out branch",
    )
    parser.add_argument("names", nargs="*", metavar="NAME", help="branch name")
    report.add_json_argument(parser)
    args = parser.parse_args(argv)
    if args.current == bool(args.names):
        parser.error("give either --current or branch names")
    if args.current:
        current = git.run("branch", "--show-current").strip()
        if not current:
            print("detached HEAD: no branch name to validate", file=sys.stderr)
        args.names = [current] if current else []
    errors = [
        error
        for name in args.names
        for error in validate(name, args.pull_request)
    ]
    with report.json_records(args.json):
        return report.fail("invalid branch name", report.messages(RULE, errors))


if __name__ == "__main__":
    sys.exit(main())
