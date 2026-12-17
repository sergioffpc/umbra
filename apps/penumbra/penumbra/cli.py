# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The penumbra command line parses its commands and dispatches them.

penumbra's commands are subcommands of one program, ``penumbra``, as
umbra's are of ``umbra``. Each command is a module of its own. The module
adds its parser to the program's, and runs once the command line is parsed.

Exit statuses follow umbra's: 0 success, 1 a failure, 2 a usage error.
"""

import argparse
from collections.abc import Sequence

import penumbra
from penumbra import exit_status
from penumbra.agent import command as agent_command
from penumbra.commands import completion
from penumbra.commands import host
from penumbra.commands import log
from penumbra.commands import render
from penumbra.commands import status
from penumbra.commands import stop
from penumbra.engine import command as engine_command


def parser() -> argparse.ArgumentParser:
    """Returns the parser of penumbra's command line."""
    program = argparse.ArgumentParser(
        prog="penumbra",
        description="umbra's render farm manager.",
    )
    program.add_argument(
        "--version",
        action="version",
        version=f"penumbra {penumbra.__version__}",
    )
    commands = program.add_subparsers(dest="command", metavar="COMMAND")
    for command in (render, status, log, stop, host):
        command.add_parser(commands)
    engine_command.add_parser(commands)
    agent_command.add_parser(commands)
    completion.add_parser(commands)
    return program


def main(argv: Sequence[str] | None = None, **given: object) -> int:
    """Runs penumbra's command line.

    Args:
        argv: The arguments without the program name. None takes those
            of the process.
        **given: Objects that the commands would make themselves, given
            instead, as tests give them. They are ``client``, the engine's
            client, and ``podman``, the submitting machine's podman.

    Returns:
        The process exit status.
    """
    program = parser()
    arguments = program.parse_args(argv)
    for name, value in given.items():
        setattr(arguments, name, value)
    if arguments.command is None:
        program.print_help()
        return exit_status.USAGE
    return arguments.run(arguments)
