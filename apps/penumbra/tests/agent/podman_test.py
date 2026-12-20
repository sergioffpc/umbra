# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the agent's calls of podman's libpod API.

A fake libpod service answers on a Unix socket, as the host's podman does.
It records each request, and answers each with what its test set.
"""

from collections.abc import Iterator
import contextlib
import dataclasses
import gc
import http.server
import json
import os
import pathlib
import socketserver
import tempfile
import threading
import unittest
import urllib.parse
import warnings

from penumbra.agent import podman as podman_module

PREFIX = f"/v{podman_module.API_VERSION}/libpod"


@dataclasses.dataclass
class Request:
    """A request the fake service received."""

    method: str
    path: str
    query: dict[str, list[str]]
    body: bytes

    def json(self):
        """Returns the request's body, as JSON."""
        return json.loads(self.body)


@dataclasses.dataclass
class Answer:
    """What the fake service answers to a method and path."""

    status: int = 200
    body: bytes = b""
    content_type: str = "application/json"


def answer_json(value, status: int = 200) -> Answer:
    """Returns an answer of a JSON value."""
    return Answer(status, json.dumps(value).encode("utf-8"))


def podman_error(status: int, message: str) -> Answer:
    """Returns podman's answer to a call that failed."""
    return answer_json(
        {"cause": "error", "message": message, "response": status}, status
    )


def frame(stream: int, text: str) -> bytes:
    """Returns a frame of a container's log, as the libpod API sends it."""
    payload = text.encode("utf-8")
    return bytes([stream, 0, 0, 0]) + len(payload).to_bytes(4, "big") + payload


class FakeLibpod:
    """The requests and answers of the fake libpod service."""

    def __init__(self):
        self.requests: list[Request] = []
        self.answers: dict[tuple[str, str], Answer] = {}

    def answer(self, method: str, path: str, answer: Answer) -> None:
        """Sets the answer to a method and a path under the API's prefix."""
        self.answers[(method, PREFIX + path)] = answer


class UnixHTTPServer(
    socketserver.ThreadingMixIn, socketserver.UnixStreamServer
):
    """An HTTP server on a Unix socket."""

    daemon_threads = True


def handler_of(libpod: FakeLibpod) -> type[http.server.BaseHTTPRequestHandler]:
    """Returns a request handler that serves the fake libpod service."""

    class Handler(http.server.BaseHTTPRequestHandler):
        """Records a request, and sends the answer its test set."""

        protocol_version = "HTTP/1.1"

        def address_string(self) -> str:
            return "podman.sock"

        def log_message(self, *_) -> None:
            pass

        def serve(self) -> None:
            url = urllib.parse.urlsplit(self.path)
            length = int(self.headers.get("Content-Length") or 0)
            libpod.requests.append(
                Request(
                    self.command,
                    url.path,
                    urllib.parse.parse_qs(url.query),
                    self.rfile.read(length),
                )
            )
            answer = libpod.answers.get(
                (self.command, url.path),
                podman_error(404, f"no answer for {url.path}"),
            )
            self.send_response(answer.status)
            self.send_header("Content-Type", answer.content_type)
            self.send_header("Content-Length", str(len(answer.body)))
            self.end_headers()
            self.wfile.write(answer.body)

        # http.server names a method's handler do_<METHOD>, which is no
        # valid method name.
        # pylint: disable=invalid-name
        def do_GET(self) -> None:
            self.serve()

        def do_POST(self) -> None:
            self.serve()

        def do_DELETE(self) -> None:
            self.serve()

        # pylint: enable=invalid-name

    return Handler


@contextlib.contextmanager
def serve() -> Iterator[tuple[FakeLibpod, str]]:
    """Serves a fake libpod service on a Unix socket.

    The context gives the service and its URL.
    """
    libpod = FakeLibpod()
    with tempfile.TemporaryDirectory() as directory:
        socket = pathlib.Path(directory) / "podman.sock"
        server = UnixHTTPServer(os.fspath(socket), handler_of(libpod))
        thread = threading.Thread(
            target=server.serve_forever, args=(0.01,), daemon=True
        )
        thread.start()
        try:
            yield libpod, f"unix://{socket}"
        finally:
            server.shutdown()
            server.server_close()
            thread.join(10)


class PodmanTestCase(unittest.TestCase):
    """A test of the agent's podman, on a fake libpod service."""

    def setUp(self):
        context = serve()
        self.libpod, url = context.__enter__()
        self.addCleanup(context.__exit__, None, None, None)
        self.podman = podman_module.Podman(url)
        self.addCleanup(self.podman.close)


