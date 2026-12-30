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
"""

import argparse
from collections.abc import Callable, Sequence
import dataclasses
import hashlib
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

# The local tag of the agent's image, which the unit runs.
AGENT_TAG = "localhost/penumbra-agent:current"
# The unit, its service and its container.
UNIT_FILE = ".config/containers/systemd/penumbra-agent.container"
SERVICE = "penumbra-agent.service"
CONTAINER = "penumbra-agent"
# The podman secret of the farm token, and the label of its SHA-256.
SECRET = "penumbra-token"
DIGEST_LABEL = "penumbra.digest"
# The file of CDI that a host with NVIDIA GPUs has.
CDI_FILE = "/etc/cdi/nvidia.yaml"
# The oldest podman whose Quadlet reads every key of the unit.
OLDEST_PODMAN = (4, 6)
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
# How many lines of the agent's log a failed start shows.
LOG_LINES = 30

# The start of every script: it stops at the first command that fails, and
# finds the user's systemd as a login does.
PREAMBLE = """set -eu
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
"""


@dataclasses.dataclass(frozen=True)
class Ran:
    """How a script ran on the host."""

    status: int
    stdout: str
    stderr: str


class Shell:
    """Runs shell scripts on a host. The tests give a fake one."""

    def run(self, step: str, script: str, stdin: str = "") -> Ran:
        """Runs a script, and returns how it ran.

        Args:
            step: The name of the step, which the module lists.
            script: The script, for ``sh``.
            stdin: What the script reads on its stdin.
        """
        raise NotImplementedError


class Ssh(Shell):
    """Runs shell scripts on a host through the system's ``ssh``."""

    def __init__(self, destination: str):
        """Reaches a host at a destination, as ``ssh`` takes it."""
        self._destination = destination

    def run(self, step: str, script: str, stdin: str = "") -> Ran:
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
        return Ran(ran.returncode, ran.stdout, ran.stderr)


@dataclasses.dataclass(frozen=True)
class Facts:
    """What the first step reads of the host."""

    version: str
    user: str
    name: str
    gpus: bool


@dataclasses.dataclass(frozen=True)
class Host:
    """A host that the command installs, and how it reaches it."""

    shell: Shell
    destination: str
    say: Callable[[str], None] = print


