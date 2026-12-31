# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the farm's rules.

They cover the queue, the exit statuses, stops, lost hosts, quarantine, and
the jobs that the engine forgets. The tests call the farm directly, without
HTTP. They act as the users and as the hosts.
"""

import unittest

import penumbra
from penumbra import exit_status
from penumbra import models
from penumbra.engine import farm as farm_module
from penumbra.engine import schema
from tests.engine import fixtures

TaskState = models.TaskState


class QueueTest(fixtures.FarmTestCase):
    """The queue is first in, first out, by job then by frame."""

    def test_hosts_take_the_oldest_jobs_tasks_in_order(self):
        """Hosts take the oldest job's tasks first, in the order of its frames.

        Three hosts take the two tasks of a first job, then the task of a
        second. The queue is then empty.
        """
        first = self.farm.submit(fixtures.job("a", (1, 2))).id
        second = self.farm.submit(fixtures.job("b", (1,))).id
        for host in ("h1", "h2", "h3"):
            self.introduce(host)
        taken = [self.take(host) for host in ("h1", "h2", "h3")]
        self.assertEqual(
            [(a.job, a.task) for a in taken],
            [(first, "1-1"), (first, "2-2"), (second, "1-1")],
        )
        self.assertIsNone(self.farm.take("h1"))

    def test_a_host_runs_one_task_at_a_time(self):
        """A host runs one task at a time.

        A host that runs a task takes nothing more, though a task waits.
        """
        self.farm.submit(fixtures.job())
        self.introduce()
        self.take()
        self.assertIsNone(self.farm.take("h1"))

    def test_a_suspended_task_goes_first_of_its_job(self):
        """A suspended task goes first of its job.

        A task that exits with 75 is queued again, and the host takes it before
        the job's next task.
        """
        job_id = self.farm.submit(fixtures.job()).id
        self.introduce()
        first = self.take()
        self.report(first, exit_status.SUSPENDED)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.QUEUED)
        self.assertEqual(self.take().task, "1-1")

    def test_the_assignment_renders_the_tasks_frames(self):
        """An assignment renders the task's frames with the job's image.

        A job with a RenderSettings prim gives the arguments of umbra render for
        its one frame.
        """
        submission = fixtures.job("shot", (1,))
        submission.settings = "final"
        self.farm.submit(submission)
        self.introduce()
        assignment = self.take()
        self.assertEqual(assignment.image, fixtures.IMAGE)
        self.assertEqual(
            assignment.arguments,
            [
                "render",
                "--frames=1..1",
                "--render-settings=final",
                "--devices=all,cpu",
                "--root=/mnt/renders",
                "/mnt/shots/shot.usda",
            ],
        )

    def test_a_job_of_a_queued_jobs_directories_is_refused(self):
        """The engine refuses a job whose run directories a queued job holds.

        The refusal names the queued job. Once that job is stopped, the same job
        is accepted.
        """
        first = self.farm.submit(fixtures.job()).id
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.submit(fixtures.job())
        self.assertIn(f"job {first}", refused.exception.message)
        self.farm.stop_job(first)
        self.farm.submit(fixtures.job())

    def test_two_tasks_of_one_name_are_refused(self):
        """The engine refuses a job with the same task twice."""
        submission = fixtures.job(frames=(1, 1))
        with self.assertRaisesRegex(farm_module.Invalid, "same name"):
            self.farm.submit(submission)

    def test_two_tasks_of_one_directory_are_refused(self):
        """The engine refuses two tasks that share only their run directory."""
        submission = fixtures.job(frames=(1, 2))
        submission.tasks[1].directory = submission.tasks[0].directory
        with self.assertRaisesRegex(farm_module.Invalid, "same run directory"):
            self.farm.submit(submission)


class DeviceKindTest(fixtures.FarmTestCase):
    """A host takes only the tasks whose kind of device it has."""

    GPU = models.DeviceKind.GPU

    def test_a_host_without_a_gpu_takes_cpu_jobs_only(self):
        """A host without a GPU leaves GPU jobs, even older ones, alone."""
        self.farm.submit(fixtures.job("a", (1,), device_kind=self.GPU))
        cpu = self.farm.submit(fixtures.job("b", (1,))).id
        self.introduce("h1", gpus=0)
        self.assertEqual(self.take("h1").job, cpu)
        self.introduce("h2", gpus=0)
        self.assertIsNone(self.farm.take("h2"))

    def test_a_host_with_a_gpu_takes_gpu_jobs_first(self):
        """A host with a GPU takes the tasks of GPU jobs first.

        The CPU job is older. Its task comes last, once no task of a GPU job
        waits. The GPU jobs go in the order of their age.
        """
        cpu = self.farm.submit(fixtures.job("a", (1,))).id
        first = self.farm.submit(
            fixtures.job("b", (1, 2), device_kind=self.GPU)
        ).id
        second = self.farm.submit(
            fixtures.job("c", (1,), device_kind=self.GPU)
        ).id
        self.introduce()
        taken = []
        for _ in range(4):
            assignment = self.take()
            taken.append((assignment.job, assignment.task))
            self.report(assignment, 0)
        self.assertEqual(
            taken,
            [(first, "1-1"), (first, "2-2"), (second, "1-1"), (cpu, "1-1")],
        )

    def test_the_assignment_asks_umbra_for_the_kind(self):
        """An assignment names its kind, to the agent and to umbra."""
        self.farm.submit(fixtures.job(frames=(1,), device_kind=self.GPU))
        self.introduce()
        assignment = self.take()
        self.assertEqual(assignment.device_kind, self.GPU)
        self.assertIn("--devices=all,gpu", assignment.arguments)

    def test_a_task_that_goes_on_keeps_its_kind(self):
        """A suspended, failed or lost task goes on with the same kind."""
        self.farm.submit(fixtures.job(frames=(1,), device_kind=self.GPU))
        self.introduce("h1")
        self.introduce("h2", gpus=0)
        for status in (exit_status.SUSPENDED, exit_status.FAILURE):
            self.report(self.take("h1"), status)
            self.assertIsNone(self.farm.take("h2"))
        self.take("h1")
        self.clock.advance(self.configuration.loss + 1)
        self.farm.sweep()
        self.assertIsNone(self.farm.take("h2"))
        self.assertIn("--devices=all,gpu", self.take("h1").arguments)

    def test_a_heartbeat_corrects_the_hosts_gpus(self):
        """The count of GPUs in a heartbeat replaces that of the host."""
        self.farm.submit(fixtures.job(frames=(1,), device_kind=self.GPU))
        self.introduce(gpus=0)
        self.assertIsNone(self.farm.take("h1"))
        self.farm.heartbeat(models.Heartbeat(host="h1", gpus=2))
        self.assertEqual(self.farm.hosts()[0].gpus, 2)
        self.take()

    def test_a_gpu_job_says_that_it_waits_for_a_host_with_a_gpu(self):
        """A queued GPU job says so while no enabled host has a GPU.

        A disabled host with a GPU does not count. A CPU job says nothing.
        """
        cpu = self.farm.submit(fixtures.job("a", (1,))).id
        gpu = self.farm.submit(fixtures.job("b", (1,), device_kind=self.GPU)).id
        self.introduce("h1", gpus=0)
        self.assertIn("no enabled host has a GPU", self.farm.job(gpu).waits)
        self.assertIsNone(self.farm.job(cpu).waits)
        self.introduce("h2")
        self.assertIsNone(self.farm.job(gpu).waits)
        self.farm.disable("h2")
        self.assertIn("no enabled host has a GPU", self.farm.job(gpu).waits)
        self.farm.enable("h2")
        self.take("h2")
        self.farm.disable("h2")
        self.assertIsNone(self.farm.job(gpu).waits)


class ExitStatusTest(fixtures.FarmTestCase):
    """The exit status alone decides what happens to a task."""

    def setUp(self):
        super().setUp()
        self.job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()

    def test_zero_completes(self):
        """Exit status 0 completes the task.

        The job of one task completes too, and finishes at the report's time.
        """
        self.report(self.take(), 0)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.COMPLETED)
        view = self.farm.job(self.job)
        self.assertEqual(view.state, models.JobState.COMPLETED)
        self.assertEqual(view.finished, self.clock.now)

    def test_seventy_five_queues_again(self):
        """Exit status 75 queues the task again, without counting a retry."""
        self.report(self.take(), 75)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.QUEUED)
        self.assertEqual(self.farm.task(self.job, "1-1").attempts, 0)

    def test_one_or_a_signal_retries_twice_then_fails(self):
        """A task that fails with 1 or a signal is tried again, twice here.

        The task exits with 1, and is queued again. It exits with 137, killed
        by SIGKILL, and is queued again. After the third failure it has failed.
        """
        for status, state in ((1, TaskState.QUEUED), (137, TaskState.QUEUED)):
            self.report(self.take(), status)
            self.assertEqual(self.state(self.job, "1-1"), state)
        self.report(self.take(), 1)
        task = self.farm.task(self.job, "1-1")
        self.assertEqual(task.state, TaskState.FAILED)
        self.assertEqual(task.attempts, 3)
        self.assertEqual(task.invocations, 3)

    def test_two_fails_at_once(self):
        """Exit status 2, a usage error, fails the task at once."""
        self.report(self.take(), 2)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.FAILED)

    def test_one_hundred_thirty_is_cancelled(self):
        """Exit status 130 cancels the task, and the job counts as failed."""
        self.report(self.take(), 130)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.CANCELLED)
        self.assertEqual(self.farm.job(self.job).state, models.JobState.FAILED)

    def test_a_failed_task_leaves_the_rest_of_its_job_running(self):
        """A task that fails leaves the rest of its job running.

        The first task of a job fails with 2, and another host still takes the
        second.
        """
        job_id = self.farm.submit(fixtures.job("other", (1, 2))).id
        self.introduce("h2")
        self.report(self.take(), 0)
        self.report(self.take(), 2)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.FAILED)
        self.assertEqual(self.take("h2").task, "2-2")

    def test_a_report_of_an_ended_invocation_changes_nothing(self):
        """A report of an invocation that ended already changes nothing.

        A second report, of 1, leaves the completed task completed.
        """
        assignment = self.take()
        self.report(assignment, 0)
        self.report(assignment, 1)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.COMPLETED)


class FollowTest(fixtures.FarmTestCase):
    """A job that follows another waits until that job completed."""

    def denoise_after(self, render: int, **options) -> int:
        """Submits the denoise of the tests' scene after a job, and returns
        its id."""
        return self.farm.submit(fixtures.denoise(after=render, **options)).id

    def test_a_job_after_another_waits_until_it_completed(self):
        """No host takes the task of a denoise job before its render job
        completed.

        The render job has one frame. While it is queued and running, a
        second host gets nothing, and the denoise job says what it waits for.
        Once the frame completed, a host takes the denoise task.
        """
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        denoise = self.denoise_after(render)
        self.introduce("h1")
        self.introduce("h2")
        self.assertEqual(
            self.farm.job(denoise).waits, f"job {render} has to complete first"
        )
        rendering = self.take("h1")
        self.assertIsNone(self.farm.take("h2"))
        self.report(rendering, exit_status.SUCCESS)
        self.assertIsNone(self.farm.job(denoise).waits)
        assignment = self.take("h2")
        self.assertEqual(
            (assignment.job, assignment.task), (denoise, "denoise")
        )

    def test_the_denoise_task_runs_umbra_denoise_with_the_jobs_options(self):
        """A denoise task runs umbra denoise on the job's scene, settings and
        root, with its frames, its kind of device and its overwrite."""
        submission = fixtures.denoise(device_kind=models.DeviceKind.GPU)
        submission.settings = "final"
        submission.frames = "1..240"
        submission.overwrite = True
        self.farm.submit(submission)
        self.introduce()
        self.assertEqual(
            self.take().arguments,
            [
                "denoise",
                "--frames=1..240",
                "--render-settings=final",
                "--devices=all,gpu",
                "--overwrite",
                "--root=/mnt/renders",
                "/mnt/shots/shot010.usda",
            ],
        )

    def test_a_denoise_job_has_one_task_without_frames_or_directory(self):
        """A denoise job's view gives its kind, the job it follows, and one
        task named denoise, with no frames and no run directory."""
        render = self.farm.submit(fixtures.job()).id
        job = self.farm.job(self.denoise_after(render))
        self.assertEqual(
            (job.kind, job.after, job.tasks), ("denoise", render, 1)
        )
        task = job.task_list[0]
        self.assertEqual(
            (task.name, task.first, task.last, task.directory),
            ("denoise", None, None, None),
        )
        self.assertEqual(self.farm.job(render).kind, models.JobKind.RENDER)

    def test_a_job_after_a_completed_one_may_run_at_once(self):
        """A job may follow a job that completed already, and runs at once."""
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        self.report(self.take(), exit_status.SUCCESS)
        denoise = self.denoise_after(render)
        self.assertEqual(self.take().job, denoise)

    def test_a_job_without_after_may_run_at_once(self):
        """A denoise job without after runs on the frames that are on disk,
        though a render of its scene waits."""
        self.farm.submit(
            fixtures.job(frames=(1,), device_kind=models.DeviceKind.GPU)
        )
        denoise = self.farm.submit(fixtures.denoise()).id
        self.introduce(gpus=0)
        self.assertEqual(self.take().job, denoise)

    def test_a_stopped_job_leaves_the_job_after_it_stopped(self):
        """A render job that ends stopped stops its denoise job, which never
        runs.

        The render's one task is stopped while it runs, and exits with 75.
        """
        render = self.farm.submit(fixtures.job(frames=(1, 2))).id
        denoise = self.denoise_after(render)
        self.introduce()
        rendering = self.take()
        self.farm.stop_task(render, rendering.task)
        self.report(rendering, exit_status.SUSPENDED)
        self.farm.stop_task(render, "2-2")
        job = self.farm.job(denoise)
        self.assertEqual(job.state, models.JobState.STOPPED)
        self.assertEqual(
            job.reason, f"job {render}, which it follows, was stopped"
        )
        self.assertIsNone(self.farm.take("h1"))

    def test_a_failed_job_fails_the_job_after_it_naming_it(self):
        """A render job that fails, or whose task is cancelled, fails its
        denoise job, which never runs. The reason names the render job."""
        for status in (exit_status.USAGE, exit_status.CANCELLED):
            with self.subTest(status=status):
                render = self.farm.submit(
                    fixtures.job(root=f"/mnt/renders/{status}", frames=(1,))
                ).id
                denoise = self.farm.submit(
                    fixtures.denoise(
                        after=render, root=f"/mnt/renders/{status}"
                    )
                ).id
                self.introduce()
                self.report(self.take(), status)
                job = self.farm.job(denoise)
                self.assertEqual(job.state, models.JobState.FAILED)
                why = (
                    "failed"
                    if status == exit_status.USAGE
                    else "had a task cancelled"
                )
                self.assertEqual(
                    job.reason, f"job {render}, which it follows, {why}"
                )
                self.assertIsNone(self.farm.take("h1"))

    def test_stopping_a_job_stops_the_jobs_after_it(self):
        """penumbra stop of a render job stops the jobs that follow it, and
        those that follow them, at once.

        The render's task still runs. A job follows the denoise job.
        """
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        denoise = self.denoise_after(render)
        after_denoise = self.denoise_after(denoise)
        self.introduce()
        self.take()
        self.farm.stop_job(render)
        for job in (denoise, after_denoise):
            self.assertEqual(self.farm.job(job).state, models.JobState.STOPPED)
        self.assertEqual(self.farm.job(render).state, models.JobState.RUNNING)

    def test_stopping_a_completed_job_stops_the_running_job_after_it(self):
        """penumbra stop of a render job that completed stops the denoise job
        that runs after it: its agent hears of the stop at its next
        heartbeat."""
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        denoise = self.denoise_after(render)
        self.introduce()
        self.report(self.take(), exit_status.SUCCESS)
        denoising = self.take()
        self.farm.stop_job(render)
        answer = self.farm.heartbeat(
            models.Heartbeat(host="h1", invocation=denoising.invocation)
        )
        self.assertTrue(answer.stop)
        self.report(denoising, exit_status.SUSPENDED)
        self.assertEqual(self.farm.job(denoise).state, models.JobState.STOPPED)
        self.assertEqual(self.farm.job(render).state, models.JobState.COMPLETED)
        with self.assertRaisesRegex(farm_module.Conflict, "nothing to stop"):
            self.farm.stop_job(render)

    def test_a_cpu_render_and_a_gpu_denoise_take_hosts_of_their_kind(self):
        """A CPU render job runs on a host without a GPU, and the GPU denoise
        job after it on the host with one."""
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        denoise = self.denoise_after(render, device_kind=models.DeviceKind.GPU)
        self.introduce("cpu01", gpus=0)
        self.introduce("gpu01", gpus=1)
        self.report(self.take("cpu01"), exit_status.SUCCESS, host="cpu01")
        self.assertIsNone(self.farm.take("cpu01"))
        assignment = self.take("gpu01")
        self.assertEqual(assignment.job, denoise)
        self.assertEqual(assignment.device_kind, models.DeviceKind.GPU)

    def test_an_unknown_job_to_follow_is_refused(self):
        """The engine refuses a job after one that it does not know."""
        with self.assertRaisesRegex(farm_module.Conflict, "no job 7 to follow"):
            self.denoise_after(7)
        self.assertEqual(self.farm.jobs(), [])

    def test_a_job_of_another_scene_settings_or_root_is_refused(self):
        """A job follows only a job of its own scene, settings and root."""
        render = self.farm.submit(fixtures.job()).id
        settings = fixtures.denoise(after=render)
        settings.settings = "final"
        for submission in (
            fixtures.denoise("shot020", after=render),
            settings,
            fixtures.denoise(after=render, root="/mnt/renders/other"),
        ):
            with self.subTest(submission=submission):
                with self.assertRaisesRegex(
                    farm_module.Conflict, "same scene, settings and root"
                ):
                    self.farm.submit(submission)

    def test_a_job_after_one_that_ended_without_completing_is_refused(self):
        """A job after a job that was stopped would never run, and is
        refused."""
        render = self.farm.submit(fixtures.job()).id
        self.farm.stop_job(render)
        with self.assertRaisesRegex(farm_module.Conflict, "stopped"):
            self.denoise_after(render)

    def test_a_job_after_one_forgotten_runs(self):
        """A job whose followed job completed, and was forgotten since, runs."""
        render = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        self.report(self.take(), exit_status.SUCCESS)
        denoise = self.denoise_after(render)
        self.clock.advance(self.configuration.retention + 1)
        self.farm.sweep()
        self.introduce()
        self.assertEqual(self.take().job, denoise)


class DenoiseExitStatusTest(fixtures.FarmTestCase):
    """How umbra denoise's exit status decides its task's state."""

    def run_denoise(self, status: int) -> models.TaskState:
        """Runs the task of a denoise job, which exits with a status, and
        returns the task's state."""
        job = self.farm.submit(fixtures.denoise()).id
        self.introduce()
        self.report(self.take(), status)
        return self.state(job, "denoise")

    def test_zero_completes(self):
        """0 completes the task."""
        self.assertEqual(
            self.run_denoise(exit_status.SUCCESS), TaskState.COMPLETED
        )

    def test_seventy_five_queues_it_again_without_a_retry(self):
        """75 with no stop asked queues the task again, and a host takes it.

        No retry is counted. The job that follows the denoise job still waits
        for it.
        """
        job = self.farm.submit(fixtures.denoise()).id
        after = self.farm.submit(fixtures.denoise(after=job)).id
        self.introduce()
        self.report(self.take(), exit_status.SUSPENDED)
        task = self.farm.task(job, "denoise")
        self.assertEqual(task.state, TaskState.QUEUED)
        self.assertEqual(task.attempts, 0)
        self.assertEqual(
            self.farm.job(after).waits, f"job {job} has to complete first"
        )
        assignment = self.take()
        self.assertEqual((assignment.job, assignment.task), (job, "denoise"))

    def test_seventy_five_after_a_stop_stops_it(self):
        """75 after penumbra stop of the denoise job leaves its task
        stopped."""
        job = self.farm.submit(fixtures.denoise()).id
        self.introduce()
        assignment = self.take()
        self.farm.stop_job(job)
        self.report(assignment, exit_status.SUSPENDED)
        self.assertEqual(self.state(job, "denoise"), TaskState.STOPPED)
        self.assertEqual(self.farm.job(job).state, models.JobState.STOPPED)

    def test_two_fails_at_once(self):
        """2, a usage error, fails the task."""
        self.assertEqual(self.run_denoise(exit_status.USAGE), TaskState.FAILED)

    def test_one_a_signal_or_any_other_retries_then_fails(self):
        """1, 137 for SIGKILL, and 130 queue the task again, up to retries
        times, then fail it."""
        for status in (exit_status.FAILURE, 137, exit_status.CANCELLED):
            with self.subTest(status=status):
                job = self.farm.submit(
                    fixtures.denoise(root=f"/mnt/renders/{status}")
                ).id
                self.introduce()
                for _ in range(self.configuration.retries):
                    self.report(self.take(), status)
                    self.assertEqual(
                        self.state(job, "denoise"), TaskState.QUEUED
                    )
                self.report(self.take(), status)
                self.assertEqual(self.state(job, "denoise"), TaskState.FAILED)


