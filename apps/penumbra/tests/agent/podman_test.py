# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the agent's calls to podman: the requests that it sends, and what it
makes of the answers.

A fake podman service answers on a Unix socket, as the host's podman does. It
records each request, and gives each the answer that the test set. So the
tests need no podman, and run no container. They do not show that a real
podman answers the same way.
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
    # The service answers once this is set. None answers at once.
    held_by: threading.Event | None = None


def answer_json(value, status: int = 200) -> Answer:
    """Returns an answer of a JSON value."""
    return Answer(status, json.dumps(value).encode("utf-8"))


def podman_error(status: int, message: str) -> Answer:
    """Returns podman's answer to a call that failed."""
    return answer_json(
        {"cause": "error", "message": message, "response": status}, status
    )


def frame(stream: int, text: str) -> bytes:
    """Returns one piece of a container's log, as the libpod API sends it.

    penumbra.agent.podman.log_lines describes the form.

    Args:
        stream: 1 for stdout, 2 for stderr.
        text: The text of the piece.
    """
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
            if answer.held_by is not None:
                answer.held_by.wait(10)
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
    """Downloading an image."""

    def test_pull_asks_for_a_missing_image_only(self):
        """A pull asks podman to download the image only if the host lacks it.

        The request names the image, with the policy ``missing``.
        """
        self.libpod.answer("POST", "/images/pull", answer_json({"id": "0a"}))
        self.assertTrue(self.podman.pull("ghcr.io/x/umbra@sha256:00").wait(10))
        request = self.libpod.requests[0]
        self.assertEqual(request.path, f"{PREFIX}/images/pull")
        self.assertEqual(
            request.query["reference"], ["ghcr.io/x/umbra@sha256:00"]
        )
        self.assertEqual(request.query["policy"], ["missing"])

    def test_a_pull_that_fails_gives_podmans_error(self):
        """A pull that fails raises podman's error.

        podman answers 200 even then, with the error in the answer's body.
        """
        self.libpod.answer(
            "POST",
            "/images/pull",
            answer_json({"error": "manifest unknown"}),
        )
        with self.assertRaisesRegex(
            podman_module.PodmanError, "manifest unknown"
        ):
            self.podman.pull("ghcr.io/x/umbra@sha256:00").wait(10)

    def test_other_calls_go_on_during_a_pull(self):
        """podman answers other calls while a pull is under way.

        The wait for the pull gives up when its time is over. Once podman
        answers the pull, the wait says that the image is here.
        """
        ended = threading.Event()
        self.addCleanup(ended.set)
        self.libpod.answer(
            "POST", "/images/pull", Answer(body=b'{"id": "0a"}', held_by=ended)
        )
        self.libpod.answer("GET", "/containers/json", answer_json([]))
        pull = self.podman.pull("ghcr.io/x/umbra@sha256:00")
        self.assertFalse(pull.wait(0.01))
        self.assertEqual(self.podman.containers(), [])
        ended.set()
        self.assertTrue(pull.wait(10))


class RunTest(PodmanTestCase):
    """Starting an invocation's container, and what podman is told of it."""

    def run_invocation(self, gpus: bool = False) -> dict:
        """Runs invocation 7 of task 1-4 of job 3.

        Returns:
            What the agent asked podman to create.
        """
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
        """The container's labels name its invocation, job and task.

        An agent that restarts finds its containers by them.
        """
        self.assertEqual(
            self.run_invocation()["labels"],
            {
                "penumbra.invocation": "7",
                "penumbra.job": "3",
                "penumbra.task": "1-4",
            },
        )

    def test_the_container_runs_on_the_hosts_network(self):
        """The container is on the host's network, not on one of its own."""
        self.assertEqual(self.run_invocation()["netns"], {"nsmode": "host"})

    def test_the_container_takes_the_hosts_name(self):
        """The container has the host's name, not one of its own.

        Linux keeps a machine's name in what it calls a UTS namespace, and the
        container shares the host's. umbra's render node then goes by the name
        of the host.
        """
        self.assertEqual(self.run_invocation()["utsns"], {"nsmode": "host"})

    def test_the_container_runs_as_its_root(self):
        """The container's user is root.

        Rootless podman makes that root the farm's user on the host.
        """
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

    def test_a_host_with_gpus_mounts_optixs_cache(self):
        """With the GPUs comes OptiX's cache, a named volume that outlives
        the container, where OPTIX_CACHE_PATH points."""
        spec = self.run_invocation(gpus=True)
        self.assertEqual(
            spec["volumes"],
            [{"Name": "penumbra-optix-cache", "Dest": "/var/cache/optix"}],
        )
        self.assertEqual(spec["env"], {"OPTIX_CACHE_PATH": "/var/cache/optix"})

    def test_a_host_without_gpus_mounts_no_cache(self):
        """A host without a GPU has no OptiX cache to keep."""
        spec = self.run_invocation(gpus=False)
        self.assertNotIn("volumes", spec)
        self.assertNotIn("env", spec)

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


