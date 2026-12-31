# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What the user commands share.

- The names. A user writes a job as its id, ``12``, and a task as its job's
  id and its own name, ``12/1-4``.
- The client that calls the engine, and the options that say where the engine
  and the farm token are.
- The errors. A command that cannot go on prints one line on stderr, and
  exits with 2 or 1. The status is 2 when the user has to change something:
  the engine refused the call (an HTTP status from 400 to 499), or there is
  no farm token. It is 1 when the engine could not be reached, or failed.
- The tables that the commands print.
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

# The commands' exit statuses, which are umbra's (penumbra.exit_status).
EXIT_SUCCESS = exit_status.SUCCESS
EXIT_FAILURE = exit_status.FAILURE
EXIT_USAGE = exit_status.USAGE


class CommandError(Exception):
    """A command that cannot go on.

    The error carries the command's exit status and a message.
    """

    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


@dataclasses.dataclass(frozen=True)
class Target:
    """A job, or a task of it, as the command line names it."""

    job: int
    # The task's name. None for the job as a whole.
    task: str | None = None

    def __str__(self) -> str:
        return str(self.job) if self.task is None else f"{self.job}/{self.task}"


def target(text: str) -> Target:
    """Reads a job's id, ``12``, or a task's, ``12/1-4``.

    Raises:
        argparse.ArgumentTypeError: The text names neither.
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
    """Returns the engine's client.

    It is the client that the caller of cli.main gave, as the tests do.
    Otherwise it is a new one, which calls the engine of --engine with the
    farm token.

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
    """Returns the error that ends a command, for a call that failed.

    The module says which exit status it gets.
    """
    if error.status is not None and 400 <= error.status < 500:
        return CommandError(EXIT_USAGE, error.message)
    return CommandError(EXIT_FAILURE, error.message)


def run(command, arguments: argparse.Namespace) -> int:
    """Runs a command, and prints the error that ends it, if any.

    Args:
        command: The function of the command.
        arguments: The arguments that the user gave.

    Returns:
        The exit status.
    """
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
    """Returns a time as the tables show it: local, to the second.

    Args:
        seconds: The time, in seconds since the epoch. None gives ``-``.
    """
    if seconds is None:
        return "-"
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(seconds))
