# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra host add <destination>`` installs the agent on a host, over SSH.

The problem. A host joins the farm when its agent starts
(penumbra.agent.agent). Before that, the host needs the farm token as a
secret of podman, podman's service, and a way to start the agent at boot and
after it ends. The agent's mounts have to match those of the engine, and only
a host with GPUs gives them to the agent. Each of these is easy to get wrong
by hand, on each host.

The solution. The command runs on the administrator's machine. It asks the
engine what a host needs: the engine's version, the penumbra image of that
version, the farm's mounts and its grace period. Then it reaches the host
with the system's ``ssh``, so with the administrator's keys and
``~/.ssh/config``. ``<destination>`` is what ``ssh`` takes, such as
``farm@render07``. penumbra stores no key, and the engine never reaches a
host over SSH (docs/adr/0103-penumbra-host-add-installs-the-agent-over-ssh.md).

The steps. Each runs one shell script on the host, and prints one line:

1. **podman.** podman is rootless, and of version 4.6 or later, the first that
   reads every key of the unit below. The step also reads the host's name,
   its user, and whether ``/etc/cdi/nvidia.yaml`` exists. That file tells
   podman how to give the GPUs to a container. A host without it has no GPU
   for the farm.
2. **mounts.** Every mount of the farm is a directory on the host. The step
   fails with those that are not.
3. **farm token.** The token becomes the podman secret ``penumbra-token``. It
   goes on the SSH connection's stdin, never on a command line, which other
   users of a machine can read. The secret carries a label with the token's
   SHA-256, a number computed from the token, from which the token cannot be
   found again. So a second run sees whether the secret holds the same token.
4. **podman.socket.** podman's service, through which the agent drives podman
   (penumbra.agent.podman).
5. **lingering.** systemd starts the services of a user at boot only if the
   user lingers. Without it, the agent would run only while someone of that
   user is logged in. Where the user may not enable it, the step fails with
   the command that an administrator runs.
