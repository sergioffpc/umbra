# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The command line of penumbra: it reads the arguments and runs the command.

There is one program, ``penumbra``, and each thing it does is a command of
it, as in ``penumbra render`` or ``penumbra status``. Each command is a module
of its own. The module says which arguments the command takes, and holds the
function that runs it.

The program exits as umbra does: 0 for success, 1 for a failure, 2 for a
usage error. ``penumbra render --wait``, ``penumbra denoise --wait`` and
``penumbra encode --wait`` also exit with 75 (penumbra.commands.render).
"""

import argparse
from collections.abc import Sequence

import penumbra
from penumbra import exit_status
from penumbra.agent import command as agent_command
from penumbra.commands import completion
from penumbra.commands import denoise
from penumbra.commands import encode
from penumbra.commands import farm
from penumbra.commands import host
from penumbra.commands import log
from penumbra.commands import render
from penumbra.commands import setup
from penumbra.commands import status
from penumbra.commands import stop
from penumbra.engine import command as engine_command


def parser() -> argparse.ArgumentParser:
    """Returns the parser of penumbra's command line, with every command."""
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
    for command in (
        render,
        denoise,
        encode,
        status,
        log,
        stop,
        farm,
        host,
        setup,
    ):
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
            client, ``podman``, the submitting machine's podman, and for
            ``host add``, ``shell``, the host's shell, and ``token``, the
            farm token. ``setup`` takes ``shell``, this machine's,
            ``prompt``, the terminal, and ``clock`` and ``sleep``.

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
