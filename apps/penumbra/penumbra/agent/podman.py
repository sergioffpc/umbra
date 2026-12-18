# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The host's containers and images, through the podman command line.

The agent runs in a container of its own. It gets the rootless podman
socket of a user of the host, and ``podman --url`` reaches that socket.

Each invocation is a container named ``penumbra-<invocation>``. Its labels
give its invocation, job and task. An agent that restarts thus finds its
invocations again. A container keeps its exit status until it is removed.
The agent removes it only once the engine acknowledges its report.

Each invocation runs as the container's root. Rootless podman maps that
root to the host's user, so the files umbra writes on the farm's mounts
belong to that user. The container runs on the host's network, under the
host's name: umbra names a render node after its host name. It gets the
host's GPUs through their CDI specification, and the farm's mounts at the
same paths.
"""

from collections.abc import Sequence
import dataclasses
import json
import subprocess

# The labels of an invocation's container.
INVOCATION_LABEL = "penumbra.invocation"
JOB_LABEL = "penumbra.job"
TASK_LABEL = "penumbra.task"
# The CDI device of every NVIDIA GPU of the host.
GPUS = "nvidia.com/gpu=all"


class PodmanError(Exception):
    """A podman command that failed, with what podman said."""


@dataclasses.dataclass(frozen=True)
class Container:
    """A container of an invocation, as podman lists it."""

    name: str
    invocation: int
    running: bool
    # Its exit status, once it exited.
    exit_status: int | None


def container_name(invocation: int) -> str:
    """Returns the name of an invocation's container."""
    return f"penumbra-{invocation}"


def repository_of(image: str) -> str:
    """Returns an image reference's repository, without tag or digest.

    The repository of ``registry:5000/umbra:0.3.0`` is
    ``registry:5000/umbra``.
    """
    image = image.split("@", 1)[0]
    head, _, last = image.rpartition("/")
    last = last.split(":", 1)[0]
    return f"{head}/{last}" if head else last


class Podman:
    """podman's command line, on the socket at a URL."""

    def __init__(self, url: str | None = None, program: str = "podman"):
        """Runs podman, against the service at a URL when one is given."""
        self._command = [program] + ([f"--url={url}"] if url else [])

    def _run(self, *arguments: str) -> str:
        """Runs podman, and returns its stdout.

        Raises:
            PodmanError: podman failed, with its stderr.
        """
        try:
            done = subprocess.run(
                [*self._command, *arguments],
                capture_output=True,
                text=True,
                check=False,
            )
        except OSError as error:
            raise PodmanError(f"cannot run podman: {error.strerror}") from error
        if done.returncode != 0:
            raise PodmanError(
                done.stderr.strip() or f"podman exited with {done.returncode}"
            )
        return done.stdout

    def pull(self, image: str) -> None:
        """Pulls an image, unless it is there already."""
        self._run("pull", "--quiet", "--policy=missing", image)

    def run(
        self,
        invocation: int,
        job: int,
        task: str,
        image: str,
        arguments: Sequence[str],
        mounts: Sequence[str],
        gpus: bool,
    ) -> None:
        """Starts an invocation's container, detached."""
        options = [
            "run",
            "--detach",
            f"--name={container_name(invocation)}",
            f"--label={INVOCATION_LABEL}={invocation}",
            f"--label={JOB_LABEL}={job}",
            f"--label={TASK_LABEL}={task}",
            "--network=host",
            "--uts=host",
            "--user=0:0",
        ]
        if gpus:
            options.append(f"--device={GPUS}")
        options += [f"--volume={mount}:{mount}" for mount in mounts]
        self._run(*options, image, *arguments)

    def containers(self) -> list[Container]:
        """Returns the invocations' containers, running or exited."""
        listed = json.loads(
            self._run(
                "ps",
                "--all",
                f"--filter=label={INVOCATION_LABEL}",
                "--format=json",
            )
            or "[]"
        )
        containers = []
        for entry in listed:
            running = entry.get("State") == "running"
            containers.append(
                Container(
                    name=entry["Names"][0],
                    invocation=int(entry["Labels"][INVOCATION_LABEL]),
                    running=running,
                    exit_status=None if running else entry.get("ExitCode"),
                )
            )
        return containers

    def logs(self, name: str) -> list[str]:
        """Returns a container's output, each line with its time stamp."""
        done = self._run("logs", "--timestamps", name)
        return done.splitlines()

    def stop(self, name: str, grace: float) -> None:
        """Stops a container.

        podman sends SIGTERM, then SIGKILL after the grace period.
        """
        self._run("stop", f"--time={round(grace)}", name)

    def remove(self, name: str) -> None:
        """Removes a container."""
        self._run("rm", "--force", name)

    def images(self) -> list[str]:
        """Returns the images of the host, as <repository>@<digest>."""
        listed = json.loads(
            self._run("images", "--digests", "--format=json") or "[]"
        )
        images = []
        for entry in listed:
            digest = entry.get("Digest")
            for name in entry.get("Names") or ():
                if digest:
                    images.append(f"{repository_of(name)}@{digest}")
        return sorted(set(images))

    def remove_image(self, image: str) -> None:
        """Removes an image."""
        self._run("rmi", image)