def run(arguments: argparse.Namespace) -> int:
    """Installs the agent on the host that ``arguments.host`` names."""
    url = arguments.engine or client_module.engine_url()
    refuse_loopback(url)
    farm_token = getattr(arguments, "token", None)
    if farm_token is None:
        try:
            farm_token = token_module.load(
                pathlib.Path(arguments.token_file)
                if arguments.token_file
                else None
            )
        except token_module.TokenError as error:
            raise common.CommandError(common.EXIT_USAGE, str(error)) from error
    engine = common.client(arguments)
    shell = getattr(arguments, "shell", None) or Ssh(arguments.host)
    install(
        Host(shell, arguments.host),
        engine,
        url,
        farm_token,
        clock=getattr(arguments, "clock", time.monotonic),
        sleep=getattr(arguments, "sleep", time.sleep),
    )
    return common.EXIT_SUCCESS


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
    host: Host,
    engine: client_module.Client,
    url: str,
    farm_token: str,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> None:
    """Runs the steps of the module on a host.

    Args:
        host: The host.
        engine: The engine's client.
        url: The engine's URL, which the agent calls.
        farm_token: The farm token.
        clock: A clock that never goes back, in seconds.
        sleep: Waits so many seconds.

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
    changed = make_secret(host, farm_token)
    enable_socket(host)
    enable_lingering(host, facts.user)
    changed |= tag_image(host, needs.image)
    text = unit(url, facts.name, needs.mounts, needs.grace, facts.gpus)
    written = write_unit(host, text, facts.gpus)
    start(host, reload=written, restart=changed or written)
    wait_for_host(host, engine, facts.name, needs.version, clock, sleep)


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


def run_step(host: Host, step: str, body: str, stdin: str = "") -> str:
    """Runs a step's script on the host, and returns its stdout.

    Raises:
        CommandError: The script failed. The message gives its stderr.
    """
    ran = host.shell.run(step, PREAMBLE + body, stdin)
    if ran.status == 255:
        raise common.CommandError(
            common.EXIT_FAILURE,
            f"cannot reach {host.destination} over ssh: {ran.stderr.strip()}",
        )
    if ran.status != 0:
        raise common.CommandError(
            common.EXIT_FAILURE,
            f"{host.destination}: the step '{step}' failed:"
            f" {ran.stderr.strip() or f'exit status {ran.status}'}",
        )
    return ran.stdout


def report(host: Host, step: str, what: str) -> None:
    """Prints the line of a step."""
    host.say(f"{host.destination}: {step}: {what}")


def outcome(stdout: str) -> bool:
    """Returns whether a step's script changed the host.

    A script prints ``changed`` or ``unchanged`` last.
    """
    return stdout.split()[-1:] == ["changed"]


def check_podman(host: Host) -> Facts:
    """Checks podman, and reads the host's name, user and GPUs.

    Raises:
        CommandError: podman is missing, not rootless, or too old.
    """
    stdout = run_step(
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
        fail(host, "podman is not installed")
    rootless, _, version = lines[0].partition(" ")
    if rootless != "true":
        fail(
            host,
            f"the podman of {lines[1]} is not rootless: the farm's user"
            " runs the agent without the rights of an administrator",
        )
    if version_tuple(version) < OLDEST_PODMAN:
        oldest = ".".join(str(part) for part in OLDEST_PODMAN)
        fail(host, f"podman {version} is too old: the agent needs {oldest}")
    facts = Facts(version, lines[1], lines[2], lines[3] == "gpus")
    report(
        host,
        "podman",
        f"{version}, rootless, {"with" if facts.gpus else "without"} GPUs",
    )
    return facts


def version_tuple(version: str) -> tuple[int, ...]:
    """Returns the numbers of a version, as ``(4, 9, 3)`` of ``4.9.3``.

    It stops at the first part that is not a number, as in ``5.0.0-rc1``.
    """
    numbers = []
    for part in version.split("."):
        digits = part.split("-")[0]
        if not digits.isdigit():
            break
        numbers.append(int(digits))
    return tuple(numbers)


def fail(host: Host, message: str) -> None:
    """Ends the command with a message about the host.

    Raises:
        CommandError: Always.
    """
    raise common.CommandError(
        common.EXIT_FAILURE, f"{host.destination}: {message}"
    )


def check_mounts(host: Host, mounts: Sequence[str]) -> None:
    """Checks that every mount of the farm is a directory on the host.

    Raises:
        CommandError: Some are not. The message names them.
    """
    paths = " ".join(shlex.quote(mount) for mount in mounts)
    stdout = run_step(
        host,
        "mounts",
        f"for mount in {paths}; do"
        ' [ -d "$mount" ] || printf "%s\\n" "$mount"; done\n',
    )
    missing = stdout.split("\n")[:-1] if stdout else []
    if missing:
        fail(
            host,
            "the host lacks the farm's mounts "
            + ", ".join(f"'{mount}'" for mount in missing),
        )
    report(host, "mounts", ", ".join(mounts) or "none")


def make_secret(host: Host, farm_token: str) -> bool:
    """Makes the podman secret of the farm token, unless it holds it.

    The token goes on stdin. If the agent runs, it stops first, since podman
    keeps a secret that a container uses.

    Returns:
        Whether the secret changed.
    """
    digest = hashlib.sha256(farm_token.encode("utf-8")).hexdigest()
    stdout = run_step(
        host,
        "farm token",
        f"""token=$(cat)
have=$(podman secret inspect --format \
'{{{{index .Spec.Labels "{DIGEST_LABEL}"}}}}' {SECRET} 2>/dev/null || true)
if [ "$have" = {digest} ]; then echo unchanged; exit 0; fi
systemctl --user stop {SERVICE} 2>/dev/null || true
podman secret rm {SECRET} >/dev/null 2>&1 || true
printf '%s' "$token" | podman secret create \
--label {DIGEST_LABEL}={digest} {SECRET} - >/dev/null
echo changed
""",
        stdin=farm_token,
    )
    changed = outcome(stdout)
    report(
        host,
        "farm token",
        f"the secret {SECRET} {"made" if changed else "unchanged"}",
    )
    return changed


def enable_socket(host: Host) -> None:
    """Enables and starts podman's service, unless it runs."""
    stdout = run_step(
        host,
        "podman.socket",
        """if systemctl --user is-enabled --quiet podman.socket \
&& systemctl --user is-active --quiet podman.socket; then
  echo unchanged
else
  systemctl --user enable --now podman.socket >/dev/null 2>&1
  echo changed
fi
""",
    )
    report(host, "podman.socket", "enabled" if outcome(stdout) else "unchanged")


