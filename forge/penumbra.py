# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs penumbra's tests, against its pinned dependencies.

penumbra (apps/penumbra) is a Python project of its own, with dependencies
the toolchain's Python does not have. Its tests run with them installed in
build/penumbra/site-packages: pip installs apps/penumbra/requirements.txt
there, by hash and as wheels only, whenever the file differs from the one
installed last, whose SHA-256 a stamp beside them records. The tests are
the unittest modules ``*_test.py`` of apps/penumbra/tests, run by this
Python with the package and its dependencies on the import path.

Usage: python3 -m forge.penumbra [-v]
"""

import argparse
from collections.abc import Sequence
import hashlib
import os
import shutil
import subprocess
import sys

from checks import git

PROJECT = git.REPO_ROOT / "apps" / "penumbra"
REQUIREMENTS = PROJECT / "requirements.txt"
SITE = git.REPO_ROOT / "build" / "penumbra" / "site-packages"
# The SHA-256 of the requirements installed in SITE.
STAMP = SITE.parent / "requirements.sha256"


def install() -> int:
    """Installs the pinned dependencies in SITE unless they already are.

    Returns:
        pip's exit status; 0 when nothing needed installing.
    """
    digest = hashlib.sha256(REQUIREMENTS.read_bytes()).hexdigest()
    if STAMP.is_file() and STAMP.read_text(encoding="utf-8") == digest:
        return 0
    shutil.rmtree(SITE, ignore_errors=True)
    status = subprocess.run(
        [
            "pip",
            "install",
            "--quiet",
            "--disable-pip-version-check",
            "--require-hashes",
            "--only-binary",
            ":all:",
            "--no-deps",
            "--target",
            str(SITE),
            "--requirement",
            str(REQUIREMENTS),
        ],
        check=False,
    ).returncode
    if status == 0:
        STAMP.write_text(digest, encoding="utf-8")
    return status


def test(verbose: bool) -> int:
    """Runs penumbra's tests.

    Args:
        verbose: Whether unittest names each test as it runs.

    Returns:
        unittest's exit status.
    """
    path = os.pathsep.join([str(PROJECT), str(SITE)])
    return subprocess.run(
        [
            sys.executable,
            "-B",
            "-m",
            "unittest",
            "discover",
            "--start-directory",
            str(PROJECT / "tests"),
            "--top-level-directory",
            str(PROJECT),
            "--pattern",
            "*_test.py",
            *(["--verbose"] if verbose else []),
        ],
        cwd=PROJECT,
        env={**os.environ, "PYTHONPATH": path},
        check=False,
    ).returncode


def main(argv: Sequence[str] | None = None) -> int:
    """Installs penumbra's dependencies and runs its tests.

    Args:
        argv: The arguments without the program name.

    Returns:
        The process exit status: 0 when every test passed.
    """
    command = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    command.add_argument(
        "-v", "--verbose", action="store_true", help="name each test"
    )
    arguments = command.parse_args(argv)
    return install() or test(arguments.verbose)


if __name__ == "__main__":
    sys.exit(main())
