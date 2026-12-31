# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra host [<host> | add|disable|enable <host>]`` shows the hosts,
or manages one, and ``penumbra host sync`` manages them all.

Alone, the command lists the hosts: the state of each, the task that it runs,
its CPUs, GPUs and memory, and why it takes no work, if it does not. A host
is offline when its agent sent no heartbeat for more than L seconds, or said
goodbye. The CPUs and the GPUs are named by their models, grouped:

    HOST   STATE    TASK  CPUS                          GPUS              ...
    gpu01  enabled  -     2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  ...

The CPUs are the host's CPU nodes, with their cores summed. The GPUs are those
that umbra can use. A host whose agent has not sent its devices yet shows
``unknown``.

- ``<host>`` shows one host in detail: its state and task, its software, the
  farm's mounts, each CPU node with its caches, each GPU, the NVIDIA driver,
  and the GPUs that umbra cannot use.
- ``add`` installs the agent on a host over SSH, and so adds the host to the
  farm (penumbra.commands.host_add). The host is then a destination of
  ``ssh``, such as ``farm@render07``.
- ``sync`` runs the steps of ``add`` again on every host that ``add``
  installed, so that each has the engine's configuration
  (penumbra.commands.host_sync). ``--host`` names the hosts to sync,
  ``--parallel`` how many at once, and ``--dry-run`` changes nothing.
- ``disable`` takes a host out of the farm. It takes no more tasks, and the
  task that it runs goes on to its end.
- ``enable`` puts a host back in the farm, out of quarantine too.

With --json, the list and the detail print the engine's view of the hosts,
penumbra.models.HostView, as JSON.

penumbra.engine.farm says what a host is, and what quarantine is.
penumbra.agent.gpus says where the devices come from.
"""

import argparse
import collections
from collections.abc import Sequence
import json

from penumbra import models
from penumbra.commands import common
from penumbra.commands import host_add
from penumbra.commands import host_sync

# What the command does: ``sync`` to every host, the others to the host
# they name.
ACTIONS = ("add", "sync", "disable", "enable")
# What the list and the detail show of what the host's agent has not sent.
UNKNOWN = "unknown"
# The units of a size, each 1024 times the one before.
UNITS = ("B", "KiB", "MiB", "GiB", "TiB")


class ActionOrHost(tuple[str, ...]):
    """The choices of the first argument: an action, or a host's name.

    argparse takes any word, since any word may be a host's name. Iterated,
    the choices are the actions, which ``penumbra completion`` offers.
    """

    def __contains__(self, word: object) -> bool:
        return True


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``host`` to penumbra's commands."""
    parser = commands.add_parser(
        "host",
        help="show the hosts or one of them, add one, or take one out of the"
        " farm and back",
        description="Shows the hosts, or one in detail, installs the agent on"
        " one over SSH, or disables or enables one.",
    )
    parser.add_argument(
        "action",
        nargs="?",
        choices=ActionOrHost(ACTIONS),
        metavar="host|add|sync|disable|enable",
        help="the host to show, or what to do",
    )
    parser.add_argument(
        "host",
        nargs="?",
        help="the host's name; for add, its destination of ssh, such as"
        " farm@render07",
    )
    sync = parser.add_argument_group("host sync")
    sync.add_argument(
        "--host",
        dest="names",
        action="append",
        metavar="NAME",
        help="sync only this host; give it again for more",
    )
    sync.add_argument(
        "--parallel",
        type=positive,
        metavar="N",
        help="sync N hosts at once (default: 1)",
    )
    sync.add_argument(
        "--dry-run",
        action="store_true",
        help="show what would change on each host, and change nothing",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="print the engine's view of the hosts, as JSON",
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(host, arguments))


def positive(text: str) -> int:
    """Reads a count of 1 or more."""
    try:
        count = int(text)
    except ValueError:
        count = 0
    if count < 1:
        raise argparse.ArgumentTypeError(f"'{text}' is not 1 or more")
    return count


def gibibytes(size: int) -> str:
    """Returns a size in bytes in GiB, rounded. A GiB is 2³⁰ bytes."""
    return f"{size / (1 << 30):.0f} GiB"


def size_text(size: int) -> str:
    """Returns a size in bytes in the largest unit that keeps it 1 or more,
    to a tenth: ``32 KiB``, ``15.5 GiB``."""
    value = float(size)
    unit = 0
    while value >= 1024 and unit < len(UNITS) - 1:
        value /= 1024
        unit += 1
    return f"{value:.1f}".removesuffix(".0") + f" {UNITS[unit]}"


