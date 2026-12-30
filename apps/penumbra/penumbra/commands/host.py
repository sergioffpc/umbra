# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra host [add|disable|enable <host>]`` shows the hosts, or manages
one.

Alone, the command lists the hosts: the state of each, the task that it runs,
its CPUs, GPUs and memory, and why it takes no work, if it does not. A host
is offline when its agent sent no heartbeat for more than L seconds, or said
goodbye.

- ``add`` installs the agent on a host over SSH, and so adds the host to the
  farm (penumbra.commands.host_add). The host is then a destination of
  ``ssh``, such as ``farm@render07``.
- ``disable`` takes a host out of the farm. It takes no more tasks, and the
  task that it runs goes on to its end.
- ``enable`` puts a host back in the farm, out of quarantine too.

penumbra.engine.farm says what a host is, and what quarantine is.
"""

import argparse

from penumbra.commands import common
from penumbra.commands import host_add


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``host`` to penumbra's commands."""
    parser = commands.add_parser(
        "host",
        help="show the hosts, add one, or take one out of the farm and back",
        description="Shows the hosts, installs the agent on one over SSH, or"
        " disables or enables one.",
    )
    parser.add_argument(
        "action",
        nargs="?",
        choices=("add", "disable", "enable"),
        help="what to do",
    )
    parser.add_argument(
        "host",
        nargs="?",
        help="the host's name; for add, its destination of ssh, such as"
        " farm@render07",
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(host, arguments))


def gibibytes(size: int) -> str:
    """Returns a size in bytes in GiB, rounded. A GiB is 2³⁰ bytes."""
    return f"{size / (1 << 30):.0f} GiB"


def host(arguments: argparse.Namespace) -> int:
    """Prints the hosts, or disables or enables one."""
    if arguments.action is not None and arguments.host is None:
        raise common.CommandError(
            common.EXIT_USAGE, f"host {arguments.action} needs a host's name"
        )
    if arguments.action is None and arguments.host is not None:
        raise common.CommandError(
            common.EXIT_USAGE, "say what to do with it: add, disable or enable"
        )
    if arguments.action == "add":
        return host_add.run(arguments)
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
