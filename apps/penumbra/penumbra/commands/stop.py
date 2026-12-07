# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra stop <job|task>``: suspends the running tasks of a job, or a
task, and takes the rest out of the queue.

Each running task's umbra receives SIGTERM, writes its checkpoint and exits
with 75; nothing is deleted, and rendering the job again resumes it. A job
or a task with nothing to stop is refused, saying why.
"""

import argparse

from penumbra.commands import common


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``stop`` to penumbra's commands."""
    parser = commands.add_parser(
        "stop",
        help="suspend a job or a task, and take it out of the queue",
        description="Suspends the running tasks of a job, or a task, which"
        " keep their checkpoints, and takes the rest out of the queue.",
    )
    parser.add_argument(
        "target", type=common.target, help="a job, 12, or a task, 12/1-4"
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(stop, arguments))


def stop(arguments: argparse.Namespace) -> int:
    """Stops a job or a task."""
    engine = common.client(arguments)
    target = arguments.target
    if target.task is None:
        job = engine.stop_job(target.job)
        print(f"job {job.id} stopping: {job.state}")
    else:
        task = engine.stop_task(target.job, target.task)
        print(f"task {target} stopping: {task.state}")
    return common.EXIT_SUCCESS