def grouped(counts: collections.Counter[str], texts: dict[str, str]) -> str:
    """Returns the groups of a column: ``2 × <text>``, or the text alone for
    one, joined by commas in the order that the host lists them."""
    return ", ".join(
        text if counts[key] == 1 else f"{counts[key]} × {text}"
        for key, text in texts.items()
    )


def cpu_models(devices: models.Devices | None) -> str:
    """Returns the CPUS column: the CPU nodes by model, with their cores."""
    if devices is None:
        return UNKNOWN
    counts = collections.Counter(node.model for node in devices.cpus)
    cores = collections.Counter[str]()
    for node in devices.cpus:
        cores[node.model] += node.cores
    texts = {
        node.model: f"{node.model} ({cores[node.model]} cores)"
        for node in devices.cpus
    }
    return grouped(counts, texts) or "none"


def gpu_models(devices: models.Devices | None) -> str:
    """Returns the GPUS column: the usable GPUs by product, without the
    maker's name that each starts with."""
    if devices is None:
        return UNKNOWN
    products = [gpu.product for gpu in devices.gpus if gpu.usable]
    texts = {
        product: product.removeprefix("NVIDIA ").strip() or "a GPU"
        for product in products
    }
    return grouped(collections.Counter(products), texts) or "none"


def check_arguments(arguments: argparse.Namespace) -> None:
    """Refuses the arguments that do not go together.

    Raises:
        CommandError: They do not.
    """
    action, name = arguments.action, arguments.host
    if action == "sync":
        if name is not None:
            raise common.CommandError(
                common.EXIT_USAGE,
                "host sync takes no host's name: give it with --host",
            )
        return
    if arguments.names or arguments.parallel or arguments.dry_run:
        raise common.CommandError(
            common.EXIT_USAGE,
            "--host, --parallel and --dry-run are options of host sync",
        )
    if action in ACTIONS and name is None:
        raise common.CommandError(
            common.EXIT_USAGE, f"host {action} needs a host's name"
        )
    if action not in ACTIONS and name is not None:
        raise common.CommandError(
            common.EXIT_USAGE,
            "say what to do with the host: add, disable or enable",
        )


def host(arguments: argparse.Namespace) -> int:
    """Prints the hosts or one of them, disables or enables one, or syncs
    them all."""
    check_arguments(arguments)
    action, name = arguments.action, arguments.host
    if action == "sync":
        arguments.parallel = arguments.parallel or 1
        return host_sync.run(arguments)
    if arguments.action == "add":
        return host_add.run(arguments)
    engine = common.client(arguments)
    if action == "disable":
        print(f"host {engine.disable(name).name} disabled")
        return common.EXIT_SUCCESS
    if action == "enable":
        print(f"host {engine.enable(name).name} enabled")
        return common.EXIT_SUCCESS
    hosts = engine.hosts()
    if action is None:
        if arguments.json:
            print(json.dumps([one.model_dump(mode="json") for one in hosts]))
        else:
            print(host_table(hosts))
        return common.EXIT_SUCCESS
    one = find(hosts, action)
    if arguments.json:
        print(json.dumps(one.model_dump(mode="json")))
    else:
        print(detail(one, engine.farm().mounts))
    return common.EXIT_SUCCESS


def host_table(
    hosts: Sequence[models.HostView], engine_version: str | None = None
) -> str:
    """Returns the table of the hosts.

    Args:
        hosts: The hosts.
        engine_version: The engine's version, if known. A host of another
            version then says its own in the column WHY.
    """
    rows = [
        (
            one.name,
            one.state if one.online else f"{one.state}, offline",
            one.task or "-",
            cpu_models(one.devices),
            gpu_models(one.devices),
            gibibytes(one.memory),
            why(one, engine_version),
        )
        for one in hosts
    ]
    return common.table(
        rows, ("HOST", "STATE", "TASK", "CPUS", "GPUS", "MEMORY", "WHY")
    )


def why(one: models.HostView, engine_version: str | None) -> str:
    """Returns the column WHY of a host: why it takes no work, and its
    version when it is not the engine's."""
    parts = [one.reason] if one.reason else []
    if engine_version is not None and one.version != engine_version:
        parts.append(
            f"penumbra {one.version}, not the engine's {engine_version}"
        )
    return "; ".join(parts)


