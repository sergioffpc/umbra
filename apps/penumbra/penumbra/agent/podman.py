# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The containers and images of a host, through podman's REST API.

The problem. The agent runs umbra in containers, on hosts where nobody has
installed umbra. An image is a package of files that holds a program and
everything it needs. A container is a program that runs with the files of an
image, apart from the rest of the machine. podman is the tool that downloads
images and runs containers. The agent has to drive podman, but it runs in a
container itself, and its own image holds no podman.

The solution. podman can also run as a service that takes HTTP requests,
through a Unix socket: a file through which programs of one machine talk. The
agent's container is given the socket of the host's podman. So the
containers that the agent asks for run beside the agent's own, not inside it:

    host
    ├── podman's service ◀── socket ── container of the agent
    └── container of umbra, penumbra-31

libpod is podman's own part of that API. podman serves its calls only under
a version number, as in ``/v4.0.0/libpod/containers/json``. The agent asks
for 4.0.0. It is the oldest version that podman 5 serves, and podman 4
serves it too (docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md).

An invocation's container. Invocation 31 runs in the container
``penumbra-31``. The container has:

- labels, small notes that podman keeps with it. They give the invocation,
  its job and its task. An agent that restarts finds its containers by them;
- the farm's mounts, the shared directories, at the same paths as on the
  host. So a path in a job means the same inside the container;
- the host's network, and the host's name. umbra names itself after the
  machine it runs on, so its messages then name the host;
- the host's GPUs. CDI, the Container Device Interface, is a file on the host
  that says which device files and libraries a GPU needs in a container. The
  NVIDIA tools write it;
- with the GPUs, OptiX's cache. Before a GPU renders, OptiX compiles umbra's
  programs for it, which takes seconds, and keeps them in a cache on disk. A
  container's own files go with it, so the cache is a named volume of
  podman's, ``penumbra-optix-cache``, which podman makes the first time and
  keeps. It is mounted at ``/var/cache/optix``, and ``OPTIX_CACHE_PATH`` tells
  OptiX to keep its cache there. The containers of a host share it, and only
  the first compiles;
- root as its user, the user with every right. That holds only inside the
  container. The host's podman is rootless: it runs as a plain user, and the
  container's root is that user on the host. So the files that umbra writes
  belong to that user.

The container of a question. The agent also asks umbra a question about the
host, in a container that lives for a few seconds: ``penumbra-question``. It
gets the host's GPUs, if the host has any, and has none of the labels, so it
is never taken for the container of an invocation. It is removed once umbra
has answered, or failed.
One that an agent left behind, since it was killed, is removed before the next
question.

podman keeps the exit status of a container that ended until somebody
removes the container. The agent removes it only once the engine has
acknowledged the report. So no exit status is lost on the way.

A container without an exit status. podman lists every container with a
number for its exit status, and that number is 0 until the container ends. 0
is also the status of an umbra that rendered every frame. So the number alone
does not tell a finished task from a container that never started. podman
gives two more facts, and the agent reads both:

- ``State``, the word for what the container does now. ``running``,
  ``paused`` and ``stopping`` say that its program has not ended;
- ``Exited``, whether podman recorded the end of its program. Only then does
  the number mean anything.

    State                         Exited   the container
    ───────────────────────────   ──────   ─────────────────────────────────
    running, paused, stopping     any      runs
    any other                     true     ended, with its exit status
    created, initialized          false    never started
    exited, stopped               false    ran, and podman lost track of it