class EncodeTest(fixtures.FarmTestCase):
    """An encode job runs umbra encode once, after the job it follows."""

    # The command of the tests' encode task, before --overwrite.
    ENCODE = ["encode", "--render-settings=final", "--layer=umbraDenoise"]
    # The scene and the root, which the command ends with.
    ENDS = ["--root=/mnt/renders", "/mnt/shots/shot010.usda"]

    def submit_encode(self, **options) -> int:
        """Submits the encode of the tests' scene with final settings and the
        layer umbraDenoise, and returns its id."""
        submission = fixtures.encode(**options)
        submission.settings = "final"
        submission.layer = "umbraDenoise"
        return self.farm.submit(submission).id

    def test_an_encode_after_a_denoise_runs_umbra_encode_once_it_completed(
        self,
    ):
        """An encode job after a denoise job waits until it completed, and its
        one task then runs umbra encode with the job's options."""
        denoising = fixtures.denoise()
        denoising.settings = "final"
        denoise = self.farm.submit(denoising).id
        job = self.submit_encode(after=denoise)
        self.introduce()
        denoising = self.take()
        self.assertEqual(denoising.job, denoise)
        self.assertEqual(
            self.farm.job(job).waits, f"job {denoise} has to complete first"
        )
        self.report(denoising, exit_status.SUCCESS)
        assignment = self.take()
        self.assertEqual((assignment.job, assignment.task), (job, "encode"))
        self.assertEqual(assignment.arguments, [*self.ENCODE, *self.ENDS])
        view = self.farm.job(job)
        self.assertEqual(
            (view.kind, view.after, view.layer, view.device_kind, view.tasks),
            ("encode", denoise, "umbraDenoise", "cpu", 1),
        )
        task = view.task_list[0]
        self.assertEqual(
            (task.name, task.first, task.last, task.directory),
            ("encode", None, None, None),
        )

    def test_a_task_stopped_after_a_movie_encodes_every_movie_again(self):
        """A task that exits with 75 without a stop goes back into the queue,
        without counting a retry. Its next invocation gives --overwrite, and
        exit 0 completes it."""
        job = self.submit_encode()
        self.introduce()
        first = self.take()
        self.assertNotIn("--overwrite", first.arguments)
        self.report(first, exit_status.SUSPENDED)
        task = self.farm.task(job, "encode")
        self.assertEqual((task.state, task.attempts), (TaskState.QUEUED, 0))
        again = self.take()
        self.assertEqual(
            again.arguments, [*self.ENCODE, "--overwrite", *self.ENDS]
        )
        self.report(again, exit_status.SUCCESS)
        self.assertEqual(self.state(job, "encode"), TaskState.COMPLETED)

    def test_a_retry_or_a_lost_host_encodes_every_movie_again(self):
        """The invocations after the first give --overwrite, whatever ended
        the one before: a failure, a fault of the host, or a lost host."""
        job = self.submit_encode()
        self.introduce()
        self.report(self.take(), exit_status.FAILURE)
        self.assertIn("--overwrite", self.take().arguments)
        self.clock.advance(self.configuration.loss + 1)
        self.farm.sweep()
        self.introduce()
        self.assertIn("--overwrite", self.take().arguments)
        self.assertEqual(self.farm.task(job, "encode").invocations, 3)

    def test_an_encode_with_overwrite_gives_it_from_the_first(self):
        """An encode job with overwrite gives --overwrite to every
        invocation."""
        submission = fixtures.encode()
        submission.overwrite = True
        self.farm.submit(submission)
        self.introduce()
        self.assertEqual(
            self.take().arguments, ["encode", "--overwrite", *self.ENDS]
        )

    def test_seventy_five_after_a_stop_stops_it(self):
        """75 after penumbra stop of the encode job leaves its task
        stopped."""
        job = self.submit_encode()
        self.introduce()
        assignment = self.take()
        self.farm.stop_job(job)
        self.report(assignment, exit_status.SUSPENDED)
        self.assertEqual(self.state(job, "encode"), TaskState.STOPPED)

    def test_two_fails_and_the_rest_retry_then_fail(self):
        """2 fails the task at once. 1, 137 for SIGKILL, and 130 queue it
        again, up to retries times, then fail it."""
        job = self.submit_encode()
        self.introduce()
        self.report(self.take(), exit_status.USAGE)
        self.assertEqual(self.state(job, "encode"), TaskState.FAILED)
        for status in (exit_status.FAILURE, 137, exit_status.CANCELLED):
            with self.subTest(status=status):
                job = self.submit_encode(root=f"/mnt/renders/{status}")
                for _ in range(self.configuration.retries):
                    self.report(self.take(), status)
                    self.assertEqual(
                        self.state(job, "encode"), TaskState.QUEUED
                    )
                self.report(self.take(), status)
                self.assertEqual(self.state(job, "encode"), TaskState.FAILED)

    def test_a_second_encode_of_the_same_movies_waits_for_the_first(self):
        """The engine refuses an encode job of the scene, settings and root of
        an encode job still in the queue, and takes it once that job ended.
        An encode of other settings is queued."""
        first = self.submit_encode()
        with self.assertRaises(farm_module.Conflict) as refused:
            self.submit_encode()
        self.assertIn(f"job {first} encodes the movies", str(refused.exception))
        self.farm.submit(fixtures.encode())
        self.introduce()
        self.report(self.take(), exit_status.SUCCESS)
        self.submit_encode()

    def test_a_host_takes_it_as_a_cpu_job(self):
        """A host without a GPU takes the encode task. A host with one takes a
        GPU job's task first, and the encode task when none waits."""
        job = self.submit_encode()
        gpu_job = self.farm.submit(
            fixtures.job("gpu", (1,), device_kind=models.DeviceKind.GPU)
        ).id
        self.introduce("h1", gpus=1)
        self.assertEqual(self.take("h1").job, gpu_job)
        self.introduce("h2", gpus=0)
        self.assertEqual(self.take("h2").job, job)


