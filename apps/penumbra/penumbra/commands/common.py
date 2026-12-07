# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What the user commands share: the engine's client, how a job or a task is
named, how errors end a command, and tables.

A job is named by its id, ``12``; a task by its job's id and its name,
``12/1-4``. An error the engine answers ends the command with its message:
with 2 when the engine refused what was asked (a 4xx), as a usage error,
and with 1 when it could not be reached or failed.
"""

import argparse
from collections.abc import Sequence
import dataclasses
import pathlib
import sys
import time

from penumbra import client as client_module
from penumbra import exit_status
from penumbra import token as token_module

# The commands' exit statuses, umbra's (penumbra.exit_status).
EXIT_SUCCESS = exit_status.SUCCESS
EXIT_FAILURE = exit_status.FAILURE
EXIT_USAGE = exit_status.USAGE


class CommandError(Exception):
    """A command that cannot go on, with its exit status and message."""

    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


@dataclasses.dataclass(frozen=True)
class Target:
    """A job, or a task of it, as the command line names it."""

    job: int
    task: str | None = None

    def __str__(self) -> str:
        return str(self.job) if self.task is None else f"{self.job}/{self.task}"


def target(text: str) -> Target:
    """Reads a job's id, ``12``, or a task's, ``12/1-4``.

    Raises:
        argparse.ArgumentTypeError: It is neither.
    """
    job, _, task = text.partition("/")
    if not job.isdigit() or (text.count("/") and not task):
        raise argparse.ArgumentTypeError(
            f"'{text}' is neither a job, such as 12, nor a task, such as"
            " 12/1-4"
        )
    return Target(int(job), task or None)


def add_engine_options(parser: argparse.ArgumentParser) -> None:
    """Adds the options that reach the engine."""
    parser.add_argument(
        "--engine",
        help=f"the engine's URL (default: ${client_module.ENVIRONMENT}, or"
        f" {client_module.DEFAULT_URL})",
    )
    parser.add_argument(
        "--token-file",
        help="the file of the farm token, readable by its owner alone"
        " (default: $PENUMBRA_TOKEN, or the file of $PENUMBRA_TOKEN_FILE or"
        " ~/.config/penumbra/token)",
    )


def client(arguments: argparse.Namespace) -> client_module.Client:
    """Returns the engine's client: the one the caller gave, or one
    connected to --engine with the farm token.

    Raises:
        CommandError: There is no farm token.
    """
    given = getattr(arguments, "client", None)
    if given is not None:
        return given
    try:
        farm_token = token_module.load(
            pathlib.Path(arguments.token_file) if arguments.token_file else None
        )
    except token_module.TokenError as error:
        raise CommandError(EXIT_USAGE, str(error)) from error
    return client_module.Client.connect(arguments.engine, farm_token)


def refused(error: client_module.ClientError) -> CommandError:
    """Returns the command's end for an error of the engine's."""
    if error.status is not None and 400 <= error.status < 500:
        return CommandError(EXIT_USAGE, error.message)
    return CommandError(EXIT_FAILURE, error.message)


def run(command, arguments: argparse.Namespace) -> int:
    """Runs a command, and ends it with its error's status and message."""
    try:
        return command(arguments)
    except client_module.ClientError as error:
        failure = refused(error)
    except CommandError as error:
        failure = error
    print(f"penumbra: {failure.message}", file=sys.stderr)
    return failure.status


def table(rows: Sequence[Sequence[object]], header: Sequence[str]) -> str:
    """Returns rows as a table, each column as wide as its widest cell."""
    cells = [[str(cell) for cell in row] for row in [header, *rows]]
    widths = [max(len(row[i]) for row in cells) for i in range(len(header))]
    return "\n".join(
        "  ".join(
            cell.ljust(width) for cell, width in zip(row, widths)
        ).rstrip()
        for row in cells
    )


def when(seconds: float | None) -> str:
    """Returns a time as the tables show it: local, to the second."""
    if seconds is None:
        return "-"
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(seconds))
