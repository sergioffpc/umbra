# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The contract of the release image, and that umbra starts in it.

Users get umbra as a container image: umbra with the libraries it needs, in a
file system of its own (forge/layer_image.py). The image keeps a contract,
which users and penumbra rely on. The build does not check it, so this
command does.

The contract of the release image (docker/umbra.Dockerfile):

- It runs umbra as user and group 65532, and not as root. An error in umbra
  then has no more rights than an ordinary user.
- It runs umbra from /work, with ``--help`` as its default command.
- Its file system holds umbra's tree under /opt/umbra, its bash completion
  and the Ubuntu libraries it needs. It has no shell, no package manager and
  no other program. What is not there needs no update, and gives an intruder
  nothing to use.
- The image of each architecture carries the GPU module
  (docs/adr/0062-gpu-devices-on-both-architectures.md).

The command reads the contract from the image's configuration, and from the
file system of a container created from the image. A container is a running,
or here only a prepared, copy of an image. Then it runs umbra with no
network, four times:

1. with no argument;
2. ``version --build-options``;
3. ``devices``, where the GPU module must load, though without a GPU it
   finds no device;
4. ``render`` of the repository's Cornell box, mounted read-only, into
   /work.

The image is one platform image, which runs on a machine of its
architecture. The command needs docker. It pulls the image when docker does
not have it.

