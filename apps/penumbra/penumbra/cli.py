# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The penumbra command line: its commands, parsed and dispatched.

penumbra's commands are subcommands of one program, ``penumbra``, as
umbra's are of ``umbra``. Each command is a module of its own, which adds
its parser to the program's and runs once it is parsed.

Exit statuses follow umbra's: 0 success, 1 a failure, 2 a usage error.
"""

import argparse
from collections.abc import Sequence

import penumbra

# The exit status of a usage error, as umbra's and argparse's.
EXIT_USAGE = 2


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
    program.add_subparsers(dest="command", metavar="COMMAND")
    return program


def main(argv: Sequence[str] | None = None) -> int:
    """Runs penumbra's command line.

    Args:
        argv: The arguments without the program name; those of the process
            when None.

    Returns:
        The process exit status.
    """
    program = parser()
    arguments = program.parse_args(argv)
    if arguments.command is None:
        program.print_help()
        return EXIT_USAGE
    return arguments.run(arguments)
