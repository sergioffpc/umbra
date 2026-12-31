# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the engine's HTTP API, with requests as an agent or a script sends
them.

tests.client_test has the public calls, through the command line's client.
"""

import threading
import unittest
from unittest import mock

from fastapi import testclient
import sqlalchemy as sa

import penumbra
from penumbra import token
from penumbra.engine import api
from tests.engine import fixtures

TOKEN = "s3cret"


class ApiTestCase(fixtures.FarmTestCase):
    """A test with the API over a farm of its own."""

    def setUp(self):
        super().setUp()
        self.client = testclient.TestClient(api.create_app(self.farm, TOKEN))
        self.client.headers.update(token.header(TOKEN))

    def agent(self, path: str, body: dict):
        """Makes a call of the agents' API, and returns the answer."""
        return self.client.post(f"{api.PREFIX}/agent/{path}", json=body)

    def introduce_over_http(self, host: str = "h1", version: str | None = None):
        """Introduces a host over HTTP."""
        return self.agent(
            "introduce",
            {
                "host": host,
                "version": version or penumbra.__version__,
                "cpus": 8,
                "gpus": 0,
                "memory": 1 << 30,
            },
        )


class TokenTest(ApiTestCase):
    """The engine answers nothing without the farm token."""

    def test_every_call_without_the_token_is_refused(self):
        """Every call without the farm token is refused with 401.

        Public calls and an agent's call, with no token or a wrong one, all get
        the one error shape, which names the farm token.
        """
        for headers in ({}, token.header("wrong")):
            for method, path in (
                ("get", "/farm"),
                ("get", "/jobs"),
                ("get", "/hosts"),
                ("post", "/agent/take"),
            ):
                response = self.client.request(
                    method,
                    f"{api.PREFIX}{path}",
                    headers={"Authorization": ""} | headers,
                    json={"host": "h1"},
                )
                self.assertEqual(response.status_code, 401, path)
                self.assertEqual(response.json()["error"]["status"], 401)
                self.assertIn("farm token", response.json()["error"]["message"])


class VersionTest(ApiTestCase):
    """The engine refuses an agent of another version, naming both."""

    def test_an_agent_of_another_version_is_refused(self):
        """An agent of another version is refused with 409.

        The message names both versions.
        """
        response = self.introduce_over_http(version="9.9.9")
        self.assertEqual(response.status_code, 409)
        message = response.json()["error"]["message"]
        self.assertIn("9.9.9", message)
        self.assertIn(penumbra.__version__, message)

    def test_an_agent_of_the_engines_version_is_welcome(self):
        """An agent of the engine's version is welcome.

        The answer gives the farm's mounts.
        """
        response = self.introduce_over_http()
        self.assertEqual(response.status_code, 200, response.text)
        self.assertEqual(
            response.json()["mounts"], list(self.configuration.mounts)
        )


class AgentTest(ApiTestCase):
    """An agent's life, over HTTP."""

    def test_an_agent_takes_beats_and_reports(self):
        """An agent takes a task, sends a heartbeat and reports, over HTTP.

        The host takes the job's one task, and then gets no other. The answer to
        the heartbeat lists the job's image as one to keep, and counts the line
        that the heartbeat sent. The report of 0 completes the job, and the line
        is in the output.
        """
        submitted = self.client.post(
            f"{api.PREFIX}/jobs",
            json=fixtures.job(frames=(1,)).model_dump(),
        )
        self.assertEqual(submitted.status_code, 201, submitted.text)
        job_id = submitted.json()["id"]
        self.introduce_over_http()
        assignment = self.agent("take", {"host": "h1"}).json()
        self.assertEqual(assignment["task"], "1-1")
        self.assertIsNone(self.agent("take", {"host": "h1"}).json())
        beat = self.agent(
            "heartbeat",
            {
                "host": "h1",
                "invocation": assignment["invocation"],
                "output": ["Rendered frame 1"],
            },
        ).json()
        self.assertEqual(
            beat,
            {
                "stop": False,
                "running": assignment["invocation"],
                "lines": 1,
                "images": [fixtures.IMAGE],
            },
        )
        self.agent(
            "report",
            {
                "host": "h1",
                "invocation": assignment["invocation"],
                "exit_status": 0,
            },
        )
        job = self.client.get(f"{api.PREFIX}/jobs/{job_id}").json()
        self.assertEqual(job["state"], "completed")
        invocation = assignment["invocation"]
        output = self.client.get(
            f"{api.PREFIX}/invocations/{invocation}/output"
        )
        self.assertEqual(output.text, "Rendered frame 1\n")

    def test_a_heartbeat_of_a_host_never_introduced_is_not_found(self):
        """A heartbeat of a host that never introduced itself is not found.

        The answer is 404, in the one error shape.
        """
        response = self.agent("heartbeat", {"host": "nobody"})
        self.assertEqual(response.status_code, 404)
        self.assertEqual(
            response.json(),
            {"error": {"status": 404, "message": "no host nobody"}},
        )


class HostDevicesTest(ApiTestCase):
    """The hosts' software and devices, over HTTP."""

    def test_the_hosts_serve_what_the_agent_sent(self):
        """An agent sends the software and the devices, and GET /hosts serves
        them, as the agent sent them."""
        system = fixtures.SYSTEM.model_dump(mode="json")
        devices = fixtures.devices().model_dump(mode="json")
        introduced = self.agent(
            "introduce",
            {
                "host": "h1",
                "version": penumbra.__version__,
                "cpus": 64,
                "gpus": 0,
                "memory": 256 << 30,
                "system": system,
            },
        )
        self.assertEqual(introduced.status_code, 200, introduced.text)
        beat = self.agent("heartbeat", {"host": "h1", "devices": devices})
        self.assertEqual(beat.status_code, 200, beat.text)
        host = self.client.get(f"{api.PREFIX}/hosts").json()[0]
        self.assertEqual(host["system"], system)
        self.assertEqual(host["devices"], devices)

    def test_a_host_not_yet_described_serves_null(self):
        """A host whose agent sent neither serves null for both."""
        self.introduce_over_http()
        host = self.client.get(f"{api.PREFIX}/hosts").json()[0]
        self.assertIsNone(host["system"])
        self.assertIsNone(host["devices"])


class SweepTest(ApiTestCase):
    """The engine sweeps the farm while the API runs."""

    def test_the_sweeps_go_on_after_the_database_failed(self):
        """A sweep that the database fails does not end the sweeps.

        A server of a database may restart while the engine runs. The first
        sweep fails here, and the engine sweeps again.
        """
        swept = threading.Event()
        failure = sa.exc.OperationalError("SELECT 1", {}, OSError("gone"))
        outcomes = [failure, None]

        def sweep():
            if outcomes and outcomes.pop(0):
                raise failure
            swept.set()

        with mock.patch.object(self.farm, "sweep", sweep):
            with testclient.TestClient(
                api.create_app(self.farm, TOKEN, sweep=0.01)
            ):
                self.assertTrue(swept.wait(30))


if __name__ == "__main__":
    unittest.main()
