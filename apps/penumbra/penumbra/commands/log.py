# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra log [job|task] [-f]`` shows output and invocations.

The command shows one of three things:

- For a task: each of its invocations, then its output. A header line
  gives the job, the task, the frames, the invocation, the host, the start
  → end and the exit.
- For a job: its invocations, as a table.
- With -f: the output of the given jobs, or of the whole farm, as it
  comes. A prefix ``<job> <task> <host> |`` starts each line, in an aligned
  column, with one color per job. The engine's events start with
  ``penumbra |``.

The command leaves the colors out with --no-color, when NO_COLOR is set,
or when stdout is not a terminal (https://no-color.org/).
"""

import argparse
from collections.abc import Iterable
import os
import sys

from penumbra import frames
from penumbra import models
from penumbra.commands import common

# The ANSI colors of the jobs, in turn: green, yellow, blue, magenta, cyan,
# red.
COLORS = (32, 33, 34, 35, 36, 31)


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``log`` to penumbra's commands."""
    parser = commands.add_parser(
        "log",
        help="show the output of a job or a task, or follow the farm's",
        description="Shows a task's invocations and their output, a job's"
        " invocations, or, with -f, the output of jobs or of the farm as it"
        " comes.",
    )
    parser.add_argument(
        "targets",
        nargs="*",
        type=common.target,
        metavar="job|task",
        help="a job, 12, or a task, 12/1-4",
    )
    parser.add_argument(
        "-f",
        "--follow",
        action="store_true",
        help="follow the output of the jobs, or of the farm, as it comes",
    )
    parser.add_argument(
        "--no-color", action="store_true", help="never color the output"
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(log, arguments))


def colored(arguments: argparse.Namespace, stream=sys.stdout) -> bool:
    """Returns whether the output is colored."""
    return (
        not arguments.no_color
        and not os.environ.get("NO_COLOR")
        and stream.isatty()
    )


def log(arguments: argparse.Namespace) -> int:
    """Shows a task's or a job's invocations, or follows output."""
    engine = common.client(arguments)
    if arguments.follow:
        if any(target.task is not None for target in arguments.targets):
            raise common.CommandError(
                common.EXIT_USAGE, "-f follows jobs, or the farm, not a task"
            )
        jobs = [target.job for target in arguments.targets] or None
        lines = engine.follow(jobs)
        try:
            follow(lines, colored(arguments))
        except KeyboardInterrupt:
            pass
        finally:
            lines.close()
        return common.EXIT_SUCCESS
    if len(arguments.targets) != 1:
        raise common.CommandError(
            common.EXIT_USAGE,
            "name one job or task, or follow jobs or the farm with -f",
        )
    target = arguments.targets[0]
    if target.task is None:
        rows = [
            (
                one.id,
                one.task,
                one.host,
                common.when(one.started),
                common.when(one.ended),
                one.state,
                "-" if one.exit_status is None else one.exit_status,
            )
            for one in engine.invocations(target.job)
        ]
        print(
            common.table(
                rows,
                ("INVOCATION", "TASK", "HOST", "START", "END", "STATE", "EXIT"),
            )
        )
        return common.EXIT_SUCCESS
    task = engine.task(target.job, target.task)
    span = (
        frames.time_code_text(task.first)
        + ".."
        + frames.time_code_text(task.last)
    )
    for one in engine.invocations(target.job, target.task):
        end = "running" if one.ended is None else common.when(one.ended)
        outcome = (
            f"exit {one.exit_status}"
            if one.exit_status is not None
            else one.fault or one.state
        )
        print(
            f"== job {one.job}, task {one.task}, frames {span}, invocation"
            f" {one.id}, host {one.host}, {common.when(one.started)} → {end},"
            f" {outcome}"
        )
        sys.stdout.write(engine.output(one.id))
    return common.EXIT_SUCCESS


def follow(lines: Iterable[models.OutputLine], color: bool) -> None:
    """Prints lines of the farm's output as they come.

    A prefix in an aligned column starts each line, with one color per job.
    """
    width = 0
    colors: dict[int, int] = {}
    for line in lines:
        if line.kind == models.OutputKind.EVENT:
            prefix = "penumbra"
        else:
            prefix = f"{line.job} {line.task} {line.host}"
        width = max(width, len(prefix))
        text = f"{prefix.ljust(width)} | {line.text}"
        if color and line.kind == models.OutputKind.OUTPUT:
            code = colors.setdefault(
                line.job, COLORS[len(colors) % len(COLORS)]
            )
            text = f"\033[{code}m{prefix.ljust(width)} |\033[0m {line.text}"
        print(text, flush=True)
