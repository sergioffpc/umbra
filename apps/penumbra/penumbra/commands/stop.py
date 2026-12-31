# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra stop <job|task>`` stops a job, or one task of it.

A task that waits leaves the queue at once. A task that runs stops a little
later: its agent hears of the stop at its next heartbeat, and umbra then
writes its checkpoint and exits with 75. So the command may still print
``running``. Nothing is deleted, and rendering the job again resumes it.

The engine refuses to stop what neither waits nor runs, and its message says
why.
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