class StopTest(fixtures.FarmTestCase):
    """What a stop does to tasks that run, and to tasks that wait."""

    def test_a_job_stopped_suspends_its_running_tasks(self):
        """Stopping a job suspends its running tasks and stops its queued ones.

        The queued task is stopped at once. The heartbeat's answer orders the
        running one stopped, and its exit with 75 leaves it stopped.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1, 2))).id
        self.introduce()
        assignment = self.take()
        self.farm.stop_job(job_id)
        self.assertEqual(self.state(job_id, "2-2"), TaskState.STOPPED)
        answer = self.farm.heartbeat(
            models.Heartbeat(host="h1", invocation=assignment.invocation)
        )
        self.assertTrue(answer.stop)
        self.report(assignment, 75)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.STOPPED)
        self.assertEqual(self.farm.job(job_id).state, models.JobState.STOPPED)

    def test_stopping_a_completed_job_is_refused(self):
        """The engine refuses to stop a job with nothing to stop.

        The refusal of a completed job says that it is completed.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        self.report(self.take(), 0)
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.stop_job(job_id)
        self.assertIn("completed", refused.exception.message)

    def test_a_task_killed_after_a_stop_is_stopped(self):
        """A task that someone stopped is not tried again when it is killed.

        umbra does not end within the grace period, so SIGKILL ends it, with
        137. The task is stopped, and not queued again.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        assignment = self.take()
        self.farm.stop_task(job_id, "1-1")
        self.report(assignment, 137)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.STOPPED)


class LossTest(fixtures.FarmTestCase):
    """A task whose host goes silent is given to another."""

    def test_a_task_silent_for_l_is_queued_again_without_a_retry(self):
        """A task whose host is silent for more than L is queued again.

        One second before L, the task still runs. One second after L, it is
        queued again, with no retry counted, and another host takes it. The
        first invocation is lost. When its host comes back, the answer to the
        heartbeat says to stop it.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1, 2))).id
        self.introduce("h1")
        self.introduce("h2")
        lost = self.take("h1")
        self.clock.advance(self.configuration.loss - 1)
        self.farm.heartbeat(models.Heartbeat(host="h2"))
        self.farm.sweep()
        self.assertEqual(self.state(job_id, "1-1"), TaskState.RUNNING)
        self.clock.advance(2)
        self.farm.sweep()
        task = self.farm.task(job_id, "1-1")
        self.assertEqual(task.state, TaskState.QUEUED)
        self.assertEqual(task.attempts, 0)
        self.assertEqual(self.take("h2").task, "1-1")
        self.assertEqual(
            self.farm.invocation(lost.invocation).state,
            models.InvocationState.LOST,
        )
        answer = self.farm.heartbeat(
            models.Heartbeat(host="h1", invocation=lost.invocation)
        )
        self.assertTrue(answer.stop)

    def test_a_heartbeat_older_than_the_take_ends_nothing(self):
        """A heartbeat that names no invocation does not end one by itself.

        The agent sent it before it took the task, and the network delivers it
        after. The answer names the invocation that runs, and the task goes on.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce("h1")
        assignment = self.take("h1")
        for _ in range(2):
            answer = self.farm.heartbeat(models.Heartbeat(host="h1"))
            self.assertEqual(answer.running, assignment.invocation)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.RUNNING)

    def test_a_host_cannot_give_up_the_invocation_of_another(self):
        """A host that lacks an invocation of another host ends nothing."""
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce("h1")
        self.introduce("h2")
        assignment = self.take("h1")
        self.farm.heartbeat(
            models.Heartbeat(host="h2", absent=assignment.invocation)
        )
        self.assertEqual(self.state(job_id, "1-1"), TaskState.RUNNING)


class QuarantineTest(fixtures.FarmTestCase):
    """The hosts that take no task: quarantined, disabled or without a mount."""

    def test_k_faults_in_a_row_quarantine_a_host(self):
        """K faults in a row quarantine a host, and use no retry of the task.

        The quarantined host gives the fault as its reason, and takes nothing.
        Once enabled, it runs the task to completion.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        for _ in range(self.configuration.quarantine):
            self.report(self.take(), None, fault="cannot pull the image")
        host = self.farm.hosts()[0]
        self.assertEqual(host.state, models.HostState.QUARANTINED)
        self.assertIn("cannot pull the image", host.reason)
        self.assertIsNone(self.farm.take("h1"))
        task = self.farm.task(job_id, "1-1")
        self.assertEqual(task.state, TaskState.QUEUED)
        self.assertEqual(task.attempts, 0)
        self.farm.enable("h1")
        self.report(self.take(), 0)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.COMPLETED)

    def test_a_run_between_faults_clears_them(self):
        """Only faults in a row count toward the quarantine.

        The host has two faults, runs a task to its end, and has one more
        fault. Three in a row would quarantine it. It stays enabled.
        """
        self.farm.submit(fixtures.job(frames=(1, 2, 3, 4)))
        self.introduce()
        self.report(self.take(), None, fault="cannot start the container")
        self.report(self.take(), None, fault="cannot start the container")
        self.report(self.take(), 0)
        self.report(self.take(), None, fault="cannot start the container")
        self.assertEqual(self.farm.hosts()[0].state, models.HostState.ENABLED)

    def test_a_disabled_host_takes_nothing(self):
        """A disabled host takes nothing.

        Disabling it again is refused.
        """
        self.farm.submit(fixtures.job())
        self.introduce()
        self.farm.disable("h1")
        self.assertIsNone(self.farm.take("h1"))
        with self.assertRaises(farm_module.Conflict):
            self.farm.disable("h1")

    def test_a_host_missing_a_mount_takes_nothing(self):
        """A host that lacks a mount of the farm takes nothing.

        The host's reason names the missing mount.
        """
        self.farm.submit(fixtures.job())
        self.introduce()
        self.farm.heartbeat(models.Heartbeat(host="h1", missing=["/mnt/shots"]))
        self.assertIsNone(self.farm.take("h1"))
        self.assertIn("/mnt/shots", self.farm.hosts()[0].reason)


