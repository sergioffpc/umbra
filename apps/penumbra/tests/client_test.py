# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the public API, called with the command line's own client.

The API runs over a farm of the test, with a database of its own. So each test
goes the whole way that a command does, but for the network.
"""

import inspect
import re
import threading
import unittest

from fastapi import testclient
import httpx

from penumbra import client as client_module
from penumbra import models
from penumbra import token
from penumbra.engine import api
from tests import server
from tests.engine import fixtures

TOKEN = "s3cret"


class ClientTestCase(fixtures.FarmTestCase):
    """A test with an engine's API of its own, and a client of it.

    ``calls`` records the method and the path of every call that the client
    makes.
    """

    def setUp(self):
        super().setUp()
        self.app = api.create_app(self.farm, TOKEN)
        self.calls: list[tuple[str, str]] = []
        http = testclient.TestClient(self.app, headers=token.header(TOKEN))
        http.event_hooks["request"] = [self.record]
        self.client = client_module.Client(http)

    def record(self, request) -> None:
        """Records the method and path of a call."""
        self.calls.append((request.method, request.url.path))

    def run_a_task(self, status: int) -> models.Assignment:
        """Has a host take the next task and exit with a status."""
        assignment = self.take()
        self.farm.heartbeat(
            models.Heartbeat(
                host="h1",
                invocation=assignment.invocation,
                output=[f"task {assignment.task}"],
            )
        )
        self.report(assignment, status)
        return assignment


class PublicCallsTest(ClientTestCase):
    """Each public call, as the command line makes it."""

    def test_each_public_call(self):
        """Each method of the client but ``follow`` makes its call, and reads
        the answer into its model.

        The test submits a job, runs one task, asks for everything that can be
        shown, stops a task and the job, and disables and enables the host.
        """
        farm = self.client.farm()
        self.assertEqual(farm.mounts, list(self.configuration.mounts))
        self.assertEqual(self.client.farm_view().mounts, farm.mounts)
        needs = self.client.host_needs()
        self.assertEqual(needs.mounts, list(self.configuration.mounts))
        job = self.client.submit(fixtures.job(frames=(1, 2, 3)))
        self.assertEqual(job.state, models.JobState.QUEUED)
        self.assertEqual([j.id for j in self.client.jobs()], [job.id])
        self.introduce()
        assignment = self.run_a_task(0)
        detail = self.client.job(job.id)
        self.assertEqual(
            [t.state for t in detail.task_list],
            [models.TaskState.COMPLETED] + [models.TaskState.QUEUED] * 2,
        )
        self.assertEqual(
            self.client.task(job.id, "1-1").state, models.TaskState.COMPLETED
        )
        self.assertEqual(len(self.client.invocations(job.id)), 1)
        self.assertEqual(len(self.client.invocations(job.id, "1-1")), 1)
        self.assertEqual(
            self.client.output(assignment.invocation), "task 1-1\n"
        )
        self.assertEqual(
            self.client.stop_task(job.id, "2-2").state,
            models.TaskState.STOPPED,
        )
        self.assertEqual(
            self.client.stop_job(job.id).state, models.JobState.STOPPED
        )
        self.assertEqual([h.name for h in self.client.hosts()], ["h1"])
        self.assertEqual(
            self.client.disable("h1").state, models.HostState.DISABLED
        )
        self.assertEqual(
            self.client.enable("h1").state, models.HostState.ENABLED
        )
        self.assertEqual(
            self.client.set_destination("h1", "farm@h1").destination,
            "farm@h1",
        )
        self.assertEqual(self.client.hosts()[0].destination, "farm@h1")

    def test_a_task_name_with_a_step_and_a_fraction(self):
        """A task's name reaches the engine whole, as one segment of the path.

        The name ``1-2.5x0.5`` holds dots and a step.
        """
        submission = fixtures.job(frames=(1,))
        submission.tasks[0].name = "1-2.5x0.5"
        job = self.client.submit(submission)
        self.assertEqual(
            self.client.task(job.id, "1-2.5x0.5").name, "1-2.5x0.5"
        )


class RefusalTest(ClientTestCase):
    """What the engine refuses, and what it does not look at.

    It refuses a call without the token, and one that makes no sense for the
    farm's state. It does not check a job that its client resolved.
    """

    def test_a_call_without_the_farm_token_is_401(self):
        """The engine answers 401 to a call without the farm token."""
        anonymous = client_module.Client(testclient.TestClient(self.app))
        with self.assertRaises(client_module.ClientError) as refused:
            anonymous.jobs()
        self.assertEqual(refused.exception.status, 401)

    def test_a_job_of_a_queued_jobs_run_directories_is_409(self):
        """A job whose run directories a queued job holds gets 409.

        The message names the queued job.
        """
        first = self.client.submit(fixtures.job())
        with self.assertRaises(client_module.ClientError) as refused:
            self.client.submit(fixtures.job())
        self.assertEqual(refused.exception.status, 409)
        self.assertIn(f"job {first.id}", refused.exception.message)

    def test_a_job_after_an_unknown_job_is_409(self):
        """A job whose after names no job of the engine gets 409."""
        with self.assertRaises(client_module.ClientError) as refused:
            self.client.submit(fixtures.denoise(after=41))
        self.assertEqual(refused.exception.status, 409)
        self.assertIn("no job 41", refused.exception.message)

    def test_fields_that_do_not_fit_the_kind_are_422(self):
        """A render without tasks, a denoise with tasks or a layer, and an
        encode with frames, on GPUs or with an empty layer, get 422."""
        render = fixtures.job().model_dump()
        denoise = fixtures.denoise().model_dump()
        encode = fixtures.encode().model_dump()
        for body in (
            {**render, "tasks": []},
            {**render, "frames": "1..2"},
            {**denoise, "tasks": render["tasks"]},
            {**denoise, "layer": "umbraDenoise"},
            {**encode, "tasks": render["tasks"]},
            {**encode, "frames": "1..2"},
            {**encode, "device_kind": "gpu"},
            {**encode, "layer": ""},
        ):
            with self.subTest(body=body):
                response = testclient.TestClient(
                    self.app, headers=token.header(TOKEN)
                ).post("/api/v1/jobs", json=body)
                self.assertEqual(response.status_code, 422)

    def test_a_job_is_not_checked_again(self):
        """The engine does not check a resolved job again.

        A job with a missing scene and an image the engine never resolves is
        queued.
        """
        submission = fixtures.job()
        submission.scene = "/nowhere/missing.usda"
        submission.image = "an image the engine never resolves"
        self.assertEqual(
            self.client.submit(submission).state, models.JobState.QUEUED
        )

    def test_stopping_what_cannot_stop_is_409_saying_why(self):
        """The engine answers 409 to a stop with nothing to stop, and says why.

        The message of a completed job says that it is completed.
        """
        job = self.client.submit(fixtures.job(frames=(1,)))
        self.introduce()
        self.run_a_task(0)
        with self.assertRaises(client_module.ClientError) as refused:
            self.client.stop_job(job.id)
        self.assertEqual(refused.exception.status, 409)
        self.assertIn("completed", refused.exception.message)


class OpenApiTest(ClientTestCase):
    """The OpenAPI document, which tells other programs how to call the API."""

    def paths(self) -> dict:
        """Returns the paths of the OpenAPI description the engine serves."""
        response = testclient.TestClient(self.app).get("/openapi.json")
        self.assertEqual(response.status_code, 200)
        return response.json()["paths"]

    def test_it_lists_every_public_call_and_no_agent_call(self):
        """The OpenAPI description lists every public call, and no agent's.

        The listed methods and paths equal the public calls exactly.
        """
        paths = self.paths()
        self.assertFalse([path for path in paths if "/agent" in path])
        public = {
            ("GET", "/farm"),
            ("GET", "/farm/host"),
            ("GET", "/farm/view"),
            ("POST", "/jobs"),
            ("GET", "/jobs"),
            ("GET", "/jobs/{job}"),
            ("POST", "/jobs/{job}/stop"),
            ("GET", "/jobs/{job}/invocations"),
            ("GET", "/jobs/{job}/tasks/{task}"),
            ("POST", "/jobs/{job}/tasks/{task}/stop"),
            ("GET", "/jobs/{job}/tasks/{task}/invocations"),
            ("GET", "/invocations/{invocation}/output"),
            ("GET", "/output"),
            ("GET", "/hosts"),
            ("POST", "/hosts/{host}/disable"),
            ("POST", "/hosts/{host}/enable"),
            ("PUT", "/hosts/{host}/destination"),
        }
        routes = {(method, f"{api.PREFIX}{path}") for method, path in public}
        listed = {
            (method.upper(), path)
            for path, operations in paths.items()
            for method in operations
        }
        self.assertEqual(listed, routes)

    def test_a_submission_describes_its_kind_and_after(self):
        """The description of a job's submission says what after does."""
        response = testclient.TestClient(self.app).get("/openapi.json")
        fields = response.json()["components"]["schemas"]["JobSubmission"][
            "properties"
        ]
        self.assertIn("kind", fields)
        self.assertIn("refuses an id that it", fields["after"]["description"])

    def test_every_error_is_described(self):
        """Every call of the OpenAPI description describes its 401."""
        for path, operations in self.paths().items():
            for method, operation in operations.items():
                self.assertIn("401", operation["responses"], (method, path))

    def test_the_client_calls_nothing_outside_the_public_api(self):
        """The client calls nothing outside the public API.

        So another program can do all that the command line does. The test runs
        every public method of the client, the stream too. Each call it makes
        is one that the OpenAPI document lists. The test also names every
        method of the client, so it fails when someone adds one without
        running it here.
        """
        PublicCallsTest.test_each_public_call(self)
        with server.serve(self.app) as url:
            http = httpx.Client(
                base_url=url,
                headers=token.header(TOKEN),
                event_hooks={"request": [self.record]},
            )
            self.addCleanup(http.close)
            lines = client_module.Client(http).follow()
            threading.Timer(0.5, self.farm.disable, ["h1"]).start()
            self.assertIn("disabled", next(lines).text)
            lines.close()
        methods = {
            name
            for name, _ in inspect.getmembers(
                client_module.Client, inspect.isfunction
            )
            if not name.startswith("_")
        } - {"connect", "close"}
        self.assertEqual(
            methods,
            {
                "farm",
                "farm_view",
                "host_needs",
                "submit",
                "jobs",
                "job",
                "stop_job",
                "task",
                "stop_task",
                "invocations",
                "output",
                "follow",
                "hosts",
                "disable",
                "enable",
                "set_destination",
            },
        )
        templates = [
            (
                method.upper(),
                re.compile(
                    "^" + re.sub(r"\\{[^}]+\\}", "[^/]+", re.escape(path)) + "$"
                ),
            )
            for path, operations in self.paths().items()
            for method in operations
        ]
        for method, path in self.calls:
            self.assertTrue(
                any(m == method and t.match(path) for m, t in templates),
                f"{method} {path} is not a public call",
            )


