# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs penumbra's tests against its pinned dependencies, or builds its wheel.

penumbra (apps/penumbra), the render farm manager, is a Python project of its
own. The Python packages that it needs, its dependencies, are not in the
toolchain's Python. So the command installs them for the tests, in
build/penumbra/site-packages:

- pip, Python's package installer, installs apps/penumbra/requirements.txt
  there. It checks each package by its hash. It takes wheels only, packages
  that are ready to use, so it runs no code of a package to install it.
- pip installs them again whenever the file differs from the one installed
  last. A stamp beside the dependencies records that file's SHA-256.

The tests are the unittest modules ``*_test.py`` of apps/penumbra/tests.
This Python runs them, with the package and its dependencies on the import
path, the directories where Python looks for a module. They run on SQLite,
or on the database that the environment's PENUMBRA_TEST_DATABASE names
(apps/penumbra/tests/engine/fixtures.py).

With --wheel DIR, the command builds the command line's wheel into DIR
instead: ``penumbra-X.Y.Z-py3-none-any.whl``. The release publishes the
wheel among its assets, and ``pipx install <url>`` installs it. The
penumbra image installs it too (docker/penumbra.Dockerfile). X.Y.Z must be
the CMake project version, since penumbra is released and versioned with
umbra.

The wheel is built from a copy of apps/penumbra, so the build leaves nothing
in the source tree. The copy's ``__commit__`` is the commit, as umbra's build
names its own (cmake/GenerateBuildInfo.cmake): the environment's UMBRA_COMMIT
when set, or else HEAD, ending in "-dirty" when tracked files have changes.

Usage: python3 -m forge.penumbra [-v]
       python3 -m forge.penumbra --wheel DIR
"""

import argparse
from collections.abc import Sequence
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

from checks import git
from forge import github
from forge import release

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


def commit() -> str:
    """Returns the commit the wheel is built from, as umbra's build names it.

    The environment's UMBRA_COMMIT, when set and not empty, is the commit.
    Otherwise it is HEAD in full, and "-dirty" follows it when tracked files
    have uncommitted changes.

    Raises:
        github.StepError: git cannot read HEAD.
    """
    if os.environ.get("UMBRA_COMMIT"):
        return os.environ["UMBRA_COMMIT"]
    try:
        head = git.run("rev-parse", "--verify", "HEAD").strip()
        changes = git.run("status", "--porcelain", "--untracked-files=no")
    except subprocess.CalledProcessError as error:
        raise github.StepError(f"cannot read HEAD: {error.stderr}") from error
    return head + ("-dirty" if changes.strip() else "")


def stamp(package: pathlib.Path, built_from: str) -> None:
    """Records a commit as the ``__commit__`` of a copy of the package.

    Raises:
        github.StepError: The package does not say its commit as
            ``__commit__ = "unknown"``.
    """
    init = package / "__init__.py"
    text = init.read_text(encoding="utf-8")
    unknown = '__commit__ = "unknown"\n'
    if text.count(unknown) != 1:
        raise github.StepError(f"{init} has no line {unknown.strip()}")
    init.write_text(
        text.replace(unknown, f'__commit__ = "{built_from}"\n'),
        encoding="utf-8",
    )


def wheel_name(version: str) -> str:
    """Returns the name of the command line's wheel of a version."""
    return f"penumbra-{version}-py3-none-any.whl"


def wheel(directory: pathlib.Path) -> pathlib.Path:
    """Builds the command line's wheel into a directory.

    Returns:
        The wheel.

    Raises:
        github.StepError: pip cannot build the wheel, or the wheel is not of
            the CMake project version.
    """
    cmake_lists = git.REPO_ROOT / "CMakeLists.txt"
    version = release.project_version(cmake_lists.read_text(encoding="utf-8"))
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as scratch:
        source = pathlib.Path(scratch) / "penumbra"
        shutil.copytree(
            PROJECT,
            source,
            ignore=shutil.ignore_patterns("tests", "__pycache__", "*.egg-info"),
        )
        stamp(source / "penumbra", commit())
        built = pathlib.Path(scratch) / "wheel"
        status = subprocess.run(
            [
                "pip",
                "wheel",
                "--quiet",
                "--disable-pip-version-check",
                "--no-deps",
                "--wheel-dir",
                str(built),
                str(source),
            ],
            check=False,
        ).returncode
        if status:
            raise github.StepError(f"pip wheel exited with status {status}")
        wheels = [path.name for path in built.glob("*.whl")]
        if wheels != [wheel_name(version)]:
            built_names = ", ".join(wheels) or "no wheel"
            raise github.StepError(
                f"pip built {built_names}, not"
                f" {wheel_name(version)}: penumbra.__version__ must be the"
                " CMake project version"
            )
        target = directory / wheel_name(version)
        shutil.copyfile(built / wheel_name(version), target)
    return target


def main(argv: Sequence[str] | None = None) -> int:
    """Installs penumbra's dependencies and runs its tests, or builds a wheel.

    Args:
        argv: The arguments without the program name.

    Returns:
        The process exit status: 0 when every test passed, or when the
        wheel is built.
    """
    command = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    command.add_argument(
        "-v", "--verbose", action="store_true", help="name each test"
    )
    command.add_argument(
        "--wheel", metavar="DIR", help="build the command line's wheel into DIR"
    )
    arguments = command.parse_args(argv)
    if arguments.wheel:
        try:
            built = wheel(pathlib.Path(arguments.wheel))
        except github.StepError as error:
            github.error(str(error))
            return 1
        print(f"{built}: the command line's wheel", flush=True)
        return 0
    return install() or test(arguments.verbose)


if __name__ == "__main__":
    sys.exit(main())