class AskTest(PodmanTestCase):
    """Asking umbra a question about the host, in a container of its own."""

    NAME = "/containers/penumbra-question"

    def ask(self, status: int = 0, gpus: bool = True) -> str:
        """Asks umbra for its devices.

        Args:
            status: The exit status of umbra.
            gpus: Whether the container gets the host's GPUs.

        Returns:
            What umbra printed on stdout.
        """
        self.libpod.answer("POST", "/images/pull", answer_json({"id": "0a"}))
        self.libpod.answer("DELETE", self.NAME, answer_json([]))
        self.libpod.answer(
            "POST", "/containers/create", answer_json({"Id": "c0"}, 201)
        )
        self.libpod.answer("POST", f"{self.NAME}/start", Answer(204))
        self.libpod.answer("POST", f"{self.NAME}/wait", answer_json(status))
        self.libpod.answer(
            "GET", f"{self.NAME}/logs", Answer(body=frame(1, "a line\n"))
        )
        question = self.podman.ask("umbra:latest", ("devices", "--json"), gpus)
        self.assertTrue(question.wait(10))
        return question.result

    def removals(self) -> list[int]:
        """Returns the places of the removals among the requests."""
        return [
            place
            for place, request in enumerate(self.libpod.requests)
            if request.method == "DELETE"
        ]

    def test_the_answer_is_what_umbra_printed(self):
        """The answer is umbra's stdout, without its stderr or time stamps."""
        self.assertEqual(self.ask(), "a line")
        query = self.libpod.requests[-2].query
        self.assertEqual(query, {"stdout": ["true"]})

    def test_the_container_has_the_gpus_and_no_label(self):
        """The container has the host's GPUs and network, and no label.

        So the agent does not take it for the container of an invocation.
        """
        self.ask()
        spec = next(
            request.json()
            for request in self.libpod.requests
            if request.path.endswith("/create")
        )
        self.assertEqual(spec["image"], "umbra:latest")
        self.assertEqual(spec["command"], ["devices", "--json"])
        self.assertEqual(spec["devices"], [{"path": "nvidia.com/gpu=all"}])
        self.assertEqual(spec["netns"], {"nsmode": "host"})
        self.assertNotIn("labels", spec)

    def test_a_host_without_gpus_gives_the_question_none(self):
        """The container of a host without GPUs asks podman for no device.

        Such a host has no CDI device of them, which podman would refuse.
        """
        self.ask(gpus=False)
        spec = next(
            request.json()
            for request in self.libpod.requests
            if request.path.endswith("/create")
        )
        self.assertNotIn("devices", spec)

    def test_the_container_does_not_stay_behind(self):
        """The container is removed at the end, and an older one before it."""
        self.ask()
        paths = [request.path for request in self.libpod.requests]
        create = paths.index(f"{PREFIX}/containers/create")
        before, after = self.removals()
        self.assertLess(before, create)
        self.assertEqual(after, len(paths) - 1)

    def test_an_umbra_that_fails_gives_its_error(self):
        """An umbra that fails gives its status and message as the error.

        The container is removed all the same.
        """
        with self.assertRaisesRegex(
            podman_module.PodmanError, "exited with 1: a line"
        ):
            self.ask(status=1)
        self.assertEqual(self.removals()[-1], len(self.libpod.requests) - 1)

    def test_an_image_that_cannot_be_pulled_starts_nothing(self):
        """A failed download gives podman's error, and no container."""
        self.libpod.answer(
            "POST", "/images/pull", answer_json({"error": "manifest unknown"})
        )
        with self.assertRaisesRegex(
            podman_module.PodmanError, "manifest unknown"
        ):
            self.podman.ask("umbra:latest", ()).wait(10)
        self.assertEqual(len(self.libpod.requests), 1)


