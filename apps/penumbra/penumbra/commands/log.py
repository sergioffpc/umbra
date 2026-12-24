# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra log [job|task] [-f]`` shows what umbra printed on the hosts.

It shows one of three things:

- For a task: each of its invocations, with all that it printed. A line
  before each says which invocation it is, on which host, from when to when
  it ran, and how it ended.
- For a job: a table of its invocations, without what they printed.
- With -f: the output of the given jobs, or of the whole farm, as it comes,
  until the user presses Ctrl-C.

With -f, the lines of several hosts mix. So a prefix says where each comes
from, in a column of its own. A line of the engine itself, such as that a
task completed, has the prefix ``penumbra``:

    12 9-16 gpu02 | 2026-12-24T10:00:00Z …
    penumbra      | task 12/1-8 exited with 0 on gpu01: completed

Each job has a color, in turn from COLORS, so a seventh job has the color of
the first again. The colors are left out with --no-color, if NO_COLOR is set
and not empty (https://no-color.org/), or if stdout is not a terminal.
"""

import argparse
from collections.abc import Iterable
import os
import sys

from penumbra import frames
from penumbra import models
from penumbra.commands import common

# The colors of the jobs, in turn: green, yellow, blue, magenta, cyan and red.
# Each number is that of an escape sequence, by which a terminal changes the
# color of the text.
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
    """Prints lines of the farm's output as they come, each after its prefix.

    The column of the prefix is as wide as the longest so far. So it may grow
    as the lines come.

    Args:
        lines: The lines, which the iterator gives as the engine sends them.
        color: Whether to color the prefixes.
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