Usage: python3 -m forge release --image IMAGE
"""

import argparse
from collections.abc import Callable, Sequence
import json
import pathlib
import re
import subprocess
import sys
import tarfile

from forge import github

UID = 65532
# The repository's example scenes, and where the image sees them.
EXAMPLES = pathlib.Path(__file__).resolve().parent.parent / "examples"
SCENES = "/examples"
USER = f"{UID}:{UID}"
CONFIG = {
    "User": USER,
    "Entrypoint": ["/opt/umbra/bin/umbra"],
    "Cmd": ["--help"],
    "WorkingDir": "/work",
}
# The directories the user owns: the working directory and its home.
OWNED = ("work", "home/umbra")
# The files that must be there.
REQUIRED = (
    "opt/umbra/bin/umbra",
    "opt/umbra/share/licenses/umbra/LICENSE",
    "opt/umbra/share/source/FFmpeg.tar.gz",
    "usr/share/bash-completion/completions/umbra",
    "etc/passwd",
    "etc/group",
)
GPU_MODULE = "opt/umbra/lib/libumbra-gpu.so"
# A path in one of the directories of the system's programs.
PROGRAM = re.compile(r"^(usr/)?s?bin/.")
# A shell or package manager program, matched on files only. base-files
# ships /etc/dpkg/origins, the vendor of the release. So the directory
# /etc/dpkg exists, and it is no program.
SHELL_OR_PACKAGE_MANAGER = re.compile(
    r"(^|/)(sh|bash|dash|busybox|apt|apt-get|dpkg)$"
)
# The state and configuration of a package manager.
PACKAGE_MANAGER_STATE = re.compile(r"^(etc/apt|var/lib/dpkg)(/|$)")
# What umbra devices prints when the GPU module does not load.
GPU_MODULE_ERROR = re.compile(
    r"cannot load |is not installed|has no entry point|has ABI version"
)


def docker(*args: str) -> str:
    """Runs docker and returns its standard output.

    Raises:
        StepError: docker cannot start or exits with a non-zero status.
    """
    try:
        result = subprocess.run(
            ["docker", *args], stdout=subprocess.PIPE, text=True, check=False
        )
    except OSError as error:
        raise github.StepError(f"docker: {error.strerror}") from error
    if result.returncode:
        raise github.StepError(
            f"docker {args[0]} exited with status {result.returncode}"
        )
    return result.stdout


def ensure_local(image: str) -> None:
    """Pulls the image unless docker has it already.

    Raises:
        StepError: docker cannot pull it.
    """
    present = subprocess.run(
        ["docker", "image", "inspect", image],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    if present.returncode:
        docker("pull", "--quiet", image)


def architecture(image: str) -> str:
    """Returns the architecture of the image, as docker names it."""
    return docker(
        "image", "inspect", "--format", "{{.Architecture}}", image
    ).strip()


def config_errors(image: str) -> list[str]:
    """Returns how the image configuration differs from the contract."""
    config = json.loads(
        docker("image", "inspect", "--format", "{{json .Config}}", image)
    )
    return [
        f"{name} is {json.dumps(config.get(name))}, not {json.dumps(want)}"
        for name, want in CONFIG.items()
        if config.get(name) != want
    ]


def export(
    image: str, wanted: Callable[[str], bool]
) -> tuple[dict[str, tarfile.TarInfo], dict[str, bytes]]:
    """Reads the file system of the image.

    Paths are relative to the root, without a trailing slash.

    Args:
        image: The image, in docker.
        wanted: Whether the content of the regular file at a path is read.

    Returns:
        The entries of the file system, and the content of the wanted
        regular files, by path.
    """
    container = docker("create", image).strip()
    contents = {}
    try:
        with subprocess.Popen(
            ["docker", "export", container], stdout=subprocess.PIPE
        ) as exported:
            with tarfile.open(fileobj=exported.stdout, mode="r|") as archive:
                entries = {}
                for member in archive:
                    path = member.name.rstrip("/")
                    entries[path] = member
                    if member.isfile() and wanted(path):
                        file = archive.extractfile(member)
                        contents[path] = file.read() if file else b""
        if exported.returncode:
            raise github.StepError(
                f"docker export exited with status {exported.returncode}"
            )
    finally:
        docker("rm", container)
    return entries, contents


def file_system(image: str) -> dict[str, tarfile.TarInfo]:
    """Returns the entries of the file system of the image, by path.

    Paths are relative to the root, without a trailing slash.
    """
    return export(image, lambda path: False)[0]


def file_system_errors(
    entries: dict[str, tarfile.TarInfo], arch: str
) -> list[str]:
    """Returns how the image's file system breaks the contract.

    Args:
        entries: The entries of the file system, by path.
        arch: The architecture of the image, as docker names it.
    """
    errors = []
    if GPU_MODULE not in entries:
        errors.append(f"the {arch} image has no /{GPU_MODULE}")
    programs = sorted(path for path in entries if PROGRAM.match(path))
    if programs:
        errors.append("the image has programs: " + " ".join(programs))
    others = sorted(
        path
        for path, entry in entries.items()
        if (SHELL_OR_PACKAGE_MANAGER.search(path) and not entry.isdir())
        or PACKAGE_MANAGER_STATE.search(path)
    )
    if others:
        errors.append(
            "the image has a shell or a package manager: " + " ".join(others)
        )
    errors.extend(
        f"the image has no /{path}" for path in REQUIRED if path not in entries
    )
    for path in OWNED:
        entry = entries.get(path)
        if entry is None:
            errors.append(f"the image has no /{path}")
        elif not entry.isdir() or (entry.uid, entry.gid) != (UID, UID):
            errors.append(
                f"/{path} is not a directory owned by {USER}"
                f" ({entry.uid}:{entry.gid})"
            )
    return errors


def shell_runs(image: str) -> bool:
    """Returns whether /bin/sh runs in the image."""
    return (
        subprocess.run(
            ["docker", "run", "--rm", "--entrypoint", "/bin/sh", image],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        ).returncode
        == 0
    )


def umbra(image: str, *args: str, mounts: Sequence[str] = ()) -> str | None:
    """Runs umbra in the image with no network, echoing its output.

    Args:
        image: The image, in docker.
        *args: umbra's arguments.
        mounts: docker's ``--volume`` values for the container.

    Returns:
        Its standard output, or None when it fails.
    """
    volumes = [option for mount in mounts for option in ("--volume", mount)]
    command = [
        "docker",
        "run",
        "--rm",
        "--network",
        "none",
        *volumes,
        image,
        *args,
    ]
    shown = " ".join(["umbra", *args])
    print(f"+ {shown}", file=sys.stderr, flush=True)
    result = subprocess.run(
        command, stdout=subprocess.PIPE, text=True, check=False
    )
    sys.stdout.write(result.stdout)
    sys.stdout.flush()
    if result.returncode:
        github.error(f"{shown} exited with status {result.returncode}")
        return None
    return result.stdout


def starts(image: str) -> bool:
    """Returns whether umbra starts in the image and loads its GPU module.

    Args:
        image: The image, in docker.
    """
    for args in ((), ("version", "--build-options")):
        if umbra(image, *args) is None:
            return False
    devices = umbra(image, "devices")
    if devices is None:
        return False
    if GPU_MODULE_ERROR.search(devices):
        github.error("the GPU module does not load in the image")
        return False
    scene = f"{SCENES}/cornell_box.usda"
    mount = f"{EXAMPLES}:{SCENES}:ro"
    return umbra(image, "render", scene, mounts=[mount]) is not None


def main(argv: Sequence[str] | None = None) -> int:
    """Checks the contract of the release image, then starts umbra in it.

    Args:
        argv: The arguments without the program name: the image.

    Returns:
        The process exit status: 0 when the image keeps the contract and
        umbra starts, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("image", help="the image, in docker or in its registry")
    image = parser.parse_args(argv).image
    ensure_local(image)
    arch = architecture(image)
    print(f"{image}: linux/{arch}", flush=True)
    errors = config_errors(image) + file_system_errors(file_system(image), arch)
    if shell_runs(image):
        errors.append("/bin/sh runs in the image")
    for message in errors:
        github.error(message)
    if errors:
        return 1
    return 0 if starts(image) else 1
