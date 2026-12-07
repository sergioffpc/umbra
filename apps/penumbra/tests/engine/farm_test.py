# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the farm: the queue, the exit statuses, losses, quarantine,
stops and retention, against SQLite."""

import unittest

from penumbra import exit_status
from penumbra import models
from penumbra.engine import farm as farm_module
from tests.engine import fixtures

TaskState = models.TaskState


class QueueTest(fixtures.FarmTestCase):
    """The queue is first in, first out, by job then by frame."""

    def test_hosts_take_the_oldest_jobs_tasks_in_order(self):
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
        self.farm.submit(fixtures.job())
        self.introduce()
        self.take()
        self.assertIsNone(self.farm.take("h1"))

    def test_a_suspended_task_goes_first_of_its_job(self):
        job_id = self.farm.submit(fixtures.job()).id
        self.introduce()
        first = self.take()
        self.report(first, exit_status.SUSPENDED)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.QUEUED)
        self.assertEqual(self.take().task, "1-1")

    def test_the_assignment_renders_the_tasks_frames(self):
        submission = fixtures.job("shot", (1,))
        submission.settings = "/Render/final"
        self.farm.submit(submission)
        self.introduce()
        assignment = self.take()
        self.assertEqual(assignment.image, fixtures.IMAGE)
        self.assertEqual(
            assignment.arguments,
            [
                "render",
                "--frames=1..1",
                "--settings=/Render/final",
                "--root=/mnt/renders",
                "/mnt/shots/shot.usda",
            ],
        )

    def test_a_job_of_a_queued_jobs_directories_is_refused(self):
        first = self.farm.submit(fixtures.job()).id
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.submit(fixtures.job())
        self.assertIn(f"job {first}", refused.exception.message)
        self.farm.stop_job(first)
        self.farm.submit(fixtures.job())

    def test_two_tasks_of_one_directory_are_refused(self):
        submission = fixtures.job(frames=(1, 1))
        with self.assertRaises(farm_module.Invalid):
            self.farm.submit(submission)


class ExitStatusTest(fixtures.FarmTestCase):
    """The exit status alone decides what happens to a task."""

    def setUp(self):
        super().setUp()
        self.job = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()

    def test_zero_completes(self):
        self.report(self.take(), 0)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.COMPLETED)
        view = self.farm.job(self.job)
        self.assertEqual(view.state, models.JobState.COMPLETED)
        self.assertEqual(view.finished, self.clock.now)

    def test_seventy_five_queues_again(self):
        self.report(self.take(), 75)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.QUEUED)
        self.assertEqual(self.farm.task(self.job, "1-1").attempts, 0)

    def test_one_or_a_signal_retries_twice_then_fails(self):
        for status, state in ((1, TaskState.QUEUED), (137, TaskState.QUEUED)):
            self.report(self.take(), status)
            self.assertEqual(self.state(self.job, "1-1"), state)
        self.report(self.take(), 1)
        task = self.farm.task(self.job, "1-1")
        self.assertEqual(task.state, TaskState.FAILED)
        self.assertEqual(task.attempts, 3)
        self.assertEqual(task.invocations, 3)

    def test_two_fails_at_once(self):
        self.report(self.take(), 2)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.FAILED)

    def test_one_hundred_thirty_is_cancelled(self):
        self.report(self.take(), 130)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.CANCELLED)
        self.assertEqual(self.farm.job(self.job).state, models.JobState.FAILED)

    def test_a_failed_task_leaves_the_rest_of_its_job_running(self):
        job_id = self.farm.submit(fixtures.job("other", (1, 2))).id
        self.introduce("h2")
        self.report(self.take(), 0)
        self.report(self.take(), 2)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.FAILED)
        self.assertEqual(self.take("h2").task, "2-2")

    def test_a_report_of_an_ended_invocation_changes_nothing(self):
        assignment = self.take()
        self.report(assignment, 0)
        self.report(assignment, 1)
        self.assertEqual(self.state(self.job, "1-1"), TaskState.COMPLETED)


class StopTest(fixtures.FarmTestCase):
    """A stop suspends the running tasks and takes the rest out."""

    def test_a_job_stopped_suspends_its_running_tasks(self):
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
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        self.report(self.take(), 0)
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.stop_job(job_id)
        self.assertIn("completed", refused.exception.message)

    def test_a_task_killed_after_a_stop_is_stopped(self):
        job_id = self.farm.submit(fixtures.job(frames=(1,))).id
        self.introduce()
        assignment = self.take()
        self.farm.stop_task(job_id, "1-1")
        self.report(assignment, 137)
        self.assertEqual(self.state(job_id, "1-1"), TaskState.STOPPED)


class LossTest(fixtures.FarmTestCase):
    """A task whose host is silent for L is queued again."""

    def test_a_task_silent_for_l_is_queued_again_without_a_retry(self):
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


class QuarantineTest(fixtures.FarmTestCase):
    """K host faults in a row quarantine a host, until it is enabled."""

    def test_k_faults_in_a_row_quarantine_a_host(self):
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
        self.farm.submit(fixtures.job(frames=(1, 2, 3, 4)))
        self.introduce()
        self.report(self.take(), None, fault="cannot start the container")
        self.report(self.take(), None, fault="cannot start the container")
        self.report(self.take(), 0)
        self.report(self.take(), None, fault="cannot start the container")
        self.assertEqual(self.farm.hosts()[0].state, models.HostState.ENABLED)

    def test_a_disabled_host_takes_nothing(self):
        self.farm.submit(fixtures.job())
        self.introduce()
        self.farm.disable("h1")
        self.assertIsNone(self.farm.take("h1"))
        with self.assertRaises(farm_module.Conflict):
            self.farm.disable("h1")

    def test_a_host_missing_a_mount_takes_nothing(self):
        self.farm.submit(fixtures.job())
        self.introduce()
        self.farm.heartbeat(models.Heartbeat(host="h1", missing=["/mnt/shots"]))
        self.assertIsNone(self.farm.take("h1"))
        self.assertIn("/mnt/shots", self.farm.hosts()[0].reason)


class RetentionTest(fixtures.FarmTestCase):
    """A finished job is forgotten, with its output, after retention."""

    def test_a_finished_job_is_forgotten_after_retention(self):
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


class VersionTest(fixtures.FarmTestCase):
    """An engine refuses an agent of another version, naming both."""

    def test_an_agent_of_another_version_is_refused(self):
        with self.assertRaises(farm_module.Conflict) as refused:
            self.farm.introduce(
                models.Introduction(
                    host="h1", version="0.0.1", cpus=1, gpus=0, memory=1
                )
            )
        self.assertIn("0.0.1", refused.exception.message)
        self.assertIn(self.farm.farm().version, refused.exception.message)


if __name__ == "__main__":
    unittest.main()