class PullTest(PodmanTestCase):

    def test_pull_asks_for_a_missing_image_only(self):
        """A pull downloads the image only when the host lacks it."""
        self.libpod.answer("POST", "/images/pull", answer_json({"id": "0a"}))
        self.podman.pull("ghcr.io/x/umbra@sha256:00")
        request = self.libpod.requests[0]
        self.assertEqual(request.path, f"{PREFIX}/images/pull")
        self.assertEqual(
            request.query["reference"], ["ghcr.io/x/umbra@sha256:00"]
        )
        self.assertEqual(request.query["policy"], ["missing"])

    def test_a_pull_that_fails_gives_podmans_error(self):
        """podman answers a failed pull with 200, and the error in its
        report.
        """
        self.libpod.answer(
            "POST",
            "/images/pull",
            answer_json({"error": "manifest unknown"}),
        )
        with self.assertRaisesRegex(
            podman_module.PodmanError, "manifest unknown"
        ):
            self.podman.pull("ghcr.io/x/umbra@sha256:00")


class RunTest(PodmanTestCase):

    def run_invocation(self, gpus: bool = False) -> dict:
        """Runs invocation 7 of task 1-4 of job 3, and returns its spec."""
        self.libpod.answer(
            "POST", "/containers/create", answer_json({"Id": "c0"}, 201)
        )
        self.libpod.answer("POST", "/containers/penumbra-7/start", Answer(204))
        self.podman.run(
            7,
            3,
            "1-4",
            "umbra@sha256:00",
            ["render", "/mnt/shots/a.usda"],
            ["/mnt/renders"],
            gpus=gpus,
        )
        return self.libpod.requests[0].json()

    def test_the_container_is_created_then_started(self):
        """A run creates the container, then starts it."""
        self.run_invocation()
        self.assertEqual(
            [
                (request.method, request.path)
                for request in self.libpod.requests
            ],
            [
                ("POST", f"{PREFIX}/containers/create"),
                ("POST", f"{PREFIX}/containers/penumbra-7/start"),
            ],
        )

    def test_the_container_runs_the_image_with_the_arguments(self):
        """The container runs umbra's image, with the task's arguments."""
        spec = self.run_invocation()
        self.assertEqual(spec["name"], "penumbra-7")
        self.assertEqual(spec["image"], "umbra@sha256:00")
        self.assertEqual(spec["command"], ["render", "/mnt/shots/a.usda"])

    def test_the_labels_name_the_invocation_job_and_task(self):
        """An agent that restarts finds its invocations by their labels."""
        self.assertEqual(
            self.run_invocation()["labels"],
            {
                "penumbra.invocation": "7",
                "penumbra.job": "3",
                "penumbra.task": "1-4",
            },
        )

    def test_the_container_runs_on_the_hosts_network(self):
        """An invocation reaches the cluster: its container is on the host's
        network.
        """
        self.assertEqual(self.run_invocation()["netns"], {"nsmode": "host"})

    def test_the_container_takes_the_hosts_name(self):
        """An invocation's render node takes the machine's name: its container
        shares the host's UTS namespace.
        """
        self.assertEqual(self.run_invocation()["utsns"], {"nsmode": "host"})

    def test_the_container_runs_as_its_root(self):
        """Rootless podman maps the container's root to the farm's user."""
        self.assertEqual(self.run_invocation()["user"], "0:0")

    def test_the_mounts_are_at_the_same_paths(self):
        """Each of the farm's mounts is bound at its own path."""
        self.assertEqual(
            self.run_invocation()["mounts"],
            [
                {
                    "type": "bind",
                    "source": "/mnt/renders",
                    "destination": "/mnt/renders",
                    "options": ["rbind"],
                }
            ],
        )

    def test_a_host_with_gpus_gives_them_through_cdi(self):
        """A host with GPUs gives them all, through their CDI device."""
        self.assertEqual(
            self.run_invocation(gpus=True)["devices"],
            [{"path": "nvidia.com/gpu=all"}],
        )

    def test_a_host_without_gpus_gives_no_device(self):
        """A host without a GPU gives the container no device."""
        self.assertNotIn("devices", self.run_invocation(gpus=False))

    def test_a_container_that_cannot_be_created_gives_podmans_error(self):
        """A failed create raises podman's message, and starts nothing."""
        self.libpod.answer(
            "POST",
            "/containers/create",
            podman_error(500, "the container name is already in use"),
        )
        with self.assertRaisesRegex(
            podman_module.PodmanError, "the container name is already in use"
        ):
            self.podman.run(7, 3, "1-4", "umbra", [], [], gpus=False)
        self.assertEqual(len(self.libpod.requests), 1)


class ContainersTest(PodmanTestCase):

    def test_the_invocations_containers_are_listed_by_their_label(self):
        """The list holds every container with an invocation's label, exited
        ones too.
        """
        self.libpod.answer(
            "GET",
            "/containers/json",
            answer_json(
                [
                    {
                        "Names": ["penumbra-7"],
                        "Labels": {"penumbra.invocation": "7"},
                        "State": "running",
                        "ExitCode": 0,
                    },
                    {
                        "Names": ["penumbra-8"],
                        "Labels": {"penumbra.invocation": "8"},
                        "State": "exited",
                        "ExitCode": 75,
                    },
                ]
            ),
        )
        self.assertEqual(
            self.podman.containers(),
            [
                podman_module.Container("penumbra-7", 7, True, None),
                podman_module.Container("penumbra-8", 8, False, 75),
            ],
        )
        query = self.libpod.requests[0].query
        self.assertEqual(query["all"], ["true"])
        self.assertEqual(
            json.loads(query["filters"][0]), {"label": ["penumbra.invocation"]}
        )