class RetentionTest(fixtures.FarmTestCase):
    """A finished job is forgotten, with its output, after retention."""

    def test_a_finished_job_is_forgotten_after_retention(self):
        """The sweep forgets a job that finished longer ago than retention.

        A job whose task completed is gone after the retention period, and so
        is its output file. A job that is still queued stays, however old.
        """
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        active = self.farm.submit(fixtures.job("other", (1,))).id
        self.introduce()
        assignment = self.take()
        self.farm.heartbeat(
            models.Heartbeat(
                host="h1", invocation=assignment.invocation, output=["hello"]
            )
        )
        self.report(assignment, 0)
        output = self.farm.output.path(assignment.invocation)
        self.assertEqual(output.read_text(encoding="utf-8"), "hello\n")
        self.clock.advance(self.configuration.retention + 1)
        self.introduce()
        self.farm.sweep()
        with self.assertRaises(farm_module.NotFound):
            self.farm.job(job_id)
        self.assertFalse(output.exists())
        self.assertEqual(self.farm.job(active).state, models.JobState.QUEUED)


class HostDevicesTest(fixtures.FarmTestCase):
    """The software and the devices that the engine keeps of each host."""

    def introduce_with(self, devices: models.Devices | None) -> models.HostView:
        """Introduces h1 with its software and devices, and returns its view."""
        self.farm.introduce(
            models.Introduction(
                host="h1",
                version=farm_module.penumbra.__version__,
                cpus=64,
                gpus=2,
                memory=256 << 30,
                system=fixtures.SYSTEM,
                devices=devices,
            )
        )
        return self.farm.hosts()[0]

    def test_the_introduction_gives_the_software_and_the_devices(self):
        """The host's view holds what its introduction gave."""
        host = self.introduce_with(fixtures.devices())
        self.assertEqual(host.system, fixtures.SYSTEM)
        self.assertEqual(host.devices, fixtures.devices())

    def test_a_host_not_yet_described_has_them_unknown(self):
        """A host whose agent has not sent them has neither, never zeros."""
        self.introduce()
        host = self.farm.hosts()[0]
        self.assertIsNone(host.system)
        self.assertIsNone(host.devices)

    def test_a_heartbeat_gives_the_devices_and_the_next_keeps_them(self):
        """A heartbeat with the devices replaces them, and one without keeps
        them."""
        self.introduce_with(None)
        self.farm.heartbeat(
            models.Heartbeat(host="h1", devices=fixtures.devices(1))
        )
        self.farm.heartbeat(models.Heartbeat(host="h1"))
        self.assertEqual(self.farm.hosts()[0].devices, fixtures.devices(1))

    def test_devices_of_another_form_show_as_unknown(self):
        """A row whose JSON this release does not read shows as unknown."""
        self.introduce_with(fixtures.devices())
        with self.database.begin() as connection:
            connection.execute(
                schema.hosts.update().values(devices='{"cpus": 1}')
            )
        self.assertIsNone(self.farm.hosts()[0].devices)

    def test_an_introduction_without_devices_keeps_them(self):
        """An agent that starts again keeps the devices until umbra answers
        it."""
        self.introduce_with(fixtures.devices())
        host = self.introduce_with(None)
        self.assertEqual(host.devices, fixtures.devices())