podman loses track of a container that runs when its host goes down. podman 4
then lists it as ``created``, and podman 5 as ``exited``.
"""

from collections.abc import Callable, Iterator, Sequence
import dataclasses
import json
import threading
from typing import Any
import urllib.parse

import httpx

# The labels of an invocation's container.
INVOCATION_LABEL = "penumbra.invocation"
JOB_LABEL = "penumbra.job"
TASK_LABEL = "penumbra.task"
# The CDI device of every NVIDIA GPU of the host.
GPUS = "nvidia.com/gpu=all"
# The named volume that keeps OptiX's cache of the host, and where a
# container with the GPUs mounts it (apps/penumbra/README.md, "OptiX's
# cache").
OPTIX_CACHE_VOLUME = "penumbra-optix-cache"
OPTIX_CACHE_PATH = "/var/cache/optix"
# The podman socket that the agent's container is given
# (apps/penumbra/README.md, "Starting an agent by hand").
DEFAULT_URL = "unix:///run/podman/podman.sock"
# The version of the libpod API that the agent asks for: the oldest that
# podman 5 serves.
API_VERSION = "4.0.0"
# The container in which umbra answers a question of the agent.
QUESTION_CONTAINER = "penumbra-question"
# How long umbra may take to answer a question, in seconds.
QUESTION_LIMIT = 120.0
# How long a call may wait for podman's answer, in seconds. A pull has no
# limit, since it downloads an image. A stop may take its grace period more.
TIMEOUT = 60.0
# The states of a container whose program has not ended. A stopping one got
# SIGTERM, and umbra may still write its checkpoint.
RUNNING_STATES = frozenset({"running", "paused", "stopping"})


class PodmanError(Exception):
    """A call of podman that failed, with podman's message."""


class NotFound(PodmanError):
    """A call about a container or an image that podman does not have."""


@dataclasses.dataclass(frozen=True)
class Container:
    """A container of an invocation, as podman lists it."""

    name: str
    invocation: int
    running: bool
    # Its exit status. None while it runs, and None if podman recorded no end
    # of it: it never started, or podman lost track of it.
    exit_status: int | None


@dataclasses.dataclass(frozen=True)
class System:
    """podman's version and the host's OS. Each is None when podman does not
    say."""

    podman: str | None
    # The name of the OS, as /etc/os-release gives its ID: "ubuntu".
    os: str | None
    # The release of the OS: "26.04".
    release: str | None


def container_name(invocation: int) -> str:
    """Returns the name of an invocation's container."""
    return f"penumbra-{invocation}"


def repository_of(image: str) -> str:
    """Returns the repository of an image reference: its part without the
    tag or the digest.

    A repository holds the versions of one image. A tag, such as ``:0.3.0``,
    names one of them. A digest, such as ``@sha256:00…``, names one by its
    contents. The repository of ``registry:5000/umbra:0.3.0`` is
    ``registry:5000/umbra``.
    """
    image = image.split("@", 1)[0]
    head, _, last = image.rpartition("/")
    last = last.split(":", 1)[0]
    return f"{head}/{last}" if head else last


