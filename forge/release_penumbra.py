# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The contract of the penumbra image, and that penumbra starts in it.

The penumbra image (docker/penumbra.Dockerfile) runs penumbra as user and
group 65532, from /var/lib/penumbra, with ``--help`` as its default command.
penumbra must be of the CMake project version, for two reasons:

- penumbra is released and versioned with umbra.
- An engine refuses an agent of another version
  (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

With no network, the command then runs penumbra's ``--version``,
``engine --help`` and ``agent --help``. It also runs ``podman --version``,
the podman client that the agent drives.

The command needs docker. It pulls the image when docker does not have it.
It checks the image on the machine's own architecture.

Usage: python3 -m forge release --penumbra-image IMAGE
"""

import argparse
from collections.abc import Sequence
import json
import subprocess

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


def config_errors(config: dict) -> list[str]:
    """Returns how an image configuration differs from the contract."""
    return [
        f"{name} is {json.dumps(config.get(name))}, not {json.dumps(want)}"
        for name, want in CONFIG.items()
        if config.get(name) != want
    ]


def run(image: str, *args: str, entrypoint: str | None = None) -> str | None:
    """Runs the image with no network, and returns its standard output.

    Returns None when the run fails.
    """
    command = ["docker", "run", "--rm", "--network=none"]
    if entrypoint:
        command.append(f"--entrypoint={entrypoint}")
    result = subprocess.run(
        [*command, image, *args],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    if result.returncode:
        return None
    return result.stdout


def start_errors(image: str, version: str) -> list[str]:
    """Returns how penumbra and podman fail to start in the image."""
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
    if run(image, "--version", entrypoint="podman") is None:
        errors.append("podman --version fails")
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
    except github.StepError as error:
        github.error(str(error))
        return 1
    cmake_lists = git.REPO_ROOT / "CMakeLists.txt"
    version = release.project_version(cmake_lists.read_text(encoding="utf-8"))
    errors = [*config_errors(config), *start_errors(image, version)]
    for message in errors:
        github.error(message)
    if errors:
        return 1
    print(f"{image}: keeps its contract, and penumbra starts", flush=True)
    return 0