def find(hosts: Sequence[models.HostView], name: str) -> models.HostView:
    """Returns the host of a name.

    Raises:
        CommandError: No host has the name. The message lists the hosts.
    """
    for one in hosts:
        if one.name == name:
            return one
    names = ", ".join(one.name for one in hosts) or "none"
    raise common.CommandError(
        common.EXIT_USAGE, f"no host {name}; the hosts are: {names}"
    )


def detail(one: models.HostView, mounts: Sequence[str]) -> str:
    """Returns the detail of a host, one labelled line per fact.

    For example:

        gpu01    enabled, idle   penumbra 0.9.0   podman 5.4.2   ubuntu 26.04
        mounts   /mnt/renders, /mnt/shots
        cpu0     AMD EPYC 9354, NUMA node 0, 32 cores, 64 threads, 128 GiB
                 L1d 32 KiB per core, L2 1 MiB per core, L3 32 MiB per 8 cores
        cpu1     AMD EPYC 9354, NUMA node 1, 32 cores, 64 threads, 128 GiB
        gpu0     NVIDIA RTX 6000 Ada, 48 GiB, compute 8.9, NUMA node 0
        driver   580.82
        unusable none

    The first line ends with the kernel. A CPU node whose caches are those of
    the node before it leaves them out. The labels take the width of the
    widest, ``unusable`` or the host's name.

    Args:
        one: The host.
        mounts: The farm's mounts.
    """
    lines = [(one.name, "   ".join(headline(one)))]
    if one.reason:
        lines.append(("why", one.reason))
    if one.system is not None:
        lines.append(("started", common.when(one.system.started)))
    lines.append(("mounts", ", ".join(mounts) or "none"))
    if one.devices is None:
        lines.append(("devices", f"{UNKNOWN}: the agent has not sent them"))
    else:
        lines += device_lines(one.devices)
    width = max(len(label) for label in ("unusable", *dict(lines))) + 1
    return "\n".join(
        f"{label:<{width}}{text}".rstrip() for label, text in lines
    )


def headline(one: models.HostView) -> list[str]:
    """Returns the parts of the detail's first line: the state and the task,
    then the software."""
    if not one.online:
        activity = "offline"
    elif one.task:
        activity = f"running {one.task}"
    else:
        activity = "idle"
    parts = [f"{one.state}, {activity}", f"penumbra {one.version}"]
    system = one.system
    if system is None:
        return [*parts, f"system {UNKNOWN}"]
    os_name = " ".join(part for part in (system.os, system.release) if part)
    return [
        *parts,
        f"podman {system.podman or UNKNOWN}",
        os_name or f"OS {UNKNOWN}",
        f"kernel {system.kernel}",
    ]


def cache_lines(node: models.CpuNode) -> list[str]:
    """Returns the caches of a CPU node: one line, or one per core group when
    its cores are not all alike."""
    lines = []
    for group in node.core_groups:
        caches = ", ".join(
            (
                f"{cache.name} {size_text(cache.size_bytes)}"
                if cache.size_bytes
                else cache.name
            )
            + (
                " per core"
                if cache.cores_per_instance == 1
                else f" per {cache.cores_per_instance} cores"
            )
            for cache in group.caches
        )
        if len(node.core_groups) > 1:
            caches = f"{group.cores} cores: {caches}"
        if caches:
            lines.append(caches)
    return lines


def device_lines(devices: models.Devices) -> list[tuple[str, str]]:
    """Returns the labelled lines of a host's devices."""
    lines = []
    previous: list[str] = []
    for node in devices.cpus:
        lines.append(
            (
                node.name,
                f"{node.model}, NUMA node {node.numa_node}, {node.cores}"
                f" cores, {node.threads} threads,"
                f" {size_text(node.memory_bytes)}",
            )
        )
        caches = cache_lines(node)
        if caches != previous:
            lines += [("", line) for line in caches]
        previous = caches
    for gpu in devices.gpus:
        if gpu.usable:
            numa = (
                "" if gpu.numa_node is None else f", NUMA node {gpu.numa_node}"
            )
            lines.append(
                (
                    gpu.name or "-",
                    f"{gpu.product}, {size_text(gpu.memory_bytes)}, compute"
                    f" {gpu.compute_capability}{numa}",
                )
            )
    if devices.gpu_error:
        lines.append(("gpus", f"none: {devices.gpu_error}"))
    if devices.driver:
        lines.append(("driver", devices.driver))
    unusable = [
        f"{gpu.product or "a GPU"} (CUDA ordinal {gpu.ordinal}): {gpu.reason}"
        for gpu in devices.gpus
        if not gpu.usable
    ]
    lines.append(("unusable", "; ".join(unusable) or "none"))
    return lines
