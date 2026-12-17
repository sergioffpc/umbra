# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra host [disable|enable <host>]`` shows or manages the hosts.

Without a verb, the command lists the hosts. Each row gives a host's state,
the task it runs, its CPUs, GPUs and memory, and why it takes no work.

- ``disable`` takes a host out of the farm. The host takes no more tasks,
  and the task it runs goes on to its end.
- ``enable`` puts a host back in the farm, out of quarantine too.
"""

import argparse

from penumbra.commands import common


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``host`` to penumbra's commands."""
    parser = commands.add_parser(
        "host",
        help="show the hosts, or take one out of the farm and back",
        description="Shows the hosts, or disables or enables one.",
    )
    parser.add_argument(
        "action", nargs="?", choices=("disable", "enable"), help="what to do"
    )
    parser.add_argument("host", nargs="?", help="the host's name")
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(host, arguments))


def gibibytes(size: int) -> str:
    """Returns a size in bytes as GiB."""
    return f"{size / (1 << 30):.0f} GiB"


def host(arguments: argparse.Namespace) -> int:
    """Prints the hosts, or disables or enables one."""
    if arguments.action is not None and arguments.host is None:
        raise common.CommandError(
            common.EXIT_USAGE, f"host {arguments.action} needs a host's name"
        )
    if arguments.action is None and arguments.host is not None:
        raise common.CommandError(
            common.EXIT_USAGE, "say what to do with it: disable or enable"
        )
    engine = common.client(arguments)
    if arguments.action == "disable":
        print(f"host {engine.disable(arguments.host).name} disabled")
        return common.EXIT_SUCCESS
    if arguments.action == "enable":
        print(f"host {engine.enable(arguments.host).name} enabled")
        return common.EXIT_SUCCESS
    rows = [
        (
            one.name,
            one.state if one.online else f"{one.state}, offline",
            one.task or "-",
            one.cpus,
            one.gpus,
            gibibytes(one.memory),
            one.reason or "",
        )
        for one in engine.hosts()
    ]
    print(
        common.table(
            rows, ("HOST", "STATE", "TASK", "CPUS", "GPUS", "MEMORY", "WHY")
        )
    )
    return common.EXIT_SUCCESS