def split_tag(name: str) -> tuple[str, str]:
    """Returns the repository and the tag of an image's name.

    The tag of ``registry:5000/penumbra-agent:current`` is ``current``. The
    ``:`` of the registry's port is not the tag's, since a ``/`` follows it.
    A name without a tag has ``latest``, as podman gives it.
    """
    head, colon, tag = name.rpartition(":")
    if not colon or "/" in tag:
        return name, "latest"
    return head, tag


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

    The API sends the log in pieces, called frames. They have nothing to do
    with the frames of an animation. Each is a header of 8 bytes, then the
    text:

        byte    0         1  2  3    4  5  6  7    8 …
                stream    0  0  0    length        text

    The stream is 1 for stdout and 2 for stderr. The length is that of the
    text in bytes, its highest byte first. The text is one line, or a part of
    a line that the next frames go on with.

    Args:
        body: The body of podman's answer.
    """
    text = bytearray()
    position = 0
    while position + 8 <= len(body):
        length = int.from_bytes(body[position + 4 : position + 8], "big")
        start = position + 8
        text += body[start : start + length]
        position = start + length
    return text.decode("utf-8", errors="replace").splitlines()


class Background[T]:
    """Work for podman that goes on while the agent does other work.

    podman answers a pull only once the download of the image has ended,
    which can take many minutes. So a thread of its own waits for the answer. A
    thread is a part of a program that runs beside the others. The agent's own
    thread looks from time to time whether the work has ended.

    Nothing cancels the work. If the agent no longer wants an image, its
    download goes on, and the agent removes the image later, as it does any
    other that no job uses.
    """

    def __init__(self, work: Callable[[], T]):
        """Starts the work.

        Args:
            work: Does the work, and returns its result. It raises PodmanError
                if it fails.
        """
        self._work = work
        self._ended = threading.Event()
        self._result: T | None = None
        # Why the work failed. None once it has succeeded. The first value
        # stays only if the thread dies of an error in the code.
        self._error: str | None = "it ended on an unexpected error"
        # Python ends a program without waiting for its daemon threads. So
        # the agent can end while the work goes on.
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self) -> None:
        """Does the work, in the thread, and notes how it ended."""
        try:
            self._result = self._work()
            self._error = None
        except PodmanError as error:
            self._error = str(error)
        finally:
            self._ended.set()

    def wait(self, seconds: float) -> bool:
        """Waits for the end of the work, for so many seconds at most.

        Returns:
            Whether the work is done. False while it goes on.

        Raises:
            PodmanError: The work failed.
        """
        if not self._ended.wait(seconds):
            return False
        if self._error is not None:
            raise PodmanError(self._error)
        return True

    @property
    def result(self) -> T | None:
        """What the work returned. None until ``wait`` says that it is done."""
        return self._result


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

        Args:
            method: The HTTP method.
            path: The path of the call under ``/v<version>/libpod``.
            timeout: How long to wait for podman, in seconds. None waits
                without a limit.
            **options: What httpx takes besides, such as ``params``.

        Raises:
            NotFound: podman does not have what the call is about.
            PodmanError: podman cannot be reached, or answers with another
                error. The exception carries podman's message.
        """
        try:
            response = self._client.request(
                method, path, timeout=timeout, **options
            )
        except httpx.HTTPError as error:
            raise PodmanError(
                f"cannot reach podman at {self._url}: {error}"
            ) from error
        if response.status_code == 404:
            raise NotFound(error_message(response))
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

    def pull(self, image: str) -> Background[None]:
        """Starts to download an image, unless the host has it already.

        The method returns at once. What it returns tells when the host has
        the image, and whether the download failed.
        """
        return Background(lambda: self._download(image))

    def ask(
        self, image: str, arguments: Sequence[str], gpus: bool = True
    ) -> Background[str]:
        """Starts to ask umbra a question about the host, in a container.

        The method returns at once. What it returns tells when umbra has
        answered, and then gives what umbra printed on stdout. It fails if the
        image cannot be downloaded, the container cannot start, or umbra exits
        with another status than 0.

        Args:
            image: umbra's image, downloaded unless the host has it.
            arguments: The arguments of umbra.
            gpus: Whether the container gets the host's GPUs. A host without
                any has no CDI device of them, and podman would refuse it.
        """
        return Background(lambda: self._answer(image, arguments, gpus))

    def _answer(self, image: str, arguments: Sequence[str], gpus: bool) -> str:
        """Runs umbra in the container of a question, and returns its stdout.

        The container is gone when the method returns.

        Raises:
            PodmanError: umbra did not run, or failed.
        """
        self._download(image)
        self.remove(QUESTION_CONTAINER)
        spec = {
            "name": QUESTION_CONTAINER,
            "image": image,
            "command": list(arguments),
            # umbra needs no network here. But a network of the container's
            # own needs a program that the host may lack.
            "netns": {"nsmode": "host"},
            "user": "0:0",
        }
        if gpus:
            spec["devices"] = [{"path": GPUS}]
        try:
            self._call("POST", "/containers/create", json=spec)
            self._call("POST", f"/containers/{QUESTION_CONTAINER}/start")
            status = self._json(
                "POST",
                f"/containers/{QUESTION_CONTAINER}/wait",
                timeout=QUESTION_LIMIT,
            )
            if status != 0:
                raise PodmanError(
                    f"umbra {" ".join(arguments)} exited with {status}: "
                    + " ".join(self._printed(QUESTION_CONTAINER, "stderr"))
                )
            return "\n".join(self._printed(QUESTION_CONTAINER, "stdout"))
        finally:
            self.remove(QUESTION_CONTAINER)

    def _printed(self, name: str, stream: str) -> list[str]:
        """Returns the lines that a container printed on one of its streams.

        Args:
            name: The container's name.
            stream: ``stdout`` or ``stderr``.
        """
        response = self._call(
            "GET", f"/containers/{name}/logs", params={stream: "true"}
        )
        return log_lines(response.content)

    def _download(self, image: str) -> None:
        """Downloads an image, and returns once the host has it.

        podman answers a pull that failed with 200, the status of success.
        The error is in the reports of the answer's body.

        Raises:
            PodmanError: The pull failed.
        """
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
        """Creates an invocation's container, and starts it.

        Args:
            invocation: The invocation's id, which names the container.
            job: The id of its job.
            task: The name of its task.
            image: The job's image, by digest.
            arguments: The arguments of umbra.
            mounts: The farm's mounts.
            gpus: Whether the container gets the host's GPUs, and OptiX's
                cache with them.

        Raises:
            PodmanError: The container cannot be created, or cannot start.
        """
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
            spec["volumes"] = [
                {"Name": OPTIX_CACHE_VOLUME, "Dest": OPTIX_CACHE_PATH}
            ]
            spec["env"] = {"OPTIX_CACHE_PATH": OPTIX_CACHE_PATH}
        self._call("POST", "/containers/create", json=spec)
        self._call("POST", f"/containers/{name}/start")

    def containers(self) -> list[Container]:
        """Returns the containers of invocations, running or not.

        Their label tells them from the host's other containers.
        """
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
            running = entry.get("State") in RUNNING_STATES
            ended = not running and entry.get("Exited", False)
            containers.append(
                Container(
                    name=entry["Names"][0],
                    invocation=int(entry["Labels"][INVOCATION_LABEL]),
                    running=running,
                    exit_status=entry["ExitCode"] if ended else None,
                )
            )
        return containers

    def logs(self, name: str) -> list[str]:
        """Returns all that a container printed, each line with its time
        stamp.
        """
        response = self._call(
            "GET",
            f"/containers/{name}/logs",
            params={"stdout": "true", "stderr": "true", "timestamps": "true"},
        )
        return log_lines(response.content)

    def stop(self, name: str, grace: float) -> None:
        """Stops a container, and returns once it has ended.

        podman sends SIGTERM, then SIGKILL after the grace period. A
        container that has ended already stays as it is.

        Args:
            name: The container's name.
            grace: The grace period, in seconds, rounded to a whole number.
        """
        seconds = round(grace)
        self._call(
            "POST",
            f"/containers/{name}/stop",
            timeout=seconds + TIMEOUT,
            params={"timeout": str(seconds)},
        )

    def remove(self, name: str) -> None:
        """Removes a container, running or not. A missing one is no error."""
        self._call(
            "DELETE",
            f"/containers/{name}",
            params={"force": "true", "ignore": "true"},
        )

    def images(self) -> list[str]:
        """Returns the images of the host, as <repository>@<digest>.

        An image without a digest or a name is left out.
        """
        listed = self._json("GET", "/images/json")
        images = []
        for entry in listed or ():
            digest = entry.get("Digest")
            for name in entry.get("Names") or ():
                if digest:
                    images.append(f"{repository_of(name)}@{digest}")
        return sorted(set(images))

    def digest(self, image: str) -> str | None:
        """Returns the digest of an image, which any reference may name.

        ``images`` lists the image under the same digest. None if the host does
        not have the image, or if it has no digest.
        """
        try:
            found = self._json(
                "GET",
                "/images/" + urllib.parse.quote(image, safe="/:@") + "/json",
            )
        except NotFound:
            return None
        return found.get("Digest") or None

    def tag(self, image: str, target: str) -> None:
        """Gives an image a name, ``<repository>:<tag>``, which it then holds.

        An image that held the name before loses it. So the name moves from
        one image to the other.

        Args:
            image: The image, by any reference.
            target: The name.
        """
        repository, tag = split_tag(target)
        self._call(
            "POST",
            "/images/" + urllib.parse.quote(image, safe="/:@") + "/tag",
            params={"repo": repository, "tag": tag},
        )

    def system(self) -> System:
        """Returns podman's version and the host's OS, as podman gives them.

        The agent's own container has the files of the penumbra image, so
        only podman sees the host's OS.

        Raises:
            PodmanError: podman did not answer.
        """
        info = self._json("GET", "/info") or {}
        host = info.get("host") or {}
        distribution = host.get("distribution") or {}
        return System(
            podman=(info.get("version") or {}).get("Version") or None,
            os=distribution.get("distribution") or None,
            release=distribution.get("version") or None,
        )

    def remove_image(self, image: str) -> None:
        """Removes an image, given as <repository>@<digest>."""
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