6. **image.** The host pulls the penumbra image of the engine's version, and
   names it ``localhost/penumbra-agent:current``, the local tag that the unit
   runs. The agent moves that tag itself when the engine is upgraded
   (penumbra.agent.agent, on the engine's version).
7. **unit.** A Quadlet unit, ``~/.config/containers/systemd/
   penumbra-agent.container``. Quadlet is the part of podman that turns such
   a file into a service of systemd, which runs the container (see ``unit``).
8. **agent.** systemd reads the unit again and starts the agent. The command
   then waits until the engine lists the host, online and of its version. If
   that takes longer than WAIT, it fails with the agent's last lines of log.

A second run. Each step first looks at what the host has, and changes only
what differs. Its line then says ``unchanged``. The agent restarts only if the
token, the image or the unit changed, or if it does not run.

penumbra.commands.quadlet holds the steps that ``penumbra setup`` runs too:
the secret, lingering, the unit and the start.

At the end, the command records the destination with the engine, under the
host's name. ``penumbra host sync`` reaches the host there, and runs the same
steps on it (penumbra.commands.host_sync). A dry run, which ``host sync``
makes with ``--dry-run``, runs only the part of each step that looks, and
reports what the rest would change.
"""

import argparse
from collections.abc import Callable, Sequence
import dataclasses
import ipaddress
import pathlib
import shlex
import subprocess
import time
import urllib.parse

from penumbra import client as client_module
from penumbra import models
from penumbra import token as token_module
from penumbra.commands import common
from penumbra.commands import quadlet

# The local tag of the agent's image, which the unit runs.
AGENT_TAG = "localhost/penumbra-agent:current"
# The unit, its service and its container.
UNIT = "penumbra-agent.container"
SERVICE = "penumbra-agent.service"
CONTAINER = "penumbra-agent"
# The podman secret of the farm token.
SECRET = "penumbra-token"
# The file of CDI that a host with NVIDIA GPUs has.
CDI_FILE = "/etc/cdi/nvidia.yaml"
# Where the agent's container finds podman's socket.
SOCKET = "unix:///run/podman/podman.sock"
# How long the agent may take, past the grace period, to stop: it reports its
# invocation and says goodbye. Then how much longer systemd waits for the
# container to end, in seconds.
STOP_MARGIN = 60
SYSTEMD_MARGIN = 30
# How long systemd waits before it starts the agent again, in seconds. With
# no limit on the starts, an agent that ends at once, as before the network is
# up, comes back every RESTART seconds.
RESTART = 10
# How long the command waits for the engine to list the host, and how often
# it asks, in seconds.
WAIT = 120.0
POLL = 2.0


class Ssh(quadlet.Shell):
    """Runs shell scripts on a host through the system's ``ssh``."""

    def __init__(self, destination: str):
        """Reaches a host at a destination, as ``ssh`` takes it."""
        self._destination = destination

    def run(self, step: str, script: str, stdin: str = "") -> quadlet.Ran:
        del step  # Unused: ssh runs every step alike.
        try:
            ran = subprocess.run(
                [
                    "ssh",
                    "-T",
                    "--",
                    self._destination,
                    "sh -c " + shlex.quote(script),
                ],
                input=stdin,
                capture_output=True,
                text=True,
                check=False,
            )
        except OSError as error:
            raise common.CommandError(
                common.EXIT_FAILURE, f"cannot run ssh: {error.strerror}"
            ) from error
        return quadlet.Ran(ran.returncode, ran.stdout, ran.stderr)


@dataclasses.dataclass(frozen=True)
class Facts:
    """What the first step reads of the host."""

    version: str
    user: str
    name: str
    gpus: bool


def run(arguments: argparse.Namespace) -> int:
    """Installs the agent on the host that ``arguments.host`` names."""
    url = engine_address(arguments)
    farm_token = load_token(arguments)
    engine = common.client(arguments)
    shell = getattr(arguments, "shell", None) or Ssh(arguments.host)
    install(
        quadlet.Host(shell, arguments.host),
        engine,
        url,
        farm_token,
        clock=getattr(arguments, "clock", time.monotonic),
        sleep=getattr(arguments, "sleep", time.sleep),
    )
    return common.EXIT_SUCCESS


def engine_address(arguments: argparse.Namespace) -> str:
    """Returns the engine's URL, which the hosts' agents call.

    Raises:
        CommandError: The URL names this machine.
    """
    url = arguments.engine or client_module.engine_url()
    refuse_loopback(url)
    return url


def load_token(arguments: argparse.Namespace) -> str:
    """Returns the farm token, which the hosts' agents hold.

    It is the one that the caller of cli.main gave, as the tests do, or the
    one of the command's options.

    Raises:
        CommandError: There is no farm token.
    """
    farm_token = getattr(arguments, "token", None)
    if farm_token is not None:
        return farm_token
    try:
        return token_module.load(
            pathlib.Path(arguments.token_file) if arguments.token_file else None
        )
    except token_module.TokenError as error:
        raise common.CommandError(common.EXIT_USAGE, str(error)) from error


def refuse_loopback(url: str) -> None:
    """Refuses an engine's URL that names the administrator's own machine.

    The host's agent calls the same URL, and there it would name the host.

    Raises:
        CommandError: The URL names localhost or a loopback address.
    """
    name = urllib.parse.urlsplit(url).hostname or ""
    try:
        loopback = ipaddress.ip_address(name).is_loopback
    except ValueError:
        loopback = name == "localhost"
    if loopback:
        raise common.CommandError(
            common.EXIT_USAGE,
            f"the engine's URL {url} names this machine, and the host's agent"
            " calls it too: give --engine the address by which the host"
            " reaches the engine",
        )


def install(
    host: quadlet.Host,
    engine: client_module.Client,
    url: str,
    farm_token: str,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> list[str]:
    """Runs the steps of the module on a host.

    Args:
        host: The host.
        engine: The engine's client.
        url: The engine's URL, which the agent calls.
        farm_token: The farm token.
        clock: A clock that never goes back, in seconds.
        sleep: Waits so many seconds.

    Returns:
        What changed on the host, or would in a dry run: the names of the
        steps that changed it. The unit's name is followed by the lines that
        it adds, after ``+``, and drops, after ``-``.

    Raises:
        CommandError: A step failed. The message says what the host lacks,
            and holds nothing secret.
    """
    needs = engine.host_needs()
    for mount in needs.mounts:
        refuse_in_unit(mount)
    refuse_in_unit(url)
    facts = check_podman(host)
    check_mounts(host, needs.mounts)
    changes = []
    secret = quadlet.make_secret(
        host, "farm token", SECRET, farm_token, SERVICE
    )
    if secret:
        changes.append("farm token")
    if enable_socket(host):
        changes.append("podman.socket")
    if quadlet.enable_lingering(host, facts.user, "penumbra host add"):
        changes.append("lingering")
    image = tag_image(host, needs.image)
    if image:
        changes.append("image")
    text = unit(url, facts.name, needs.mounts, needs.grace, facts.gpus)
    kind = "with the GPUs" if facts.gpus else "without GPUs"
    written = quadlet.write_unit(host, UNIT, text, kind)
    if written is not None:
        changes.append(f"unit ({", ".join(written)})" if written else "unit")
    if quadlet.start(
        host,
        "agent",
        SERVICE,
        reload=written is not None,
        restart=secret or image or written is not None,
    ):
        changes.append("agent")
    if host.run == quadlet.Run.APPLY:
        wait_for_host(host, engine, facts.name, needs.version, clock, sleep)
        record_destination(host, engine, facts.name)
    return changes


def refuse_in_unit(value: str) -> None:
    """Refuses a value that the unit cannot hold as it is.

    systemd splits a line of a unit at its spaces.

    Raises:
        CommandError: The value holds a space.
    """
    if any(character.isspace() for character in value):
        raise common.CommandError(
            common.EXIT_USAGE,
            f"'{value}' holds a space, which the agent's unit cannot hold",
        )


def check_podman(host: quadlet.Host) -> Facts:
    """Checks podman, and reads the host's name, user and GPUs.

    Raises:
        CommandError: podman is missing, not rootless, or too old.
    """
    stdout = quadlet.run_step(
        host,
        "podman",
        f"""command -v podman >/dev/null || {{ echo missing; exit 0; }}
podman info --format '{{{{.Host.Security.Rootless}}}} {{{{.Version.Version}}}}'
id -un
uname -n
if [ -e {CDI_FILE} ]; then echo gpus; else echo cpus; fi
""",
    )
    lines = stdout.split("\n")
    if lines[0] == "missing":
        quadlet.fail(host, "podman is not installed")
    rootless, _, version = lines[0].partition(" ")
    if rootless != "true":
        quadlet.fail(
            host,
            f"the podman of {lines[1]} is not rootless: the farm's user"
            " runs the agent without the rights of an administrator",
        )
    if quadlet.version_tuple(version) < quadlet.OLDEST_PODMAN:
        oldest = ".".join(str(part) for part in quadlet.OLDEST_PODMAN)
        quadlet.fail(
            host, f"podman {version} is too old: the agent needs {oldest}"
        )
    facts = Facts(version, lines[1], lines[2], lines[3] == "gpus")
    if host.name is not None and facts.name != host.name:
        quadlet.fail(
            host,
            f"the host is named {facts.name}, and the engine knows"
            f" {host.destination} as {host.name}",
        )
    quadlet.report(
        host,
        "podman",
        f"{version}, rootless, {"with" if facts.gpus else "without"} GPUs",
    )
    return facts


def check_mounts(host: quadlet.Host, mounts: Sequence[str]) -> None:
    """Checks that every mount of the farm is a directory on the host.

    Raises:
        CommandError: Some are not. The message names them.
    """
    paths = " ".join(shlex.quote(mount) for mount in mounts)
    stdout = quadlet.run_step(
        host,
        "mounts",
        f"for mount in {paths}; do"
        ' [ -d "$mount" ] || printf "%s\\n" "$mount"; done\n',
    )
    missing = stdout.split("\n")[:-1] if stdout else []
    if missing:
        quadlet.fail(
            host,
            "the host lacks the farm's mounts "
            + ", ".join(f"'{mount}'" for mount in missing),
        )
    quadlet.report(host, "mounts", ", ".join(mounts) or "none")


def enable_socket(host: quadlet.Host) -> bool:
    """Enables and starts podman's service, unless it runs.

    Returns:
        Whether the service changed.
    """
    stdout = quadlet.run_step(
        host,
        "podman.socket",
        f"""if systemctl --user is-enabled --quiet podman.socket \
&& systemctl --user is-active --quiet podman.socket; then
  echo unchanged
  exit 0
fi
{quadlet.WOULD}
systemctl --user enable --now podman.socket >/dev/null 2>&1
echo changed
""",
    )
    changed = quadlet.outcome(stdout)
    quadlet.report(host, "podman.socket", "enabled" if changed else "unchanged")
    return changed


def tag_image(host: quadlet.Host, image: str) -> bool:
    """Pulls the agent's image, and names it with the local tag.

    Returns:
        Whether the tag moved.
    """
    stdout = quadlet.run_step(
        host,
        "image",
        f"""image={shlex.quote(image)}
if ! podman image exists "$image"; then
  {quadlet.WOULD}
  podman pull -q "$image" >/dev/null
fi
want=$(podman image inspect --format '{{{{.Id}}}}' "$image")
have=$(podman image inspect --format '{{{{.Id}}}}' {AGENT_TAG} \
2>/dev/null || true)
if [ "$want" = "$have" ]; then echo unchanged; exit 0; fi
{quadlet.WOULD}
podman tag "$image" {AGENT_TAG}
echo changed
""",
    )
    changed = quadlet.outcome(stdout)
    quadlet.report(
        host,
        "image",
        f"{AGENT_TAG} is {image}" if changed else f"{image}, unchanged",
    )
    return changed


def unit(
    url: str,
    name: str,
    mounts: Sequence[str],
    grace: float,
    gpus: bool,
) -> str:
    """Returns the text of the agent's Quadlet unit.

    The unit runs the image of the local tag, with the options that the
    manual gives ``podman run`` (apps/penumbra/README.md, "Starting an agent
    by hand"):

    - the host's network, and the host's name;
    - root as the user, which rootless podman maps to the farm's user;
    - podman's socket, under the user's runtime directory, ``%t`` to systemd;
    - the farm's mounts at the same paths;
    - the GPUs' CDI device, on a host with GPUs;
    - the farm token, from the secret.

    systemd starts the agent again RESTART seconds after it ends, whatever
    its exit status, as often as it ends, and at boot. A stop gives the agent
    the grace period, and a margin to report its invocation.

    Args:
        url: The engine's URL.
        name: The host's name.
        mounts: The farm's mounts.
        grace: The farm's grace period, in seconds.
        gpus: Whether the host has GPUs for the farm.
    """
    stop = int(grace + 0.999) + STOP_MARGIN
    lines = [
        "# penumbra's agent, written by penumbra host add.",
        "[Unit]",
        "Description=penumbra's agent",
        "StartLimitIntervalSec=0",
        "Wants=network-online.target podman.socket",
        "After=network-online.target podman.socket",
        "",
        "[Container]",
        f"ContainerName={CONTAINER}",
        f"Image={AGENT_TAG}",
        "Pull=never",
        "Network=host",
        f"HostName={quadlet.escape(name)}",
        "User=0",
        "Group=0",
        "Volume=%t/podman/podman.sock:/run/podman/podman.sock",
        *(
            f"Volume={quadlet.escape(mount)}:{quadlet.escape(mount)}"
            for mount in mounts
        ),
        *(["AddDevice=nvidia.com/gpu=all"] if gpus else []),
        f"Secret={SECRET},type=env,target=PENUMBRA_TOKEN",
        f"PodmanArgs=--stop-timeout={stop}",
        f"Exec=agent --engine={quadlet.escape(url)} --podman={SOCKET}"
        f" --follow={AGENT_TAG}",
        "",
        "[Service]",
        "Restart=always",
        f"RestartSec={RESTART}",
        f"TimeoutStopSec={stop + SYSTEMD_MARGIN}",
        "",
        "[Install]",
        "WantedBy=default.target",
    ]
    return "\n".join(lines) + "\n"


def wait_for_host(
    host: quadlet.Host,
    engine: client_module.Client,
    name: str,
    version: str,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
) -> None:
    """Waits until the engine lists the host, online and of its version.

    Raises:
        CommandError: The engine does not list it within WAIT. The message
            holds the agent's last lines of log.
    """
    deadline = clock() + WAIT
    while True:
        if any(
            listed.name == name and listed.online and listed.version == version
            for listed in hosts(engine)
        ):
            quadlet.report(host, "engine", f"{name} is in the farm")
            return
        if clock() >= deadline:
            break
        sleep(POLL)
    log = quadlet.log(host, SERVICE)
    quadlet.fail(
        host,
        f"the engine does not list {name} after {WAIT:g} s. The agent's"
        f" log:\n{log.rstrip()}",
    )


def record_destination(
    host: quadlet.Host, engine: client_module.Client, name: str
) -> None:
    """Records the host's destination with the engine, under its name.

    Raises:
        CommandError: The engine refused it.
    """
    try:
        engine.set_destination(name, host.destination)
    except client_module.ClientError as error:
        quadlet.fail(
            host, f"the engine does not record the destination: {error}"
        )


def hosts(engine: client_module.Client) -> list[models.HostView]:
    """Returns the hosts, or none while the engine cannot be reached."""
    try:
        return engine.hosts()
    except client_module.ClientError:
        return []
