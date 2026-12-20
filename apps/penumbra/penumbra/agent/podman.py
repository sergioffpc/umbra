# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The host's containers and images, through podman's REST API.

The agent runs in a container of its own. It gets the rootless podman
socket of a user of the host, and speaks podman's libpod API over that
socket. The containers thus run in the host's podman, and the agent's
image holds no podman.

The agent asks for the libpod API at version 4.0.0, the oldest that podman
4 and podman 5 serve. podman routes every libpod call under a version
prefix, ``/v<version>/libpod/``.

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

from collections.abc import Iterator, Sequence
import dataclasses
import json
from typing import Any
import urllib.parse

import httpx

# The labels of an invocation's container.
INVOCATION_LABEL = "penumbra.invocation"
JOB_LABEL = "penumbra.job"
TASK_LABEL = "penumbra.task"
# The CDI device of every NVIDIA GPU of the host.
GPUS = "nvidia.com/gpu=all"
# The podman socket that the agent's container is given
# (apps/penumbra/README.md, "Starting an agent on each host").
DEFAULT_URL = "unix:///run/podman/podman.sock"
# The libpod API version the agent asks for, the oldest podman 5 serves.
API_VERSION = "4.0.0"
# Seconds a call may wait for podman's answer. A pull, which downloads an
# image, has no limit; a stop waits out its grace period first.
TIMEOUT = 60.0


class PodmanError(Exception):
    """A podman call that failed, with what podman said."""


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


def transport(url: str) -> tuple[httpx.HTTPTransport, str]:
    """Returns the transport to podman's service at a URL, and its base URL.

    A URL is ``unix://<path>`` for a socket, or ``tcp://<host>:<port>``.

    Raises:
        PodmanError: The URL is of another scheme.
    """
    parsed = urllib.parse.urlsplit(url)
    if parsed.scheme == "unix" and parsed.path:
        return httpx.HTTPTransport(uds=parsed.path), "http://podman"
    if parsed.scheme == "tcp" and parsed.netloc:
        return httpx.HTTPTransport(), f"http://{parsed.netloc}"
    raise PodmanError(
        f"{url} is no podman service: give unix://<path> or"
        " tcp://<host>:<port>"
    )


def json_objects(text: str) -> Iterator[Any]:
    """Yields the JSON values of a text that holds them one after another.

    A pull answers with such a stream.
    """
    decoder = json.JSONDecoder()
    position = 0
    while True:
        while position < len(text) and text[position].isspace():
            position += 1
        if position == len(text):
            return
        value, position = decoder.raw_decode(text, position)
        yield value


def log_lines(body: bytes) -> list[str]:
    """Returns the lines of a container's log, as the libpod API sends it.

    The API frames the log: each frame is a header of 8 bytes, then its
    payload. The header's first byte names the stream, 1 for stdout and 2
    for stderr, and its last 4 bytes the payload's length, big-endian. A
    payload is one line, or a part of one, which the next frames end.
    """
    text = bytearray()
    position = 0
    while position + 8 <= len(body):
        length = int.from_bytes(body[position + 4 : position + 8], "big")
        start = position + 8
        text += body[start : start + length]
        position = start + length
    return text.decode("utf-8", errors="replace").splitlines()


