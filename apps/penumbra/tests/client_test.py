# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the engine's public API, through the command line's client,
against SQLite."""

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
    """A test with the API over a farm of its own, and a client of it that
    records every call it makes."""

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
        farm = self.client.farm()
        self.assertEqual(farm.mounts, list(self.configuration.mounts))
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

    def test_a_task_name_with_a_step_and_a_fraction(self):
        submission = fixtures.job(frames=(1,))
        submission.tasks[0].name = "1-2.5x0.5"
        job = self.client.submit(submission)
        self.assertEqual(
            self.client.task(job.id, "1-2.5x0.5").name, "1-2.5x0.5"
        )


class RefusalTest(ClientTestCase):
    """The engine refuses only what its state shows: 401 and 409."""

    def test_a_call_without_the_farm_token_is_401(self):
        anonymous = client_module.Client(testclient.TestClient(self.app))
        with self.assertRaises(client_module.ClientError) as refused:
            anonymous.jobs()
        self.assertEqual(refused.exception.status, 401)

    def test_a_job_of_a_queued_jobs_run_directories_is_409(self):
        first = self.client.submit(fixtures.job())
        with self.assertRaises(client_module.ClientError) as refused:
            self.client.submit(fixtures.job())
        self.assertEqual(refused.exception.status, 409)
        self.assertIn(f"job {first.id}", refused.exception.message)

    def test_a_job_is_not_checked_again(self):
        submission = fixtures.job()
        submission.scene = "/nowhere/missing.usda"
        submission.image = "an image the engine never resolves"
        self.assertEqual(
            self.client.submit(submission).state, models.JobState.QUEUED
        )

    def test_stopping_what_cannot_stop_is_409_saying_why(self):
        job = self.client.submit(fixtures.job(frames=(1,)))
        self.introduce()
        self.run_a_task(0)
        with self.assertRaises(client_module.ClientError) as refused:
            self.client.stop_job(job.id)
        self.assertEqual(refused.exception.status, 409)
        self.assertIn("completed", refused.exception.message)


class OpenApiTest(ClientTestCase):
    """The OpenAPI description lists every public call, and no agent's."""

    def paths(self) -> dict:
        """Returns the paths of the OpenAPI description the engine serves."""
        response = testclient.TestClient(self.app).get("/openapi.json")
        self.assertEqual(response.status_code, 200)
        return response.json()["paths"]

    def test_it_lists_every_public_call_and_no_agent_call(self):
        paths = self.paths()
        self.assertFalse([path for path in paths if "/agent" in path])
        public = {
            ("GET", "/farm"),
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
        }
        routes = {(method, f"{api.PREFIX}{path}") for method, path in public}
        listed = {
            (method.upper(), path)
            for path, operations in paths.items()
            for method in operations
        }
        self.assertEqual(listed, routes)

    def test_every_error_is_described(self):
        for path, operations in self.paths().items():
            for method, operation in operations.items():
                self.assertIn("401", operation["responses"], (method, path))

    def test_the_client_calls_nothing_outside_the_public_api(self):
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
    """The output of a job, streamed as it comes, by a real server."""

    def test_the_output_of_a_job_streams_as_it_comes(self):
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
