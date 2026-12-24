# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra status [job]`` shows the jobs, or the tasks of one job.

- For each job: its id, name, user and state, how many of its tasks are done
  out of all, and how many failed or were cancelled.
- For each task of a job: its frames, its state, the host of its last
  invocation, and its attempts. The attempts are the invocations that failed
  in a way that is worth a retry. Suspends and lost hosts are not among them.
"""

import argparse

from penumbra import frames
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


def status(arguments: argparse.Namespace) -> int:
    """Prints the jobs, or the tasks of one."""
    engine = common.client(arguments)
    if arguments.job is None:
        rows = [
            (
                job.id,
                job.name,
                job.user,
                job.state,
                f"{job.done}/{job.tasks}",
                job.failed,
            )
            for job in engine.jobs()
        ]
        print(
            common.table(
                rows, ("JOB", "NAME", "USER", "STATE", "DONE", "FAILED")
            )
        )
        return common.EXIT_SUCCESS
    job = engine.job(arguments.job)
    print(
        f"job {job.id} {job.name} of {job.user}: {job.state},"
        f" {job.done}/{job.tasks} done, {job.failed} failed"
    )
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
