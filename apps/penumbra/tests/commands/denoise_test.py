# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra denoise``, from the arguments to what it prints.

The command reaches a farm in the test's process, and a fake podman answers
umbra's dry run, as in the tests of ``penumbra render``.
"""

import unittest

from penumbra import exit_status
from penumbra import models
from tests.commands import render_test


class DenoiseTest(render_test.CommandTestCase):
    """``penumbra denoise`` checks a denoise job and queues it."""

    def denoise(self, *options: str) -> tuple[int, str, str]:
        """Runs penumbra denoise of the scene under the root."""
        return self.penumbra(
            "denoise", str(self.scene), f"--root={self.root}", *options
        )

    def test_a_denoise_after_a_render_waits_for_it(self):
        """penumbra denoise --after queues a job whose task no host takes
        until the render job completed.

        The dry run is umbra denoise's, with the job's options. status shows
        the job's kind and the job that it waits for.
        """
        self.podman.time_codes = [1]
        self.assertEqual(self.render("--render-settings=final")[0], 0)
        status, out, err = self.denoise(
            "--after=1",
            "--frames=1..1",
            "--render-settings=final",
            "--devices=all,gpu",
            "--overwrite",
        )
        self.assertEqual(status, 0, err)
        self.assertIn("job 2 queued, after job 1", out)
        self.assertEqual(
            self.podman.dry_runs[-1],
            [
                "denoise",
                "--dry-run",
                "--frames=1..1",
                "--render-settings=final",
                "--devices=all,gpu",
                "--overwrite",
                f"--root={self.root}",
                str(self.scene),
            ],
        )
        job = self.farm.job(2)
        self.assertEqual(
            (job.kind, job.after, job.device_kind, job.frames, job.overwrite),
            ("denoise", 1, "gpu", "1..1", True),
        )
        _, out, _ = self.penumbra("status")
        self.assertIn("denoise", out)
        self.assertIn("job 2 waits: job 1 has to complete first", out)
        _, out, _ = self.penumbra("status", "2")
        self.assertIn("after job 1", out)
        self.assertIn("job 1 has to complete first", out)

    def test_status_says_why_a_denoise_never_ran(self):
        """A render job that fails fails the denoise job after it, and status
        names the render job. penumbra stop of a render job stops the
        denoise job after it."""
        self.podman.time_codes = [1]
        self.assertEqual(self.render()[0], 0)
        self.assertEqual(self.denoise("--after=1")[0], 0)
        self.introduce()
        self.report(self.take(), exit_status.USAGE)
        _, out, _ = self.penumbra("status")
        self.assertIn("job 2 failed: job 1, which it follows, failed", out)
        self.assertEqual(self.render("--root", str(self.mount / "b"))[0], 0)
        self.assertEqual(
            self.penumbra(
                "denoise",
                str(self.scene),
                f"--root={self.mount / "b"}",
                "--after=3",
            )[0],
            0,
        )
        self.assertEqual(self.penumbra("stop", "3")[0], 0)
        _, out, _ = self.penumbra("status", "4")
        self.assertIn("stopped", out)
        self.assertIn("job 3, which it follows, was stopped", out)

    def test_without_after_the_job_may_run_at_once(self):
        """Without --after, the job's task may be taken at once."""
        status, out, err = self.denoise()
        self.assertEqual(status, 0, err)
        self.assertEqual(out, "job 1 queued\n")
        self.introduce()
        self.assertEqual(self.take().arguments[0], "denoise")

    def test_a_job_the_dry_run_refuses_is_not_queued(self):
        """A job that umbra denoise --dry-run refuses is not queued, and the
        message is umbra's."""
        self.podman.refusal = "error: /Render/beauty has no albedo var"
        status, _, err = self.denoise()
        self.assertEqual(status, 2)
        self.assertIn("/Render/beauty has no albedo var", err)
        self.assertEqual(self.farm.jobs(), [])

    def test_after_an_unknown_job_or_another_root_is_refused(self):
        """--after with a job the engine does not know, or a job of another
        root, is a usage error, and queues nothing."""
        status, _, err = self.denoise("--after=7")
        self.assertEqual(status, 2)
        self.assertIn("no job 7 to follow", err)
        self.assertEqual(self.render()[0], 0)
        status, _, err = self.penumbra(
            "denoise",
            str(self.scene),
            f"--root={self.mount / "other"}",
            "--after=1",
        )
        self.assertEqual(status, 2)
        self.assertIn("same scene, settings and root", err)
        self.assertEqual(len(self.farm.jobs()), 1)

    def test_a_job_outside_the_mounts_is_refused(self):
        """A root outside the farm's mounts is a usage error."""
        status, _, err = self.penumbra(
            "denoise", str(self.scene), "--root=/elsewhere"
        )
        self.assertEqual(status, 2)
        self.assertIn("outside the farm's mounts", err)

    def test_devices_of_one_machine_are_a_usage_error(self):
        """--devices takes all,cpu or all,gpu, as penumbra render does."""
        with self.assertRaises(SystemExit) as exited:
            with render_test.contextlib.redirect_stderr(
                render_test.io.StringIO()
            ):
                self.denoise("--devices=gpu0")
        self.assertEqual(exited.exception.code, 2)

    def test_wait_exits_as_penumbra_render_wait_does(self):
        """--wait exits with 0, 75 or 1, as the denoise task ends.

        A 75 stops the job only when someone stopped it, so the 75 follows a
        stop of the job.
        """
        for status, expected in (
            (exit_status.SUCCESS, 0),
            (exit_status.SUSPENDED, 75),
            (exit_status.USAGE, 1),
        ):
            with self.subTest(status=status):
                self.introduce()
                real = self.client.job

                def job(job_id, status=status, real=real):
                    if self.farm.job(job_id).state == models.JobState.QUEUED:
                        assignment = self.take()
                        if status == exit_status.SUSPENDED:
                            self.farm.stop_job(job_id)
                        self.report(assignment, status)
                    return real(job_id)

                self.client.job = job
                self.assertEqual(self.denoise("--wait")[0], expected)
                self.client.job = real


if __name__ == "__main__":
    unittest.main()
