# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the user commands, against a fake engine, an engine's API over
a farm in the test's process, and a fake dry-run."""

import contextlib
import io
import json
import pathlib
import subprocess
import unittest

from fastapi import testclient

from penumbra import cli
from penumbra import client as client_module
from penumbra import models
from penumbra import token
from penumbra.commands import run_directory
from penumbra.engine import api
from tests.engine import fixtures

TOKEN = "s3cret"


class FakePodman:
    """podman on the submitting machine: an image resolves to IMAGE, and the
    dry-run gives the time codes the test sets, in a line of the schema the
    test sets, or of none."""

    def __init__(self):
        self.time_codes: list[float | None] = [1, 2, 3]
        self.schema: int | None = 1
        self.refusal: str | None = None
        self.dry_runs: list[list[str]] = []

    def resolve(self, image: str) -> str:
        del image  # Every image resolves to the same digest.
        return fixtures.IMAGE

    def dry_run(self, image, arguments, mounts):
        del image, mounts  # Unused by the fake.
        self.dry_runs.append(list(arguments))
        if self.refusal:
            return subprocess.CompletedProcess(arguments, 2, "", self.refusal)
        root = next(a for a in arguments if a.startswith("--root="))[7:]
        scene = pathlib.PurePosixPath(arguments[-1]).stem
        line = {
            "scene": scene,
            "settings": "final",
            "directory": f"{root}/{scene}/final",
            "frames": self.time_codes,
        }
        if self.schema is not None:
            line = {"schema": self.schema, **line}
        return subprocess.CompletedProcess(arguments, 0, json.dumps(line), "")


class CommandTestCase(fixtures.FarmTestCase):
    """A test whose commands reach a farm through its API, and whose farm
    mounts are directories of the test's."""

    def configure(self):
        self.mount = self.directory / "mnt"
        (self.mount / "shots").mkdir(parents=True)
        return self.configuration.model_copy(
            update={"mounts": (str(self.mount),)}
        )

    def setUp(self):
        super().setUp()
        http = testclient.TestClient(
            api.create_app(self.farm, TOKEN), headers=token.header(TOKEN)
        )
        self.client = client_module.Client(http)
        self.podman = FakePodman()
        self.scene = self.mount / "shots" / "shot010.usda"
        self.root = self.mount / "renders"

    def penumbra(self, *argv: str) -> tuple[int, str, str]:
        """Runs penumbra, and returns its status, stdout and stderr."""
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = cli.main(
                list(argv), client=self.client, podman=self.podman
            )
        return status, out.getvalue(), err.getvalue()

    def render(self, *options: str) -> tuple[int, str, str]:
        """Runs penumbra render of the scene under the root."""
        return self.penumbra(
            "render", str(self.scene), f"--root={self.root}", *options
        )

    def run_directory(self, name: str) -> pathlib.Path:
        """Returns a task's run directory."""
        return self.root / "shot010" / "final" / name