class FarmViewTest(fixtures.FarmTestCase):
    """The farm's view: the engine, the totals of the hosts, and the hosts."""

    def describe(self, host: str, devices: models.Devices | None) -> None:
        """Introduces a host with its software and, if given, its devices."""
        self.farm.introduce(
            models.Introduction(
                host=host,
                version=penumbra.__version__,
                cpus=128,
                gpus=0 if devices is None else len(devices.gpus),
                memory=256 << 30,
                system=fixtures.SYSTEM,
                devices=devices,
            )
        )

    def test_the_view_names_the_engine(self):
        """The view gives the engine's version, commit, start, image and
        mounts."""
        self.clock.advance(3600)
        view = self.farm.view()
        self.assertEqual(view.version, penumbra.__version__)
        self.assertEqual(view.commit, penumbra.__commit__)
        self.assertEqual(view.started, 1_000_000.0)
        self.assertEqual(view.now, 1_003_600.0)
        self.assertEqual(view.image, "ghcr.io/sergioffpc/umbra:latest")
        self.assertEqual(view.mounts, ["/mnt/renders", "/mnt/shots"])

    def test_the_database_is_named_by_its_kind(self):
        """The view names the database's kind, the one the tests run on."""
        expected = {
            "sqlite": models.DatabaseKind.SQLITE,
            "postgresql": models.DatabaseKind.POSTGRESQL,
            "mariadb": models.DatabaseKind.MARIADB,
            "mysql": models.DatabaseKind.MARIADB,
        }[self.database.dialect.name]
        self.assertEqual(self.farm.view().database, expected)

    def test_the_totals_leave_out_the_offline_hosts(self):
        """The hosts are counted by state, and the devices of those that are
        not offline are added up.

        gpu01 and gpu02 have two CPU nodes of 32 cores and 128 GiB, and two
        GPUs of 48 GiB, each. gpu03 is disabled, and gpu04 left the farm.
        """
        for host in ("gpu01", "gpu02", "gpu03", "gpu04"):
            self.describe(host, fixtures.devices())
        self.farm.disable("gpu03")
        self.farm.goodbye("gpu04")
        view = self.farm.view()
        self.assertEqual(
            view.host_counts,
            models.HostCounts(
                total=4, enabled=2, disabled=1, quarantined=0, offline=1
            ),
        )
        devices = view.devices
        self.assertEqual(devices.hosts, 3)
        self.assertEqual(devices.cpu_nodes, 6)
        self.assertEqual(devices.cores, 192)
        self.assertEqual(devices.memory_bytes, 768 << 30)
        self.assertEqual(
            devices.gpus,
            [
                models.GpuGroup(
                    product="NVIDIA RTX 6000 Ada",
                    memory_bytes=48 << 30,
                    count=6,
                    reason=None,
                )
            ],
        )
        self.assertEqual(devices.unknown, [])
        self.assertEqual(
            [host.name for host in view.hosts],
            ["gpu01", "gpu02", "gpu03", "gpu04"],
        )

    def test_a_host_of_unknown_devices_is_counted_and_named(self):
        """A host whose agent has sent no devices counts as a host, adds no
        devices, and is named."""
        self.describe("gpu01", fixtures.devices())
        self.describe("cpu03", None)
        devices = self.farm.view().devices
        self.assertEqual(devices.hosts, 2)
        self.assertEqual(devices.cpu_nodes, 2)
        self.assertEqual(devices.unknown, ["cpu03"])

    def test_unusable_gpus_are_counted_apart(self):
        """The GPUs that umbra cannot use are grouped apart, with why."""
        devices = fixtures.devices(1)
        devices.gpus.append(
            models.Gpu(
                name=None,
                ordinal=1,
                product="NVIDIA GeForce RTX 4090",
                compute_capability="8.9",
                memory_bytes=24 << 30,
                numa_node=None,
                usable=False,
                reason="older than sm_120",
            )
        )
        self.describe("gpu01", devices)
        totals = self.farm.view().devices
        self.assertEqual(
            [(group.product, group.count) for group in totals.gpus],
            [("NVIDIA RTX 6000 Ada", 1)],
        )
        self.assertEqual(
            totals.unusable,
            [
                models.GpuGroup(
                    product="NVIDIA GeForce RTX 4090",
                    memory_bytes=24 << 30,
                    count=1,
                    reason="older than sm_120",
                )
            ],
        )


