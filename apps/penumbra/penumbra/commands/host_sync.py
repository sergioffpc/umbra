# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra host sync`` brings every host to the engine's configuration.

The problem. ``penumbra host add`` gives a host's agent what the engine's
configuration says when it runs: the engine's address, the farm's mounts, the
penumbra version and the farm token. It gives the GPUs only to a host that has
them. When the farm changes one of these, as with a mount added to
``engine.toml``, every host has to be installed again.

The solution. The command runs on the administrator's machine, as ``host add``
does. It asks the engine for the hosts, and for each one runs the steps of
``host add`` again (penumbra.commands.host_add), through the system's
``ssh``. A step changes only what differs, so a host that has the engine's
configuration changes nothing. The engine keeps the SSH destination of each
host that ``host add`` installed. A host whose agent was started by hand has
none, and the command leaves it as it is.

A host whose agent has to change starts it again. systemd stops the agent as
its unit says, with the grace period: the agent stops its task, umbra writes
a checkpoint, and the task goes back into the queue for another host. So the
command syncs one host at a time by default, and the rest of the farm goes on
rendering. ``--parallel N`` syncs N at once.

The command prints one line for each host, as the host ends:

- ``same``: the host has the engine's configuration;
- ``changed: <what>``: the steps that changed the host. The unit's name is
  followed by the lines it adds, after ``+``, and drops, after ``-``;
- ``would change: <what>``: the same, in a dry run, which changes nothing;
- ``skipped: <why>``: the engine has no destination for the host, or lists
  no host of a name of ``--host``;
- ``failed: <why>``: a step failed, or ssh could not reach the host. The other
  hosts go on.

It exits with 0 when each host is the same or changed, and with 1 otherwise.
"""

import argparse
from collections.abc import Callable, Sequence
from concurrent import futures
import dataclasses
import enum
import time

from penumbra import client as client_module
from penumbra import models
from penumbra.commands import common
from penumbra.commands import host_add
from penumbra.commands import quadlet


class Result(enum.StrEnum):
    """What the command did to a host, as its line says it."""

    SAME = "same"
    CHANGED = "changed"
    WOULD_CHANGE = "would change"
    SKIPPED = "skipped"
    FAILED = "failed"


# The results after which the command exits with 0.
SUCCESSES = (Result.SAME, Result.CHANGED, Result.WOULD_CHANGE)


@dataclasses.dataclass(frozen=True)
class Outcome:
    """What the command did to a host, and why or what."""

    name: str
    result: Result
    detail: str = ""

    def line(self) -> str:
        """Returns the host's line, as ``render07: changed: unit``."""
        if not self.detail:
            return f"{self.name}: {self.result}"
        return f"{self.name}: {self.result}: {self.detail}"


@dataclasses.dataclass(frozen=True)
class Farm:
    """What every host gets, and how the command reaches it.

    Attributes:
        engine: The engine's client.
        url: The engine's URL, which the agents call.
        farm_token: The farm token.
        shells: Returns the shell of a host, from its destination.
        run: Whether the steps change the hosts.
        clock: A clock that never goes back, in seconds.
        sleep: Waits so many seconds.
    """

    engine: client_module.Client
    url: str
    farm_token: str
    shells: Callable[[str], quadlet.Shell] = host_add.Ssh
    run: quadlet.Run = quadlet.Run.APPLY
    clock: Callable[[], float] = time.monotonic
    sleep: Callable[[float], None] = time.sleep


def run(arguments: argparse.Namespace) -> int:
    """Syncs the hosts, as ``arguments`` say."""
    farm = Farm(
        common.client(arguments),
        host_add.engine_address(arguments),
        host_add.load_token(arguments),
        shells=getattr(arguments, "shells", None) or host_add.Ssh,
        run=quadlet.Run.DRY if arguments.dry_run else quadlet.Run.APPLY,
        clock=getattr(arguments, "clock", time.monotonic),
        sleep=getattr(arguments, "sleep", time.sleep),
    )
    return sync_farm(farm, arguments.names or (), arguments.parallel)


def sync(
    engine: client_module.Client,
    url: str,
    farm_token: str,
    shells: Callable[[str], quadlet.Shell] = host_add.Ssh,
    names: Sequence[str] = (),
    parallel: int = 1,
    say: Callable[[str], None] = print,
    **options,
) -> int:
    """Syncs the hosts that the engine lists, and prints a line for each.

    Args:
        engine: The engine's client.
        url: The engine's URL, which the agents call.
        farm_token: The farm token.
        shells: Returns the shell of a host, from its destination.
        names: The hosts to sync. None given names every host.
        parallel: How many hosts are synced at once.
        say: Prints a line.
        **options: ``run``, ``clock`` and ``sleep`` of Farm.

    Returns:
        The exit status.
    """
    farm = Farm(engine, url, farm_token, shells, **options)
    return sync_farm(farm, names, parallel, say)


def sync_farm(
    farm: Farm,
    names: Sequence[str],
    parallel: int,
    say: Callable[[str], None] = print,
) -> int:
    """Syncs the hosts of a farm, and prints a line for each.

    Args:
        farm: The farm.
        names: The hosts to sync. None given names every host.
        parallel: How many hosts are synced at once.
        say: Prints a line.

    Returns:
        The exit status.
    """
    listed = farm.engine.hosts()
    known = {host.name for host in listed}
    outcomes = [
        Outcome(name, Result.SKIPPED, "the engine lists no such host")
        for name in dict.fromkeys(names)
        if name not in known
    ]
    for outcome in outcomes:
        say(outcome.line())
    chosen = [host for host in listed if not names or host.name in names]
    with futures.ThreadPoolExecutor(max_workers=parallel) as pool:
        pending = [pool.submit(sync_host, farm, host) for host in chosen]
        for done in futures.as_completed(pending):
            outcome = done.result()
            say(outcome.line())
            outcomes.append(outcome)
    if all(outcome.result in SUCCESSES for outcome in outcomes):
        return common.EXIT_SUCCESS
    return common.EXIT_FAILURE


def sync_host(farm: Farm, listed: models.HostView) -> Outcome:
    """Runs the steps of ``penumbra host add`` on a host the engine lists.

    The steps print nothing: the outcome says what they did.
    """
    destination = listed.destination
    if destination is None:
        return Outcome(
            listed.name,
            Result.SKIPPED,
            "its agent was started by hand: run"
            " 'penumbra host add <destination>' once",
        )
    host = quadlet.Host(
        farm.shells(destination),
        destination,
        lambda line: None,
        farm.run,
        listed.name,
    )
    try:
        changes = host_add.install(
            host,
            farm.engine,
            farm.url,
            farm.farm_token,
            clock=farm.clock,
            sleep=farm.sleep,
        )
    except common.CommandError as error:
        why = error.message.removeprefix(f"{destination}: ")
        return Outcome(listed.name, Result.FAILED, why)
    except (client_module.ClientError, OSError, ValueError) as error:
        # The engine failed, or gave an answer that its model refuses.
        return Outcome(listed.name, Result.FAILED, str(error))
    if not changes:
        return Outcome(listed.name, Result.SAME)
    result = (
        Result.WOULD_CHANGE if farm.run == quadlet.Run.DRY else Result.CHANGED
    )
    return Outcome(listed.name, result, ", ".join(changes))
