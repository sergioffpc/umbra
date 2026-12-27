# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra status [job]`` shows the jobs, or the tasks of one job.

- For each job: its id, name, user, kind of device and state, how many of its
  tasks are done out of all, and how many failed or were cancelled. Below the
  table, a line for each job whose queued tasks no host can take, with why. A
  GPU job waits so while no enabled host has a GPU.
- For each task of a job: its frames, its state, the host of its last
  invocation, and its attempts. The attempts are the invocations that failed
  in a way that is worth a retry. Suspends and lost hosts are not among them.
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
    """Prints why no host can take a job's queued tasks, if none can."""
    if job.waits is not None:
        print(f"job {job.id} waits: {job.waits}")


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
                job.device_kind,
                job.state,
                f"{job.done}/{job.tasks}",
                job.failed,
            )
            for job in jobs
        ]
        print(
            common.table(
                rows,
                ("JOB", "NAME", "USER", "KIND", "STATE", "DONE", "FAILED"),
            )
        )
        for job in jobs:
            print_wait(job)
        return common.EXIT_SUCCESS
    job = engine.job(arguments.job)
    print(
        f"job {job.id} {job.name} of {job.user} on {job.device_kind}:"
        f" {job.state}, {job.done}/{job.tasks} done, {job.failed} failed"
    )
    print_wait(job)
    rows = [
        (
            task.name,
            frames.time_code_text(task.first)
            + ".."
            + frames.time_code_text(task.last),
            task.state,
            task.host or "-",
            task.attempts,
        )
        for task in job.task_list
    ]
    print(common.table(rows, ("TASK", "FRAMES", "STATE", "HOST", "ATTEMPTS")))
    return common.EXIT_SUCCESS
