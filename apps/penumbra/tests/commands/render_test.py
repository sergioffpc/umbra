# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the user commands, from the arguments to what they print.

Each command calls the API of a farm in the test's process. ``penumbra
render`` also needs podman, to run umbra's dry run. A fake podman answers in
its place, with the line that umbra would print.
"""

import contextlib
import io
import json
import pathlib
import subprocess
import unittest

from fastapi import testclient

import penumbra
from penumbra import cli
from penumbra import client as client_module
from penumbra import models
from penumbra import token
from penumbra.commands import render as render_module
from penumbra.commands import run_directory
from penumbra.engine import api
from tests.engine import fixtures

TOKEN = "s3cret"


class RecordingLocalPodman(render_module.LocalPodman):
    """podman on the user's machine, which records its arguments and runs
    nothing.
    """

    def __init__(self):
        super().__init__()
        self.arguments: list[tuple[str, ...]] = []

    def _run(self, *arguments: str) -> subprocess.CompletedProcess[str]:
        self.arguments.append(arguments)
        return subprocess.CompletedProcess(arguments, 0, "", "")


class LocalPodmanTest(unittest.TestCase):
    """How the dry run is started."""

    def test_the_dry_run_takes_the_hosts_network_and_name(self):
        """The dry run's container has the machine's network and name.

        The container of a task has them too.
        """
        podman = RecordingLocalPodman()
        podman.dry_run("umbra@sha256:00", ["render", "--dry-run"], [])
        self.assertIn("--network=host", podman.arguments[0])
        self.assertIn("--uts=host", podman.arguments[0])


class FakePodman:
    """podman on the user's machine, faked.

    Every image has the digest of fixtures.IMAGE. The dry run of umbra render
    prints the time codes that the test sets. Each dry run prints the build
    that the test sets: penumbra's own by default, or none. With ``refusal``
    set, umbra refuses the job with that message. The dry run of umbra encode
    names the movie of the scene, and refuses it without --overwrite while
    ``movie_exists`` is set, as umbra does.
    """

    def __init__(self):
        self.time_codes: list[float | None] = [1, 2, 3]
        self.build: dict[str, str] | None = {
            "version": penumbra.__version__,
            "commit": penumbra.__commit__,
        }
        self.refusal: str | None = None
        self.movie_exists = False
        # The kind of each checkpoint, by its run directory's name.
        self.checkpoints: dict[str, str | None] = {}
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
        }
        if arguments[0] == "render":
            line |= {"frames": self.time_codes, "checkpoints": self.checkpoints}
        if arguments[0] == "encode":
            movie = f"{line["directory"]}/{scene}-beauty.mp4"
            if self.movie_exists and "--overwrite" not in arguments:
                return subprocess.CompletedProcess(
                    arguments,
                    2,
                    "",
                    f"error: encode: '{movie}' exists already; give"
                    " --overwrite to replace it",
                )
            line |= {"movies": [movie]}
        if self.build is not None:
            line = {**self.build, **line}
        return subprocess.CompletedProcess(arguments, 0, json.dumps(line), "")


class CommandTestCase(fixtures.FarmTestCase):
    """A test whose commands reach a farm through its API.

    The farm's one mount is a directory of the test, so that the test can put
    files into run directories.
    """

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
        """A task holds --chunk frames, named as umbra names its run directory.

        Five frames with --chunk=2 give the tasks 1-2, 3-4 and 5-5, each in its
        own run directory under the root.
        """
        self.podman.time_codes = [1, 2, 3, 4, 5]
        status, out, err = self.render("--chunk=2")
        self.assertEqual(status, 0, err)
        self.assertIn("job 1 queued: 3 tasks", out)
        tasks = self.farm.job(1).task_list
        self.assertEqual([t.name for t in tasks], ["1-2", "3-4", "5-5"])
        self.assertEqual(tasks[0].directory, str(self.run_directory("1-2")))

    def test_a_step_names_its_tasks(self):
        """A step other than 1 names the tasks, and reaches umbra.

        The frames 1, 3 and 5 with a step of 2 give the tasks 1-3x2 and 5-5x2.
        Both the dry-run and the assignment carry --step=2.
        """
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
        """A scene outside the farm's mounts is a usage error.

        The command refuses it before any dry-run.
        """
        status, _, err = self.penumbra(
            "render", "/elsewhere/shot.usda", f"--root={self.root}"
        )
        self.assertEqual(status, 2)
        self.assertIn("outside the farm's mounts", err)
        self.assertEqual(self.podman.dry_runs, [])

    def test_a_root_outside_the_mounts_is_refused(self):
        """A root outside the farm's mounts is a usage error, which names it."""
        status, _, err = self.penumbra(
            "render", str(self.scene), "--root=/elsewhere"
        )
        self.assertEqual(status, 2)
        self.assertIn("the root '/elsewhere'", err)

    def test_a_dry_run_refused_is_umbras_message(self):
        """A dry-run that umbra refuses is a usage error, with umbra's message.

        No job reaches the engine.
        """
        self.podman.refusal = "error: render: no RenderSettings prim"
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("no RenderSettings prim", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_dry_run_of_penumbras_own_build_is_queued(self):
        """A dry-run line of penumbra's version and commit queues the job."""
        status, _, err = self.render()
        self.assertEqual(status, 0, err)
        self.assertEqual(len(self.farm.jobs()), 1)

    def test_a_dry_run_of_another_version_is_refused(self):
        """A dry-run line of another version is a usage error.

        No job is queued, and the message names both builds and says that the
        job's image must hold penumbra's release.
        """
        self.podman.build = {
            "version": "0.0.1",
            "commit": penumbra.__commit__,
        }
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("umbra 0.0.1", err)
        self.assertIn(f"penumbra {penumbra.__version__}", err)
        self.assertIn("penumbra's release", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_dry_run_of_another_commit_is_refused(self):
        """A dry-run line of penumbra's version at another commit is a usage
        error, which names the commit.
        """
        self.podman.build = {
            "version": penumbra.__version__,
            "commit": "0123456789abcdef0123456789abcdef01234567",
        }
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("0123456789abcdef0123456789abcdef01234567", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_dry_run_without_a_build_is_refused(self):
        """A dry-run line without a version and a commit is a usage error.

        The message says that the line names no build, and no job is queued.
        """
        self.podman.build = None
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("names no build", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_job_of_a_queued_jobs_run_directories_is_refused(self):
        """A job whose run directories a queued job holds is a usage error.

        Rendering the same job twice refuses the second, naming job 1.
        """
        self.assertEqual(self.render()[0], 0)
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn("job 1", err)


def stats(*kinds: str) -> str:
    """Returns the stats file of a frame that devices of these kinds
    rendered.
    """
    return json.dumps(
        {
            "render_nodes": [
                {"devices": [{"name": f"{kind}0", "kind": kind}]}
                for kind in kinds
            ]
        }
    )


class DeviceKindTest(CommandTestCase):
    """A job has one kind of device, and refuses work of the other."""

    def test_a_job_is_for_cpus_by_default(self):
        """A job without --devices is for CPUs, and the dry run is told so."""
        self.assertEqual(self.render()[0], 0)
        self.assertEqual(self.farm.job(1).device_kind, models.DeviceKind.CPU)
        self.assertIn("--devices=all,cpu", self.podman.dry_runs[0])

    def test_devices_gives_the_jobs_kind(self):
        """--devices=all,gpu submits a job for GPUs."""
        self.assertEqual(self.render("--devices=all,gpu")[0], 0)
        self.assertEqual(self.farm.job(1).device_kind, models.DeviceKind.GPU)
        self.assertIn("--devices=all,gpu", self.podman.dry_runs[0])

    def test_any_other_devices_are_a_usage_error(self):
        """A device's name, none, or a value without both words is refused.

        The message says what to write instead.
        """
        for value in ("gpu0", "none,cpu", "none", "all", "gpu", "all,tpu"):
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                with self.assertRaises(SystemExit) as exited:
                    cli.main(["render", "a.usda", f"--devices={value}"])
            self.assertEqual(exited.exception.code, 2)
            self.assertIn("write all,cpu or all,gpu", err.getvalue())

    def test_a_checkpoint_of_the_other_kind_refuses_the_job(self):
        """A checkpoint of the other kind refuses the job.

        The message names the run directory, its kind, and the --devices that
        goes on with it.
        """
        directory = self.run_directory("2-2")
        directory.mkdir(parents=True)
        (directory / "checkpoint.0002").write_text("")
        self.podman.checkpoints = {"2-2": "gpu"}
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn(f"'{directory}' holds work of GPU devices", err)
        self.assertIn("--devices=all,gpu", err)
        self.assertIn("--root", err)
        self.assertEqual(self.farm.jobs(), [])
        status, out, err = self.render("--devices=all,gpu")
        self.assertEqual(status, 0, err)
        self.assertIn("1 resuming", out)

    def test_a_checkpoint_of_no_known_kind_is_left_to_umbra(self):
        """A checkpoint whose kind umbra cannot tell does not refuse the job.

        umbra decides on the host.
        """
        directory = self.run_directory("1-1")
        directory.mkdir(parents=True)
        (directory / "checkpoint.0001").write_text("")
        self.podman.checkpoints = {"1-1": None}
        self.assertEqual(self.render()[0], 0)

    def test_frames_of_the_other_kind_refuse_the_job(self):
        """Frames of the other kind refuse the job, also in completed tasks.

        Tasks 1-1 and 3-3 completed on GPUs, and the message names both.
        """
        for name, frame in (("1-1", 1), ("3-3", 3)):
            directory = self.run_directory(name)
            directory.mkdir(parents=True)
            (directory / f"stats.000{frame}.json").write_text(
                stats("gpu", "gpu")
            )
        status, _, err = self.render()
        self.assertEqual(status, 2)
        for name in ("1-1", "3-3"):
            self.assertIn(f"'{self.run_directory(name)}' holds work", err)
        self.assertEqual(self.farm.jobs(), [])
        status, out, err = self.render("--devices=all,gpu")
        self.assertEqual(status, 0, err)
        self.assertIn("2 completed already", out)

    def test_the_frames_beside_a_checkpoint_count(self):
        """The frames written before a checkpoint give their kind too."""
        self.podman.time_codes = [1, 2]
        directory = self.run_directory("1-2")
        directory.mkdir(parents=True)
        (directory / "checkpoint.0002").write_text("")
        (directory / "stats.0001.json").write_text(stats("gpu"))
        self.podman.checkpoints = {"1-2": None}
        self.assertEqual(self.render("--chunk=2")[0], 2)

    def test_a_stats_file_that_is_no_json_tells_no_kind(self):
        """A stats file that cannot be read as umbra's gives no kind."""
        for text in ("", "[]", '{"render_nodes": 1}', "{}"):
            path = self.directory / "stats.0001.json"
            path.write_text(text)
            self.assertEqual(run_directory.frame_kinds(self.directory), set())

    def test_status_shows_the_kind_and_why_a_job_waits(self):
        """status shows each job's kind, and why a GPU job waits."""
        self.introduce(gpus=0)
        self.assertEqual(self.render("--devices=all,gpu")[0], 0)
        for arguments in (("status",), ("status", "1")):
            _, out, _ = self.penumbra(*arguments)
            self.assertIn("gpu", out)
            self.assertIn("no enabled host has a GPU", out)
        self.introduce("h2")
        self.assertNotIn("no enabled host", self.penumbra("status")[1])


class RunDirectoryTest(CommandTestCase):
    """Each task's run directory decides whether it is queued."""

    def test_the_run_directory_rule(self):
        """Each task's run directory decides whether the task is queued.

        Of four tasks, the completed one is not queued. The one with the
        checkpoint of a frame resumes, and the empty and missing ones start.
        """
        self.podman.time_codes = [1, 2, 3, 4]
        completed = self.run_directory("1-1")
        completed.mkdir(parents=True)
        (completed / "stats.0001.json").write_text("{}")
        (completed / "beauty.0001.exr").write_text("")
        resumes = self.run_directory("2-2")
        resumes.mkdir()
        (resumes / "checkpoint.0002").write_text("")
        (resumes / "beauty.0002.exr").write_text("")
        self.run_directory("3-3").mkdir()
        status, out, err = self.render()
        self.assertEqual(status, 0, err)
        self.assertIn("3 tasks, 1 resuming, 1 completed already", out)
        self.assertEqual(
            [t.name for t in self.farm.job(1).task_list],
            ["2-2", "3-3", "4-4"],
        )

    def test_the_checkpoint_of_any_time_code_resumes(self):
        """The default time and any time code may have a checkpoint."""
        for name in ("checkpoint", "checkpoint.12.5", "checkpoint.-0003"):
            with self.subTest(name):
                directory = self.run_directory(name)
                directory.mkdir(parents=True)
                (directory / name).write_text("")
                self.assertEqual(
                    run_directory.classify(directory, [1]),
                    run_directory.TaskStart.RESUMES,
                )

    def test_a_checkpoint_not_yet_whole_does_not_resume(self):
        """A checkpoint that umbra had not finished writing is none.

        The run was killed while it wrote its first one, so its directory holds
        files and no checkpoint, and refuses the job.
        """
        directory = self.run_directory("1-1")
        directory.mkdir(parents=True)
        (directory / "checkpoint.0001.tmp").write_text("")
        status, _, err = self.render()
        self.assertEqual(status, 2)
        self.assertIn(str(directory), err)

    def test_a_directory_it_cannot_tell_refuses_the_job_naming_each(self):
        """A run directory that refuses its task refuses the job.

        Two run directories that hold only a user's file are both named. No job
        reaches the engine.
        """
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
        """A task is completed only if every frame of it has its stats file.

        A run directory holds the stats file of frame 1 alone. A task of frame
        1 is completed. A task of frames 1 and 2 is refused.
        """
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
        """A job whose every task completed queues nothing, and succeeds."""
        self.podman.time_codes = [1]
        done = self.run_directory("1-1")
        done.mkdir(parents=True)
        (done / "stats.0001.json").write_text("{}")
        status, out, _ = self.render()
        self.assertEqual(status, 0)
        self.assertIn("nothing to render", out)
        self.assertEqual(self.farm.jobs(), [])


class WaitTest(CommandTestCase):
    """``penumbra render --wait`` exits as ``umbra render`` would."""

    def wait_for(self, status: int | None, stop: bool = False) -> int:
        """Renders a job of one task with --wait, and returns its exit status.

        As the command first asks for the job's state, a host takes the task
        and ends it.

        Args:
            status: The exit status that the task ends with.
            stop: Whether someone stops the job instead. The task then ends
                with 75.
        """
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
        """--wait exits with 0 when every task completed."""
        self.assertEqual(self.wait_for(0), 0)

    def test_a_failed_task_exits_with_one(self):
        """--wait exits with 1 when a task failed.

        It does so for every failure. Here the task's umbra exits with 2.
        """
        self.assertEqual(self.wait_for(2), 1)

    def test_a_stopped_job_exits_with_seventy_five(self):
        """--wait exits with 75 when the job was stopped."""
        self.assertEqual(self.wait_for(None, stop=True), 75)

    def test_a_refused_job_exits_with_two(self):
        """--wait exits with 2 when the job is refused.

        umbra refuses the dry-run.
        """
        self.podman.refusal = "error: bad"
        self.assertEqual(self.render("--wait")[0], 2)


class OtherCommandsTest(CommandTestCase):
    """The commands status, log, stop and host."""

    def test_status_stop_log_and_host(self):
        """status, log, stop and host show and change the farm.

        While a task runs, status, log and host show it. stop stops a task and
        the job, then refuses a task with nothing to stop. host disable refuses
        a host disabled already.
        """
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
        """A target that is neither a job nor a task is a usage error.

        argparse exits with 2 for ``shot010``.
        """
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as exited:
                cli.main(["stop", "shot010"])
        self.assertEqual(exited.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