class Podman:
    """podman's libpod API, on the service at a URL."""

    def __init__(self, url: str = DEFAULT_URL):
        """Speaks to podman's service at a URL.

        Raises:
            PodmanError: The URL is no podman service.
        """
        self._url = url
        connection, base = transport(url)
        self._client = httpx.Client(
            transport=connection,
            base_url=f"{base}/v{API_VERSION}/libpod",
            timeout=TIMEOUT,
        )

    def close(self) -> None:
        """Closes the connections to podman."""
        self._client.close()

    def _call(
        self,
        method: str,
        path: str,
        timeout: float | None = TIMEOUT,
        **options: Any,
    ) -> httpx.Response:
        """Calls the API, and returns podman's answer.

        Raises:
            PodmanError: podman cannot be reached, or answers with an
                error, whose message it gives.
        """
        try:
            response = self._client.request(
                method, path, timeout=timeout, **options
            )
        except httpx.HTTPError as error:
            raise PodmanError(
                f"cannot reach podman at {self._url}: {error}"
            ) from error
        if response.is_error:
            raise PodmanError(error_message(response))
        return response

    def _json(self, method: str, path: str, **options: Any) -> Any:
        """Calls the API, and returns podman's answer, read as JSON.

        Raises:
            PodmanError: The call failed, or its answer is no JSON.
        """
        response = self._call(method, path, **options)
        try:
            return response.json()
        except ValueError as error:
            raise PodmanError(f"podman's answer is no JSON: {error}") from error

    def pull(self, image: str) -> None:
        """Pulls an image, unless it is there already."""
        response = self._call(
            "POST",
            "/images/pull",
            timeout=None,
            params={"reference": image, "policy": "missing", "quiet": "true"},
        )
        try:
            reports = list(json_objects(response.text))
        except ValueError as error:
            raise PodmanError(f"podman's answer is no JSON: {error}") from error
        for report in reports:
            if isinstance(report, dict) and report.get("error"):
                raise PodmanError(report["error"])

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
        """Creates an invocation's container, and starts it."""
        name = container_name(invocation)
        spec: dict[str, Any] = {
            "name": name,
            "image": image,
            "command": list(arguments),
            "labels": {
                INVOCATION_LABEL: str(invocation),
                JOB_LABEL: str(job),
                TASK_LABEL: task,
            },
            "netns": {"nsmode": "host"},
            "utsns": {"nsmode": "host"},
            "user": "0:0",
            "mounts": [
                {
                    "type": "bind",
                    "source": mount,
                    "destination": mount,
                    "options": ["rbind"],
                }
                for mount in mounts
            ],
        }
        if gpus:
            spec["devices"] = [{"path": GPUS}]
        self._call("POST", "/containers/create", json=spec)
        self._call("POST", f"/containers/{name}/start")

    def containers(self) -> list[Container]:
        """Returns the invocations' containers, running or exited."""
        listed = self._json(
            "GET",
            "/containers/json",
            params={
                "all": "true",
                "filters": json.dumps({"label": [INVOCATION_LABEL]}),
            },
        )
        containers = []
        for entry in listed or ():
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
        response = self._call(
            "GET",
            f"/containers/{name}/logs",
            params={"stdout": "true", "stderr": "true", "timestamps": "true"},
        )
        return log_lines(response.content)

    def stop(self, name: str, grace: float) -> None:
        """Stops a container.

        podman sends SIGTERM, then SIGKILL after the grace period. A
        container that has stopped already stays so.
        """
        seconds = round(grace)
        self._call(
            "POST",
            f"/containers/{name}/stop",
            timeout=seconds + TIMEOUT,
            params={"timeout": str(seconds)},
        )

    def remove(self, name: str) -> None:
        """Removes a container, running or not, if it is there."""
        self._call(
            "DELETE",
            f"/containers/{name}",
            params={"force": "true", "ignore": "true"},
        )

    def images(self) -> list[str]:
        """Returns the images of the host, as <repository>@<digest>."""
        listed = self._json("GET", "/images/json")
        images = []
        for entry in listed or ():
            digest = entry.get("Digest")
            for name in entry.get("Names") or ():
                if digest:
                    images.append(f"{repository_of(name)}@{digest}")
        return sorted(set(images))

    def remove_image(self, image: str) -> None:
        """Removes an image."""
        self._call("DELETE", "/images/" + urllib.parse.quote(image, safe="/:@"))


def error_message(response: httpx.Response) -> str:
    """Returns the message of podman's error answer.

    podman answers an error with a JSON object whose ``message`` says what
    failed.
    """
    try:
        message = response.json().get("message")
    except (ValueError, AttributeError):
        message = None
    return message or f"podman answered {response.status_code}"