class ContainersTest(PodmanTestCase):
    """Listing the containers."""

    def test_the_invocations_containers_are_listed_by_their_label(self):
        """The list holds the containers with an invocation's label.

        The one that exited is there too, with its exit status. The one that
        runs has none.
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
                        "Exited": False,
                        "ExitCode": 0,
                    },
                    {
                        "Names": ["penumbra-8"],
                        "Labels": {"penumbra.invocation": "8"},
                        "State": "exited",
                        "Exited": True,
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

    def test_only_a_container_that_ended_has_an_exit_status(self):
        """Only a container that ended has an exit status.

        podman gives an ExitCode of 0 to every other. One that never started
        has no exit status, and does not run. One that stops or is paused still
        runs. One that was running when its host went down is "exited" once
        the host is back, with no exit status.
        """
        for state, exited, code, running, status in (
            ("created", False, 0, False, None),
            ("initialized", False, 0, False, None),
            ("running", False, 0, True, None),
            ("paused", False, 0, True, None),
            ("stopping", False, 0, True, None),
            ("stopped", True, 0, False, 0),
            ("exited", True, 137, False, 137),
            ("exited", False, 0, False, None),
            ("removing", True, 75, False, 75),
            ("removing", False, 0, False, None),
        ):
            with self.subTest(state=state, exited=exited):
                self.libpod.answer(
                    "GET",
                    "/containers/json",
                    answer_json(
                        [
                            {
                                "Names": ["penumbra-7"],
                                "Labels": {"penumbra.invocation": "7"},
                                "State": state,
                                "Exited": exited,
                                "ExitCode": code,
                            }
                        ]
                    ),
                )
                self.assertEqual(
                    self.podman.containers(),
                    [podman_module.Container("penumbra-7", 7, running, status)],
                )


class LogsTest(PodmanTestCase):
    """Reading what a container printed."""

    def test_the_log_is_read_from_its_frames_with_time_stamps(self):
        """The log's lines are put together from the pieces podman sends.

        The first piece is a whole line. The second has no newline at its end,
        so the third goes on with the same line.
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
    """Stopping a container."""

    def test_stop_gives_the_grace_period(self):
        """A stop gives podman the grace period, in whole seconds.

        A grace period of 299.6 s is given as 300.
        """
        self.libpod.answer("POST", "/containers/penumbra-7/stop", Answer(204))
        self.podman.stop("penumbra-7", 299.6)
        self.assertEqual(self.libpod.requests[0].query["timeout"], ["300"])

    def test_a_stopped_container_stays_stopped(self):
        """To stop a container that has stopped already is no error.

        podman answers 304, "not modified".
        """
        self.libpod.answer("POST", "/containers/penumbra-7/stop", Answer(304))
        self.podman.stop("penumbra-7", 300)


class RemoveTest(PodmanTestCase):
    """Removing a container."""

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
    """Listing and removing images."""

    def test_images_are_listed_by_repository_and_digest(self):
        """An image is listed by its repository and digest, without its tag.

        An image without a digest, as one built on the host, is left out.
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

    def test_the_digest_of_a_tag(self):
        """A tag gives the digest of its image, and none if it is missing."""
        self.libpod.answer(
            "GET",
            "/images/ghcr.io/x/umbra:latest/json",
            answer_json({"Digest": "sha256:01"}),
        )
        self.assertEqual(
            self.podman.digest("ghcr.io/x/umbra:latest"), "sha256:01"
        )
        self.assertIsNone(self.podman.digest("ghcr.io/x/umbra:0.1.0"))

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


class TagTest(PodmanTestCase):
    """Moving a name to an image."""

    def test_a_tag_names_the_repository_and_the_tag(self):
        """A tag sends the image in the path, and the name split in two.

        The ``:`` of a registry's port stays in the repository.
        """
        image = "ghcr.io/sergioffpc/penumbra:9.9.9"
        self.libpod.answer(
            "POST", f"/images/{image}/tag", Answer(201, b"", "text/plain")
        )
        self.podman.tag(image, "localhost:5000/penumbra-agent:current")
        request = self.libpod.requests[0]
        self.assertEqual(request.path, f"{PREFIX}/images/{image}/tag")
        self.assertEqual(
            request.query,
            {"repo": ["localhost:5000/penumbra-agent"], "tag": ["current"]},
        )

    def test_a_name_without_a_tag_is_latest(self):
        """A name without a tag gets ``latest``, as podman gives it."""
        self.assertEqual(
            podman_module.split_tag("localhost:5000/penumbra-agent"),
            ("localhost:5000/penumbra-agent", "latest"),
        )

    def test_a_tag_that_fails_gives_podmans_error(self):
        """A tag of an image that the host lacks fails with podman's message."""
        self.libpod.answer(
            "POST",
            "/images/penumbra/tag",
            podman_error(404, "penumbra: image not known"),
        )
        with self.assertRaises(podman_module.PodmanError) as failed:
            self.podman.tag("penumbra", "localhost/penumbra-agent:current")
        self.assertIn("image not known", str(failed.exception))


class SystemTest(PodmanTestCase):
    """podman's version and the host's OS."""

    def test_the_system_is_read_from_podmans_info(self):
        """podman's info gives its version, and the OS and its release."""
        self.libpod.answer(
            "GET",
            "/info",
            answer_json(
                {
                    "host": {
                        "distribution": {
                            "distribution": "ubuntu",
                            "version": "26.04",
                        },
                        "kernel": "6.17.0-8-generic",
                    },
                    "version": {"Version": "5.4.2"},
                }
            ),
        )
        self.assertEqual(
            self.podman.system(),
            podman_module.System(podman="5.4.2", os="ubuntu", release="26.04"),
        )

    def test_what_podman_does_not_say_is_unknown(self):
        """A fact that podman's info lacks is None, and no error."""
        self.libpod.answer("GET", "/info", answer_json({"host": {}}))
        self.assertEqual(
            self.podman.system(),
            podman_module.System(podman=None, os=None, release=None),
        )


class ErrorTest(PodmanTestCase):
    """The calls that fail."""

    def test_an_error_gives_podmans_message(self):
        """The error raised has the message of podman's answer."""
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
        """A URL that is neither unix:// nor tcp:// is refused."""
        with self.assertRaises(podman_module.PodmanError):
            podman_module.Podman("ssh://farm@host/run/podman/podman.sock")


if __name__ == "__main__":
    unittest.main()
