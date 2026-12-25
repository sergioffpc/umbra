# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The contract of the penumbra image, and that penumbra starts in it.

penumbra is umbra's render farm manager, and is released as a container image
of its own. The image keeps a contract, as umbra's does
(forge/release_image.py), and this command checks it.

The contract of the penumbra image (docker/penumbra.Dockerfile):

- It runs penumbra as user and group 65532, from /var/lib/penumbra, with
  ``--help`` as its default command. /var/lib/penumbra is a directory of
  that user.
- penumbra is of the CMake project version, for two reasons:
  - penumbra is released and versioned with umbra.
  - An engine, the part of penumbra that manages the farm, refuses an agent,
    the part on each host, of another version
    (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
- The image is chiseled: it holds only the files of Ubuntu's packages that
  penumbra needs
  (docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md). Its one
  program is Python, which runs penumbra. It has no shell and no package
  manager. It has no container engine either: the agent asks the host's
  podman to start containers, through podman's REST API.

With no network, the command then runs penumbra's ``--version``,
``engine --help`` and ``agent --help``. It also loads the drivers, the
libraries through which the engine talks to PostgreSQL and MariaDB. The
engine loads one only when its database needs it, so penumbra starts without
them.

The command needs docker. It pulls the image when docker does not have it.
It checks the image on the machine's own architecture.

Usage: python3 -m forge release --penumbra-image IMAGE
"""

import argparse
from collections.abc import Sequence
import json
import re
import subprocess
import tarfile

from checks import git
from forge import github
from forge import release
from forge import release_image

UID = 65532
CONFIG = {
    "User": f"{UID}:{UID}",
    "Entrypoint": ["/opt/penumbra/bin/penumbra"],
    "Cmd": ["--help"],
    "WorkingDir": "/var/lib/penumbra",
}
# The image's one program, Python, which runs penumbra.
PYTHON = "usr/bin/python3.14"
# What Python runs to load the drivers of the engine's databases.
DRIVERS = "import psycopg, pymysql"
# The directory of the engine's data, which penumbra's user owns.
DATA = "var/lib/penumbra"
# A program of a container engine, which the agent reaches on the host.
CONTAINER_ENGINE = re.compile(
    r"(^|/)(podman|crun|runc|conmon|netavark|aardvark-dns)$"
)


def config_errors(config: dict) -> list[str]:
    """Returns how an image configuration differs from the contract."""
    return [
        f"{name} is {json.dumps(config.get(name))}, not {json.dumps(want)}"
        for name, want in CONFIG.items()
        if config.get(name) != want
    ]


def file_system_errors(entries: dict[str, tarfile.TarInfo]) -> list[str]:
    """Returns how the image's file system breaks the contract.

    Args:
        entries: The entries of the file system, by path.
    """
    errors = []
    if PYTHON not in entries:
        errors.append(f"the image has no /{PYTHON}")
    programs = sorted(
        path
        for path, entry in entries.items()
        if release_image.PROGRAM.match(path)
        and not entry.isdir()
        and path != PYTHON
    )
    if programs:
        errors.append("the image has programs: " + " ".join(programs))
    others = sorted(
        path
        for path, entry in entries.items()
        if (
            not entry.isdir()
            and (
                release_image.SHELL_OR_PACKAGE_MANAGER.search(path)
                or CONTAINER_ENGINE.search(path)
            )
        )
        or release_image.PACKAGE_MANAGER_STATE.search(path)
    )
    if others:
        errors.append(
            "the image has a shell, a package manager or a container"
            " engine: " + " ".join(others)
        )
    data = entries.get(DATA)
    if data is None:
        errors.append(f"the image has no /{DATA}")
    elif not data.isdir() or (data.uid, data.gid) != (UID, UID):
        errors.append(
            f"/{DATA} is not a directory owned by {UID}"
            f" ({data.uid}:{data.gid})"
        )
    return errors


def run(image: str, *args: str, entrypoint: str = "") -> str | None:
    """Runs the image with no network, and returns its standard output.

    Args:
        image: The image.
        *args: The arguments of the program.
        entrypoint: The program, when it is not the image's own.

    Returns:
        The output. None when the run fails.
    """
    program = [f"--entrypoint={entrypoint}"] if entrypoint else []
    result = subprocess.run(
        ["docker", "run", "--rm", "--network=none", *program, image, *args],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    if result.returncode:
        return None
    return result.stdout


def start_errors(image: str, version: str) -> list[str]:
    """Returns how penumbra fails to start in the image."""
    errors = []
    printed = run(image, "--version")
    if printed is None:
        errors.append("penumbra --version fails")
    elif printed.strip() != f"penumbra {version}":
        errors.append(
            f"penumbra --version prints '{printed.strip()}', not"
            f" 'penumbra {version}'"
        )
    for command in ("engine", "agent"):
        if run(image, command, "--help") is None:
            errors.append(f"penumbra {command} --help fails")
    python = "/opt/penumbra/bin/python"
    if run(image, "-c", DRIVERS, entrypoint=python) is None:
        errors.append(f"python -c '{DRIVERS}' fails")
    return errors


def main(argv: Sequence[str] | None = None) -> int:
    """Checks the penumbra image's contract, and that penumbra starts.

    Args:
        argv: The arguments without the program name: the image.

    Returns:
        The process exit status: 0 when the image keeps its contract, 1
        otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("image", help="the image, in docker or its registry")
    image = parser.parse_args(argv).image
    try:
        release_image.ensure_local(image)
        config = json.loads(
            release_image.docker(
                "image", "inspect", "--format", "{{json .Config}}", image
            )
        )
        entries = release_image.file_system(image)
    except github.StepError as error:
        github.error(str(error))
        return 1
    cmake_lists = git.REPO_ROOT / "CMakeLists.txt"
    version = release.project_version(cmake_lists.read_text(encoding="utf-8"))
    errors = [
        *config_errors(config),
        *file_system_errors(entries),
        *start_errors(image, version),
    ]
    for message in errors:
        github.error(message)
    if errors:
        return 1
    print(f"{image}: keeps its contract, and penumbra starts", flush=True)
    return 0
