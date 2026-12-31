# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra status [job]`` shows the jobs, or the tasks of one job.

- For each job: its id, name, user, kind, kind of device and state, how many
  of its tasks are done out of all, how many failed or were cancelled, and the
  job that it follows. Below the table, a line for each job whose queued tasks
  no host can take, with why. A job waits so while the job that it follows has
  not completed, and a GPU job while no enabled host has a GPU. A line also
  says why a job ended without running, when the job it follows did not
  complete.
- For each task of a job: its frames, its state, the host of its last
  invocation, and its attempts. The one task of a denoise job has the frames
  of the job's --frames, or ``all``, and that of an encode job ``all``. The
  attempts are the invocations that failed in a way that is worth a retry.
  Suspends and lost hosts are not among them.
"""

import argparse

from penumbra import frames
from penumbra import models
from penumbra.commands import common


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``status`` to penumbra's commands."""
    parser = commands.add_parser(
        "status",
        help="show the jobs, or the tasks of one",
        description="Shows the jobs the engine keeps, or the tasks of one.",
    )
    parser.add_argument("job", nargs="?", type=int, help="a job's id")
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(status, arguments))


def print_wait(job: models.JobView) -> None:
    """Prints why no host can take a job's queued tasks, if none can, and why
    it ended without running, if it did."""
    if job.waits is not None:
        print(f"job {job.id} waits: {job.waits}")
    if job.reason is not None:
        print(f"job {job.id} {job.state}: {job.reason}")


def after(job: models.JobView) -> str:
    """Returns the job that a job follows, as the tables show it."""
    return "-" if job.after is None else str(job.after)


def task_frames(job: models.JobView, task: models.TaskView) -> str:
    """Returns a task's frames, as the table of tasks shows them."""
    if task.first is None or task.last is None:
        return job.frames or "all"
    return (
        frames.time_code_text(task.first)
        + ".."
        + frames.time_code_text(task.last)
    )


def status(arguments: argparse.Namespace) -> int:
    """Prints the jobs, or the tasks of one."""
    engine = common.client(arguments)
    if arguments.job is None:
        jobs = engine.jobs()
        rows = [
            (
                job.id,
                job.name,
                job.user,
                job.kind,
                job.device_kind,
                job.state,
                f"{job.done}/{job.tasks}",
                job.failed,
                after(job),
            )
            for job in jobs
        ]
        header = ("JOB", "NAME", "USER", "KIND", "DEVICES", "STATE", "DONE")
        print(common.table(rows, (*header, "FAILED", "AFTER")))
        for job in jobs:
            print_wait(job)
        return common.EXIT_SUCCESS
    job = engine.job(arguments.job)
    print(
        f"job {job.id} {job.name} of {job.user}, {job.kind} on"
        f" {job.device_kind}"
        + ("" if job.after is None else f" after job {job.after}")
        + f": {job.state}, {job.done}/{job.tasks} done, {job.failed} failed"
    )
    print_wait(job)
    rows = [
        (
            task.name,
            task_frames(job, task),
            task.state,
            task.host or "-",
            task.attempts,
        )
        for task in job.task_list
    ]
    print(common.table(rows, ("TASK", "FRAMES", "STATE", "HOST", "ATTEMPTS")))
    return common.EXIT_SUCCESS
