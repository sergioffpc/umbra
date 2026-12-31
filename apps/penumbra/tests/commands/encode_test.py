# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra encode``, from the arguments to what it prints.

The command reaches a farm in the test's process, and a fake podman answers
umbra's dry run, as in the tests of ``penumbra render``.
"""

import unittest

from penumbra import exit_status
from penumbra import models
from tests.commands import render_test


class EncodeTest(render_test.CommandTestCase):
    """``penumbra encode`` checks an encode job and queues it."""

    def encode(self, *options: str) -> tuple[int, str, str]:
        """Runs penumbra encode of the scene under the root."""
        return self.penumbra(
            "encode", str(self.scene), f"--root={self.root}", *options
        )

    def test_an_encode_after_a_denoise_waits_for_it(self):
        """penumbra encode --after queues a CPU job whose task no host takes
        until the job that it follows completed.

        The dry run is umbra encode's, with the job's options. The task runs
        the same command once that job completed.
        """
        self.assertEqual(self.render("--render-settings=final")[0], 0)
        self.assertEqual(
            self.penumbra(
                "denoise",
                str(self.scene),
                f"--root={self.root}",
                "--render-settings=final",
                "--after=1",
            )[0],
            0,
        )
        status, out, err = self.encode(
            "--after=2", "--render-settings=final", "--layer=umbraDenoise"
        )
        self.assertEqual(status, 0, err)
        self.assertIn("job 3 queued, after job 2", out)
        command = [
            "--render-settings=final",
            "--layer=umbraDenoise",
            f"--root={self.root}",
            str(self.scene),
        ]
        self.assertEqual(
            self.podman.dry_runs[-1], ["encode", "--dry-run", *command]
        )
        job = self.farm.job(3)
        self.assertEqual(
            (job.kind, job.after, job.device_kind, job.layer, job.overwrite),
            ("encode", 2, "cpu", "umbraDenoise", False),
        )
        _, out, _ = self.penumbra("status")
        self.assertIn("encode", out)
        self.assertIn("job 3 waits: job 2 has to complete first", out)
        self.introduce()
        for _ in range(len(self.farm.job(1).task_list) + 1):
            self.report(self.take(), exit_status.SUCCESS)
        self.assertEqual(self.take().arguments, ["encode", *command])

    def test_a_movie_that_exists_refuses_the_job_unless_overwrite(self):
        """A movie that exists makes umbra's dry run refuse the job, which is
        not queued, with umbra's message. With --overwrite, it is queued."""
        self.podman.movie_exists = True
        status, _, err = self.encode()
        self.assertEqual(status, 2)
        self.assertIn("exists already; give --overwrite", err)
        self.assertEqual(self.farm.jobs(), [])
        status, out, err = self.encode("--overwrite")
        self.assertEqual(status, 0, err)
        self.assertEqual(out, "job 1 queued\n")
        self.assertIn("--overwrite", self.podman.dry_runs[-1])
        self.assertTrue(self.farm.job(1).overwrite)

    def test_after_an_unknown_job_or_another_root_is_refused(self):
        """--after with a job the engine does not know, or a job of another
        root, is a usage error, and queues nothing."""
        status, _, err = self.encode("--after=7")
        self.assertEqual(status, 2)
        self.assertIn("no job 7 to follow", err)
        self.assertEqual(self.render()[0], 0)
        status, _, err = self.penumbra(
            "encode",
            str(self.scene),
            f"--root={self.mount / "other"}",
            "--after=1",
        )
        self.assertEqual(status, 2)
        self.assertIn("same scene, settings and root", err)
        self.assertEqual(len(self.farm.jobs()), 1)

    def test_a_job_outside_the_mounts_or_an_empty_layer_is_refused(self):
        """A root outside the farm's mounts, and an empty --layer, are usage
        errors."""
        status, _, err = self.penumbra(
            "encode", str(self.scene), "--root=/elsewhere"
        )
        self.assertEqual(status, 2)
        self.assertIn("outside the farm's mounts", err)
        status, _, err = self.encode("--layer=")
        self.assertEqual(status, 2)
        self.assertIn("--layer needs the name of a layer", err)
        self.assertEqual(self.podman.dry_runs, [])

    def test_wait_exits_as_penumbra_render_wait_does(self):
        """--wait exits with 0, 75 or 1, as the encode task ends.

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
                self.assertEqual(self.encode("--wait")[0], expected)
                self.client.job = real


if __name__ == "__main__":
    unittest.main()