class StreamTest(fixtures.FarmTestCase):
    """A real server streams the output of a job as it comes."""

    def test_the_output_of_a_job_streams_as_it_comes(self):
        """The stream of a job gives its output and events as they come.

        Two things are not in it: what the job printed before the call, and
        what another job prints. The first line is the job's new output, and
        the second is the event that its task completed.
        """
        app = api.create_app(self.farm, TOKEN)
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        other = self.farm.submit(fixtures.job("other", (1,))).id
        self.introduce("h1")
        self.introduce("h2")
        mine = self.take("h1")
        theirs = self.take("h2")
        self.farm.heartbeat(
            models.Heartbeat(
                host="h1", invocation=mine.invocation, output=["before"]
            )
        )
        with server.serve(app) as url:
            client = client_module.Client.connect(url, TOKEN)
            self.addCleanup(client.close)
            lines = client.follow([job])
            for host, assignment, text in (
                ("h2", theirs, "not mine"),
                ("h1", mine, "rendered frame 1"),
            ):
                self.farm.heartbeat(
                    models.Heartbeat(
                        host=host,
                        invocation=assignment.invocation,
                        output=[text],
                    )
                )
            first = next(lines)
            self.report(mine, 0)
            event = next(lines)
            lines.close()
        self.assertEqual(first.kind, models.OutputKind.OUTPUT)
        self.assertEqual(
            (first.job, first.task, first.host, first.text),
            (job, "1-1", "h1", "rendered frame 1"),
        )
        self.assertEqual(event.kind, models.OutputKind.EVENT)
        self.assertIn("completed", event.text)
        self.assertNotEqual(event.job, other)


if __name__ == "__main__":
    unittest.main()