class LogsTest(PodmanTestCase):

    def test_the_log_is_read_from_its_frames_with_time_stamps(self):
        """Each frame holds a line of stdout or stderr, after its time stamp;
        a frame without a newline is part of a line.
        """
        self.libpod.answer(
            "GET",
            "/containers/penumbra-7/logs",
            Answer(
                body=frame(1, "2026-12-20T10:00:00Z frame 1\n")
                + frame(2, "2026-12-20T10:00:01Z warn")
                + frame(2, "ing\n"),
                content_type="application/octet-stream",
            ),
        )
        self.assertEqual(
            self.podman.logs("penumbra-7"),
            ["2026-12-20T10:00:00Z frame 1", "2026-12-20T10:00:01Z warning"],
        )
        query = self.libpod.requests[0].query
        self.assertEqual(query["stdout"], ["true"])
        self.assertEqual(query["stderr"], ["true"])
        self.assertEqual(query["timestamps"], ["true"])


class StopTest(PodmanTestCase):

    def test_stop_gives_the_grace_period(self):
        """podman sends SIGKILL after the grace period, in whole seconds."""
        self.libpod.answer("POST", "/containers/penumbra-7/stop", Answer(204))
        self.podman.stop("penumbra-7", 299.6)
        self.assertEqual(self.libpod.requests[0].query["timeout"], ["300"])

    def test_a_stopped_container_stays_stopped(self):
        """podman answers 304 for a container that has stopped already."""
        self.libpod.answer("POST", "/containers/penumbra-7/stop", Answer(304))
        self.podman.stop("penumbra-7", 300)


class RemoveTest(PodmanTestCase):

    def test_remove_forces_and_ignores_a_missing_container(self):
        """A container is removed running or not, and a missing one is no
        error.
        """
        self.libpod.answer(
            "DELETE", "/containers/penumbra-7", answer_json([{"Id": "c0"}])
        )
        self.podman.remove("penumbra-7")
        request = self.libpod.requests[0]
        self.assertEqual(request.query["force"], ["true"])
        self.assertEqual(request.query["ignore"], ["true"])


class ImagesTest(PodmanTestCase):

    def test_images_are_listed_by_repository_and_digest(self):
        """Each name of an image gives its repository, with the image's
        digest.
        """
        self.libpod.answer(
            "GET",
            "/images/json",
            answer_json(
                [
                    {
                        "Names": ["ghcr.io/x/umbra:0.3.0"],
                        "Digest": "sha256:01",
                    },
                    {"Names": ["localhost/built:1"]},
                ]
            ),
        )
        self.assertEqual(self.podman.images(), ["ghcr.io/x/umbra@sha256:01"])

    def test_an_image_is_removed_by_its_reference(self):
        """An image is removed by its repository and digest."""
        self.libpod.answer(
            "DELETE",
            "/images/ghcr.io/x/umbra@sha256:01",
            answer_json({"Deleted": ["0a"]}),
        )
        self.podman.remove_image("ghcr.io/x/umbra@sha256:01")
        self.assertEqual(
            self.libpod.requests[0].path,
            f"{PREFIX}/images/ghcr.io/x/umbra@sha256:01",
        )


class ErrorTest(PodmanTestCase):

    def test_an_error_gives_podmans_message(self):
        """podman's error answer gives its message to the PodmanError."""
        self.libpod.answer(
            "DELETE",
            "/images/umbra@sha256:01",
            podman_error(409, "image is in use by a container"),
        )
        with self.assertRaisesRegex(
            podman_module.PodmanError, "^image is in use by a container$"
        ):
            self.podman.remove_image("umbra@sha256:01")

    def test_an_unreachable_service_is_an_error(self):
        """A socket that nothing serves raises a PodmanError."""
        # httpcore leaves the socket of a failed connection to the garbage
        # collector, which warns of it.
        with (
            tempfile.TemporaryDirectory() as directory,
            warnings.catch_warnings(),
        ):
            warnings.simplefilter("ignore", ResourceWarning)
            podman = podman_module.Podman(f"unix://{directory}/podman.sock")
            with self.assertRaisesRegex(
                podman_module.PodmanError, "cannot reach podman"
            ):
                podman.containers()
            podman.close()
            gc.collect()

    def test_a_url_of_another_scheme_is_refused(self):
        """Only a Unix socket or a TCP address names a podman service."""
        with self.assertRaises(podman_module.PodmanError):
            podman_module.Podman("ssh://farm@host/run/podman/podman.sock")


if __name__ == "__main__":
    unittest.main()
