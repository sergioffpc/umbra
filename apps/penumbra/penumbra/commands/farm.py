# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra farm`` shows the farm as a whole: its engine, what it renders
with, what its hosts add up to, and the table of the hosts.

    engine   http://engine.example:8740   penumbra 0.9.0 (a1b2c3d), up 3 days
    umbra    ghcr.io/sergioffpc/umbra:0.9.0
    mounts   /mnt/renders, /mnt/shots
    database PostgreSQL
    hosts    12: 10 enabled, 1 disabled, 1 offline
    devices  22 CPU nodes, 1 408 cores, 5.5 TiB, on the 11 hosts online
             20 GPUs: 16 × NVIDIA RTX 6000 Ada (48 GiB), 4 × NVIDIA L4 (24 GiB)
    unknown  the devices of cpu03, whose agent has not sent them

    HOST   STATE    TASK  CPUS                          GPUS              ...
    gpu01  enabled  -     2 × AMD EPYC 9354 (64 cores)  2 × RTX 6000 Ada  ...

The engine computes the view (penumbra.models.FarmView), and the command only
formats it. ``database`` names the kind of the engine's database alone, since
its URL may hold a password. The devices are those of the hosts that are not
offline. A host whose agent has not sent its devices adds none, and the line
``unknown`` names it. The GPUs are those that umbra can use, and a line of
their own counts those that it cannot, with why. The table is that of
``penumbra host`` (penumbra.commands.host). A host whose penumbra is of
another version than the engine's says its own in the column WHY: the engine
gives it no work until it moves to the engine's version.

With --json, the command prints the engine's view as one object, with the
engine's URL as ``engine``.
"""

import argparse
import collections
import json

from penumbra import models
from penumbra.commands import common
from penumbra.commands import host

# How the text names each kind of database.
DATABASE_NAMES = {
    models.DatabaseKind.SQLITE: "SQLite",
    models.DatabaseKind.POSTGRESQL: "PostgreSQL",
    models.DatabaseKind.MARIADB: "MariaDB",
}
# The units of an uptime, largest first, with their seconds.
UPTIME_UNITS = (("day", 86400), ("hour", 3600), ("minute", 60))
# The width of the labels, that of the widest, ``database``, and a space.
LABEL_WIDTH = len("database") + 1
# How many characters of a commit's name the text shows, as git shortens it.
SHORT_COMMIT = 7


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``farm`` to penumbra's commands."""
    parser = commands.add_parser(
        "farm",
        help="show the farm: its engine, its hosts and their devices",
        description="Shows the farm's engine, its umbra image, mounts and"
        " database, the totals of its hosts and their devices, and the"
        " table of the hosts.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="print the engine's view of the farm, as JSON",
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(farm, arguments))


def farm(arguments: argparse.Namespace) -> int:
    """Prints the farm."""
    engine = common.client(arguments)
    view = engine.farm_view()
    if arguments.json:
        print(
            json.dumps({"engine": engine.url, **view.model_dump(mode="json")})
        )
        return common.EXIT_SUCCESS
    lines = summary(engine.url, view)
    print(
        "\n".join(
            f"{label:<{LABEL_WIDTH}}{text}".rstrip() for label, text in lines
        )
    )
    print()
    print(host.host_table(view.hosts, view.version))
    return common.EXIT_SUCCESS


def plural(count: int, noun: str) -> str:
    """Returns a count with its noun, ``1 host`` or ``2 hosts``."""
    return f"{count_text(count)} {noun}{"" if count == 1 else "s"}"


def count_text(count: int) -> str:
    """Returns a count with its thousands apart, ``1 536``."""
    return f"{count:,}".replace(",", " ")


def uptime(seconds: float) -> str:
    """Returns how long the engine has run, in its largest whole unit:
    ``up 3 days``."""
    for unit, length in UPTIME_UNITS:
        if seconds >= length:
            return f"up {plural(int(seconds // length), unit)}"
    return f"up {plural(int(max(seconds, 0)), "second")}"


def commit_text(commit: str) -> str:
    """Returns a commit's name shortened, keeping ``-dirty`` at its end."""
    dirty = commit.endswith("-dirty")
    short = commit.removesuffix("-dirty")
    if short != "unknown":
        short = short[:SHORT_COMMIT]
    return short + ("-dirty" if dirty else "")


def summary(url: str, view: models.FarmView) -> list[tuple[str, str]]:
    """Returns the labelled lines above the table."""
    engine = (
        f"{url}   penumbra {view.version} ({commit_text(view.commit)}),"
        f" {uptime(view.now - view.started)}"
    )
    lines = [
        ("engine", engine),
        ("umbra", view.image),
        ("mounts", ", ".join(view.mounts) or "none"),
        ("database", DATABASE_NAMES[view.database]),
        ("hosts", host_counts(view.host_counts)),
    ]
    lines += total_lines(view.devices)
    if view.devices.unknown:
        names = ", ".join(view.devices.unknown)
        whose = "agent has" if len(view.devices.unknown) == 1 else "agents have"
        lines.append(
            ("unknown", f"the devices of {names}, whose {whose} not sent them")
        )
    return lines


def host_counts(counts: models.HostCounts) -> str:
    """Returns the line of the hosts: how many, then those of each state
    that has any."""
    parts = [
        f"{count} {name}"
        for count, name in (
            (counts.enabled, "enabled"),
            (counts.disabled, "disabled"),
            (counts.quarantined, "quarantined"),
            (counts.offline, "offline"),
        )
        if count
    ]
    return f"{counts.total}: {", ".join(parts)}" if parts else "0"


def gpu_text(groups: list[models.GpuGroup]) -> str:
    """Returns groups of GPUs as ``penumbra host`` groups its columns:
    ``2 × NVIDIA L40S (48 GiB)``, or the text alone for one."""
    counts = collections.Counter[str]()
    for group in groups:
        text = (
            f"{group.product or "a GPU"} ({host.gibibytes(group.memory_bytes)})"
        )
        counts[
            f"{text}, {group.reason}" if group.reason else text
        ] += group.count
    return host.grouped(counts, {text: text for text in counts})


def total_lines(devices: models.DeviceTotals) -> list[tuple[str, str]]:
    """Returns the lines of the devices: the CPU nodes, the GPUs that umbra
    can use, and those that it cannot, if any."""
    if not devices.hosts:
        return [("devices", "none: no host is online")]
    online = (
        "the 1 host online"
        if devices.hosts == 1
        else f"the {count_text(devices.hosts)} hosts online"
    )
    lines = [
        (
            "devices",
            f"{plural(devices.cpu_nodes, "CPU node")},"
            f" {plural(devices.cores, "core")},"
            f" {host.size_text(devices.memory_bytes)}, on {online}",
        )
    ]
    usable = sum(group.count for group in devices.gpus)
    if usable:
        lines.append(("", f"{plural(usable, "GPU")}: {gpu_text(devices.gpus)}"))
    else:
        lines.append(("", "no GPU that umbra can use"))
    unusable = sum(group.count for group in devices.unusable)
    if unusable:
        that = "that umbra cannot use"
        lines.append(
            (
                "",
                f"{plural(unusable, "GPU")} {that}:"
                f" {gpu_text(devices.unusable)}",
            )
        )
    return lines