def enable_lingering(host: Host, user: str) -> None:
    """Has the user linger, unless it does.

    Raises:
        CommandError: The user may not linger. The message gives the
            command that an administrator runs.
    """
    stdout = run_step(
        host,
        "lingering",
        """user=$(id -un)
if [ "$(loginctl show-user "$user" --property=Linger --value \
2>/dev/null || true)" = yes ]; then
  echo unchanged
elif loginctl enable-linger "$user" >/dev/null 2>&1; then
  echo changed
else
  echo refused
fi
""",
    )
    if stdout.split()[-1:] == ["refused"]:
        fail(
            host,
            f"{user} may not linger, so the agent would not start at boot:"
            f" run 'sudo loginctl enable-linger {user}' on the host, and"
            " penumbra host add again",
        )
    report(host, "lingering", "enabled" if outcome(stdout) else "unchanged")


def tag_image(host: Host, image: str) -> bool:
    """Pulls the agent's image, and names it with the local tag.

    Returns:
        Whether the tag moved.
    """
    stdout = run_step(
        host,
        "image",
        f"""image={shlex.quote(image)}
podman image exists "$image" || podman pull -q "$image" >/dev/null
want=$(podman image inspect --format '{{{{.Id}}}}' "$image")
have=$(podman image inspect --format '{{{{.Id}}}}' {AGENT_TAG} \
2>/dev/null || true)
if [ "$want" = "$have" ]; then echo unchanged; exit 0; fi
podman tag "$image" {AGENT_TAG}
echo changed
""",
    )
    changed = outcome(stdout)
    report(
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
        f"HostName={escape(name)}",
        "User=0",
        "Group=0",
        "Volume=%t/podman/podman.sock:/run/podman/podman.sock",
        *(f"Volume={escape(mount)}:{escape(mount)}" for mount in mounts),
        *(["AddDevice=nvidia.com/gpu=all"] if gpus else []),
        f"Secret={SECRET},type=env,target=PENUMBRA_TOKEN",
        f"PodmanArgs=--stop-timeout={stop}",
        f"Exec=agent --engine={escape(url)} --podman={SOCKET}"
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


def escape(value: str) -> str:
    """Returns a value as a unit holds it: ``%`` starts a specifier there."""
    return value.replace("%", "%%")


def write_unit(host: Host, text: str, gpus: bool) -> bool:
    """Writes the unit, unless the host has it already.

    The text goes on stdin, into a file of another name, which then takes the
    unit's place. So the unit is never half written.

    Returns:
        Whether the unit changed.
    """
    stdout = run_step(
        host,
        "unit",
        f"""file="$HOME/{UNIT_FILE}"
mkdir -p "$(dirname "$file")"
new=$(mktemp "$(dirname "$file")/.penumbra-agent.XXXXXX")
cat >"$new"
if cmp -s "$new" "$file"; then rm -f "$new"; echo unchanged; exit 0; fi
mv "$new" "$file"
echo changed
""",
        stdin=text,
    )
    changed = outcome(stdout)
    kind = "with the GPUs" if gpus else "without GPUs"
    report(
        host,
        "unit",
        f"~/{UNIT_FILE} {"written" if changed else "unchanged"}, {kind}",
    )
    return changed


def start(host: Host, reload: bool, restart: bool) -> None:
    """Starts the agent, or starts it again if something changed.

    Args:
        host: The host.
        reload: Whether systemd reads the units again first.
        restart: Whether the agent starts again even if it runs.
    """
    stdout = run_step(
        host,
        "agent",
        f"""{"systemctl --user daemon-reload" if reload else ":"}
if {"false" if restart else "true"} \
&& systemctl --user is-active --quiet {SERVICE}; then
  echo unchanged
else
  systemctl --user restart {SERVICE}
  echo changed
fi
""",
    )
    report(host, "agent", "started" if outcome(stdout) else "runs, unchanged")


def wait_for_host(
    host: Host,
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
            report(host, "engine", f"{name} is in the farm")
            return
        if clock() >= deadline:
            break
        sleep(POLL)
    log = run_step(
        host,
        "log",
        f"journalctl --user --unit={SERVICE} --lines={LOG_LINES}"
        " --no-pager 2>&1 || true\n",
    )
    fail(
        host,
        f"the engine does not list {name} after {WAIT:g} s. The agent's"
        f" log:\n{log.rstrip()}",
    )


def hosts(engine: client_module.Client) -> list[models.HostView]:
    """Returns the hosts, or none while the engine cannot be reached."""
    try:
        return engine.hosts()
    except client_module.ClientError:
        return []