class VersionTest(fixtures.FarmTestCase):
    """An engine refuses an agent of another version, naming both."""

    def test_an_agent_of_another_version_is_refused(self):
        """The engine refuses an agent of another version.

        The refusal names both versions.
        """
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.introduce(
                models.Introduction(
                    host="h1", version="0.0.1", cpus=1, gpus=0, memory=1
                )
            )
        self.assertIn("0.0.1", refused.exception.message)
        self.assertIn(self.farm.farm().version, refused.exception.message)

    def test_a_host_of_an_engine_before_an_upgrade_is_refused(self):
        """A host that introduced itself to an engine of another version is
        refused until it introduces itself again.

        Its heartbeat and its request for a task are refused with both
        versions, as an engine that was upgraded under a running agent does.
        """
        self.introduce()
        with self.database.begin() as c:
            c.execute(schema.hosts.update().values(version="0.0.1"))
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.heartbeat(models.Heartbeat(host="h1"))
        self.assertIn("0.0.1", refused.exception.message)
        with self.assertRaises(farm_module.Conflict):
            self.farm.take("h1")
        self.introduce()
        self.farm.heartbeat(models.Heartbeat(host="h1"))


class HostNeedsTest(fixtures.FarmTestCase):
    """What a host needs to join the farm."""

    def test_a_host_needs_the_engines_image_mounts_and_grace(self):
        """A host needs the penumbra image of the engine's version, the
        farm's mounts and its grace period.
        """
        needs = self.farm.host_needs()
        self.assertEqual(needs.version, penumbra.__version__)
        self.assertEqual(
            needs.image, f"ghcr.io/sergioffpc/penumbra:{penumbra.__version__}"
        )
        self.assertEqual(needs.mounts, ["/mnt/renders", "/mnt/shots"])
        self.assertEqual(needs.grace, 30)

    def test_what_a_host_needs_takes_fields_of_a_later_engine(self):
        """The answer of an engine of a later version, with a field more, is
        read, since agents of other versions read it.
        """
        answer = self.farm.host_needs().model_dump() | {"later": 1}
        self.assertEqual(
            models.HostNeeds.model_validate(answer), self.farm.host_needs()
        )


class DestinationTest(fixtures.FarmTestCase):
    """The SSH destination of a host, which penumbra host sync reaches."""

    def test_a_host_has_no_destination_until_one_is_recorded(self):
        """A host that joined has none, and keeps the one recorded for it.

        It keeps it when its agent introduces itself again.
        """
        self.introduce("render07")
        self.assertIsNone(self.farm.hosts()[0].destination)
        view = self.farm.set_destination("render07", "farm@render07")
        self.assertEqual(view.destination, "farm@render07")
        self.introduce("render07")
        self.assertEqual(self.farm.hosts()[0].destination, "farm@render07")

    def test_a_long_destination_is_kept(self):
        """A destination of a thousand characters is kept whole."""
        self.introduce("render07")
        destination = "farm@" + "r" * 1000
        self.farm.set_destination("render07", destination)
        self.assertEqual(self.farm.hosts()[0].destination, destination)

    def test_the_destination_of_an_unknown_host_is_not_found(self):
        """A host that never introduced itself gets no destination."""
        with self.assertRaises(farm_module.NotFound):
            self.farm.set_destination("render07", "farm@render07")


if __name__ == "__main__":
    unittest.main()