class RenderTest(CommandTestCase):
    """penumbra render checks a job, then queues it."""

    def test_tasks_are_chunks_named_as_umbra_names_run_directories(self):
        self.podman.time_codes = [1, 2, 3, 4, 5]
        status, out, err = self.render("--chunk=2")
        self.assertEqual(status, 0, err)
        self.assertIn("job 1 queued: 3 tasks", out)
        tasks = self.farm.job(1).task_list
        self.assertEqual([t.name for t in tasks], ["1-2", "3-4", "5-5"])
        self.assertEqual(tasks[0].directory, str(self.run_directory("1-2")))

    def test_a_step_names_its_tasks(self):
        self.podman.time_codes = [1, 3, 5]
        status, _, err = self.render("--frames=1..5", "--step=2", "--chunk=2")
        self.assertEqual(status, 0, err)
        self.assertEqual(
            [t.name for t in self.farm.job(1).task_list], ["1-3x2", "5-5x2"]
        )
        self.assertIn("--step=2", self.podman.dry_runs[0])
        self.introduce()
        self.assertIn("--step=2", self.take().arguments)

    def test_a_scene_outside_the_mounts_is_refused(self):
        status, _, err = self.penumbra(
            "render", "/elsewhere/shot.usda", f"--root={self.root}"
        )
        self.assertEqual(status, 2)
        self.assertIn("outside the farm's mounts", err)
        self.assertEqual(self.podman.dry_runs, [])

    def test_a_root_outside_the_mounts_is_refused(self):
        status, _, err = self.penumbra(
            "render", str(self.scene), "--root=/elsewhere"
        )
        self.assertEqual(status, 2)
        self.assertIn("the root '/elsewhere'", err)

    def test_a_dry_run_refused_is_umbras_message(self):
        self.podman.refusal = "error: render: no RenderSettings prim"
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("no RenderSettings prim", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_dry_run_of_another_schema_is_refused(self):
        self.podman.schema = 2
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("schema 2", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_dry_run_without_a_schema_is_refused(self):
        self.podman.schema = None
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("no schema", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_job_of_a_queued_jobs_run_directories_is_refused(self):
        self.assertEqual(self.render()[0], 0)
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("job 1", err)


class RunDirectoryTest(CommandTestCase):
    """Each task's run directory decides whether it is queued."""

    def test_the_run_directory_rule(self):
        self.podman.time_codes = [1, 2, 3, 4]
        completed = self.run_directory("1-1")
        completed.mkdir(parents=True)
        (completed / "stats.0001.json").write_text("{}")
        (completed / "beauty.0001.exr").write_text("")
        resumes = self.run_directory("2-2")
        resumes.mkdir()
        (resumes / "checkpoint").write_text("")
        (resumes / "beauty.0002.exr").write_text("")
        self.run_directory("3-3").mkdir()
        status, out, err = self.render()
        self.assertEqual(status, 0, err)
        self.assertIn("3 tasks, 1 resuming, 1 completed already", out)
        self.assertEqual(
            [t.name for t in self.farm.job(1).task_list],
            ["2-2", "3-3", "4-4"],
        )

    def test_a_directory_it_cannot_tell_refuses_the_job_naming_each(self):
        for name in ("1-1", "3-3"):
            refused = self.run_directory(name)
            refused.mkdir(parents=True)
            (refused / "notes.txt").write_text("a user's")
        status, _, err = self.render()
        self.assertEqual(status, 2)
        for name in ("1-1", "3-3"):
            self.assertIn(f"remove '{self.run_directory(name)}'", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_frame_without_its_stats_file_is_not_completed(self):
        directory = self.directory / "run"
        directory.mkdir()
        (directory / "stats.0001.json").write_text("{}")
        self.assertEqual(
            run_directory.classify(directory, [1, 2]),
            run_directory.TaskStart.REFUSED,
        )
        self.assertEqual(
            run_directory.classify(directory, [1]),
            run_directory.TaskStart.COMPLETED,
        )

    def test_every_task_completed_queues_nothing(self):
        self.podman.time_codes = [1]
        done = self.run_directory("1-1")
        done.mkdir(parents=True)
        (done / "stats.0001.json").write_text("{}")
        status, out, _ = self.render()
        self.assertEqual(status, 0)
        self.assertIn("nothing to render", out)
        self.assertEqual(self.farm.jobs(), [])


class WaitTest(CommandTestCase):
    """--wait exits as umbra render would."""

    def wait_for(self, status: int | None, stop: bool = False) -> int:
        """Renders a job of one task with --wait, while a host runs it to
        an exit status, or it is stopped."""
        self.podman.time_codes = [1]
        self.introduce()
        calls = []
        real = self.client.job

        def job(job_id):
            calls.append(job_id)
            if len(calls) == 1:
                assignment = self.take()
                if stop:
                    self.farm.stop_job(job_id)
                    self.report(assignment, 75)
                else:
                    self.report(assignment, status)
            return real(job_id)

        self.client.job = job
        return self.render("--wait")[0]

    def test_wait_exits_as_umbra_render_would(self):
        self.assertEqual(self.wait_for(0), 0)

    def test_a_failed_task_exits_with_one(self):
        self.assertEqual(self.wait_for(2), 1)

    def test_a_stopped_job_exits_with_seventy_five(self):
        self.assertEqual(self.wait_for(None, stop=True), 75)

    def test_a_refused_job_exits_with_two(self):
        self.podman.refusal = "error: bad"
        self.assertEqual(self.render("--wait")[0], 2)


class OtherCommandsTest(CommandTestCase):
    """status, log, stop and host."""

    def test_status_stop_log_and_host(self):
        self.assertEqual(self.render()[0], 0)
        self.introduce()
        assignment = self.take()
        self.farm.heartbeat(
            models.Heartbeat(
                host="h1", invocation=assignment.invocation, output=["hi"]
            )
        )
        status, out, _ = self.penumbra("status")
        self.assertEqual(status, 0)
        self.assertIn("running", out)
        self.assertIn("0/3", out)
        status, out, _ = self.penumbra("status", "1")
        self.assertIn("1-1", out)
        self.assertIn("h1", out)
        status, out, _ = self.penumbra("log", "1/1-1")
        self.assertIn(f"invocation {assignment.invocation}, host h1", out)
        self.assertIn("hi\n", out)
        status, out, _ = self.penumbra("log", "1")
        self.assertIn("INVOCATION", out)
        status, out, _ = self.penumbra("host")
        self.assertIn("1/1-1", out)
        self.assertEqual(self.penumbra("stop", "1/2-2")[0], 0)
        self.assertEqual(self.penumbra("stop", "1")[0], 0)
        status, _, err = self.penumbra("stop", "1/2-2")
        self.assertEqual(status, 2)
        self.assertIn("stopped: nothing to stop", err)
        self.assertEqual(self.penumbra("host", "disable", "h1")[0], 0)
        status, _, err = self.penumbra("host", "disable", "h1")
        self.assertEqual(status, 2)
        self.assertIn("disabled already", err)

    def test_a_target_that_is_neither_job_nor_task_is_a_usage_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as exited:
                cli.main(["stop", "shot010"])
        self.assertEqual(exited.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
