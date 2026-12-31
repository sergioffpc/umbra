# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What ``penumbra host add`` and ``penumbra setup`` share: they run shell
scripts on a machine, and install a container as a service of systemd.

The problem. The agent of a host and the engine run as containers of the
farm's user. Each has to start at boot and again after it ends, and each
needs secrets that no command line shows. podman alone does not start a
container at boot.

The solution. Quadlet is the part of podman that turns a unit file, such as
``~/.config/containers/systemd/penumbra-agent.container``, into a service of
systemd, which runs the container. systemd starts the services of a user at
boot only if the user lingers. Without it, the container would run only while
someone of that user is logged in.

The steps. Each step is one shell script, which prints ``changed`` or
``unchanged`` last, and the command prints one line for it. ``host add`` runs
the scripts on a host, over ``ssh`` (penumbra.commands.host_add), and
``setup`` on its own machine (penumbra.commands.setup), through a Shell. The
tests give a fake one, which knows each step by its name.

A dry run, which ``penumbra host sync`` makes with ``--dry-run``, runs only
the part of each step that looks. Where the step would change the machine,
its script stops there and prints ``changed``.
"""

from collections.abc import Callable
import dataclasses
import enum
import hashlib
import subprocess

from penumbra.commands import common

# The oldest podman whose Quadlet reads every key of penumbra's units.
OLDEST_PODMAN = (4, 6)
# The directory of the user's Quadlet units, under the home directory.
UNIT_DIRECTORY = ".config/containers/systemd"
# The label of a podman secret that holds the digest of its value
# (secret_digest).
DIGEST_LABEL = "penumbra.digest"
# The cost of the digest of a secret: scrypt's work factor, its block size and
# its parallelism. They make one digest take about 16 MiB and tens of
# milliseconds, so that a guess of a value costs as much.
SCRYPT_COST = 2**14
SCRYPT_BLOCK_SIZE = 8
SCRYPT_PARALLELISM = 1
# How many lines of a service's log a failed start shows.
LOG_LINES = 30

# The start of every script: it stops at the first command that fails, and
# finds the user's systemd as a login does. ``dry`` is 1 in a dry run.
PREAMBLE = """set -eu
export XDG_RUNTIME_DIR="${{XDG_RUNTIME_DIR:-/run/user/$(id -u)}}"
dry={dry}
"""
# The line of a step's script that ends a dry run where the step would
# change the machine.
WOULD = '[ "$dry" = 0 ] || { echo changed; exit 0; }'


@dataclasses.dataclass(frozen=True)
class Ran:
    """How a script ran on the machine."""

    status: int
    stdout: str
    stderr: str


class Shell:
    """Runs shell scripts on a machine. The tests give a fake one."""

    def run(self, step: str, script: str, stdin: str = "") -> Ran:
        """Runs a script, and returns how it ran.

        Args:
            step: The name of the step, which the command's module lists.
            script: The script, for ``sh``.
            stdin: What the script reads on its stdin.
        """
        raise NotImplementedError


class Local(Shell):
    """Runs shell scripts on this machine, with the system's ``sh``."""

    def run(self, step: str, script: str, stdin: str = "") -> Ran:
        del step  # Unused: sh runs every step alike.
        try:
            ran = subprocess.run(
                ["sh", "-c", script],
                input=stdin,
                capture_output=True,
                text=True,
                check=False,
            )
        except OSError as error:
            raise common.CommandError(
                common.EXIT_FAILURE, f"cannot run sh: {error.strerror}"
            ) from error
        return Ran(ran.returncode, ran.stdout, ran.stderr)


class Run(enum.Enum):
    """Whether the steps change the machine, or only say what they would."""

    APPLY = "apply"
    DRY = "dry"


@dataclasses.dataclass(frozen=True)
class Host:
    """A machine that a command installs, and how it reaches it.

    The destination starts each line that the command prints, and each of
    its messages.
    """

    shell: Shell
    destination: str
    say: Callable[[str], None] = print
    run: Run = Run.APPLY
    # The name by which the engine knows the machine, if it does.
    name: str | None = None


def run_step(host: Host, step: str, body: str, stdin: str = "") -> str:
    """Runs a step's script on the machine, and returns its stdout.

    Raises:
        CommandError: The script failed. The message gives its stderr.
    """
    dry = 1 if host.run == Run.DRY else 0
    ran = host.shell.run(step, PREAMBLE.format(dry=dry) + body, stdin)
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
    """Returns whether a step's script changed the machine.

    A script prints ``changed`` or ``unchanged`` last.
    """
    return stdout.split()[-1:] == ["changed"]


def fail(host: Host, message: str) -> None:
    """Ends the command with a message about the machine.

    Raises:
        CommandError: Always.
    """
    raise common.CommandError(
        common.EXIT_FAILURE, f"{host.destination}: {message}"
    )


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


def secret_digest(secret: str, value: str) -> str:
    """Returns the digest of a secret's value, as its label holds it.

    The digest is a number computed from the value, from which the value
    cannot be found again. A plain hash such as SHA-256 is fast, so someone who
    reads the label could try billions of guesses of a password a second until
    one gives the same number. scrypt is slow and needs memory on purpose,
    which makes each guess cost as much as one digest. The name of the secret
    is its salt: the same value gives another digest in another secret, so a
    table of guesses made for one secret serves no other. The same value in
    the same secret always gives the same digest, which is what lets a second
    run compare them.

    Args:
        secret: The name of the secret.
        value: What the secret holds.

    Returns:
        The digest, in hexadecimal.
    """
    return hashlib.scrypt(
        value.encode("utf-8"),
        salt=f"penumbra secret {secret}".encode("utf-8"),
        n=SCRYPT_COST,
        r=SCRYPT_BLOCK_SIZE,
        p=SCRYPT_PARALLELISM,
    ).hex()


def make_secret(
    host: Host, step: str, secret: str, value: str, service: str
) -> bool:
    """Makes a podman secret of a value, unless it holds that value.

    The value goes on stdin, never on a command line, which other users of a
    machine can read. The secret carries a label with the value's digest
    (secret_digest), from which the value cannot be found again. So a second
    run sees whether the secret holds the same value. If
    the service runs, it stops first, since podman keeps a secret that a
    container uses.

    Args:
        host: The machine.
        step: The name of the step.
        secret: The name of the secret.
        value: What the secret holds.
        service: The service whose container uses the secret.

    Returns:
        Whether the secret changed.
    """
    digest = secret_digest(secret, value)
    stdout = run_step(
        host,
        step,
        f"""have=$(podman secret inspect --format \
'{{{{index .Spec.Labels "{DIGEST_LABEL}"}}}}' {secret} 2>/dev/null || true)
if [ "$have" = {digest} ]; then echo unchanged; exit 0; fi
{WOULD}
systemctl --user stop {service} 2>/dev/null || true
podman secret rm {secret} >/dev/null 2>&1 || true
podman secret create --label {DIGEST_LABEL}={digest} {secret} - >/dev/null
echo changed
""",
        stdin=value,
    )
    changed = outcome(stdout)
    report(
        host, step, f"the secret {secret} {"made" if changed else "unchanged"}"
    )
    return changed


def enable_lingering(host: Host, user: str, again: str) -> bool:
    """Has the user linger, unless it does.

    Args:
        host: The machine.
        user: The user, whom the message names.
        again: The command that the message says to run again.

    Returns:
        Whether the user lingers now, and did not before.

    Raises:
        CommandError: The user may not linger. The message gives the
            command that an administrator runs.
    """
    stdout = run_step(
        host,
        "lingering",
        f"""user=$(id -un)
if [ "$(loginctl show-user "$user" --property=Linger --value \
2>/dev/null || true)" = yes ]; then
  echo unchanged
  exit 0
fi
{WOULD}
if loginctl enable-linger "$user" >/dev/null 2>&1; then
  echo changed
else
  echo refused
fi
""",
    )
    if stdout.split()[-1:] == ["refused"]:
        fail(
            host,
            f"{user} may not linger, so the service would not start at boot:"
            f" run 'sudo loginctl enable-linger {user}' on the machine, and"
            f" {again} again",
        )
    changed = outcome(stdout)
    report(host, "lingering", "enabled" if changed else "unchanged")
    return changed


def escape(value: str) -> str:
    """Returns a value as a unit holds it: ``%`` starts a specifier there."""
    return value.replace("%", "%%")


def write_unit(
    host: Host, name: str, text: str, detail: str = ""
) -> list[str] | None:
    """Writes a Quadlet unit, unless the machine has it already.

    The text goes on stdin, into a file of another name, which then takes the
    unit's place. So the unit is never half written. When the unit differs,
    the script prints the machine's unit, an empty line and its last line, so
    that a unit without a newline at its end leaves the last line apart.

    Args:
        host: The machine.
        name: The unit's file, in UNIT_DIRECTORY, such as
            ``penumbra-agent.container``.
        text: The unit.
        detail: What the step's line adds, after a comma.

    Returns:
        None when the unit is the same. Otherwise how it changes: each line
        that the new unit adds, after ``+``, then each line of the machine's
        that it drops, after ``-``. A machine without a unit gives no line.
    """
    file = f"{UNIT_DIRECTORY}/{name}"
    stdout = run_step(
        host,
        "unit",
        f"""file="$HOME/{file}"
if [ "$dry" = 1 ]; then
  if cmp -s - "$file"; then echo unchanged; exit 0; fi
  cat "$file" 2>/dev/null || true
  echo
  echo changed
  exit 0
fi
mkdir -p "$(dirname "$file")"
new=$(mktemp "$(dirname "$file")/.{name}.XXXXXX")
cat >"$new"
if cmp -s "$new" "$file"; then rm -f "$new"; echo unchanged; exit 0; fi
cat "$file" 2>/dev/null || true
echo
mv "$new" "$file"
echo changed
""",
        stdin=text,
    )
    changed = outcome(stdout)
    report(
        host,
        "unit",
        f"~/{file} {"written" if changed else "unchanged"}"
        + (f", {detail}" if detail else ""),
    )
    if not changed:
        return None
    before = [line for line in stdout.split("\n")[:-2] if line]
    if not before:
        return []
    after = text.split("\n")
    return [f"+{line}" for line in after if line and line not in before] + [
        f"-{line}" for line in before if line and line not in after
    ]


def start(
    host: Host, step: str, service: str, reload: bool, restart: bool
) -> bool:
    """Starts a service, or starts it again if something changed.

    Args:
        host: The machine.
        step: The name of the step.
        service: The service, such as ``penumbra-agent.service``.
        reload: Whether systemd reads the units again first.
        restart: Whether the service starts again even if it runs.

    Returns:
        Whether the service started.
    """
    stdout = run_step(
        host,
        step,
        f"""if {"false" if restart else "true"} \
&& systemctl --user is-active --quiet {service}; then
  echo unchanged
  exit 0
fi
{WOULD}
{"systemctl --user daemon-reload" if reload else ":"}
systemctl --user restart {service}
echo changed
""",
    )
    started = outcome(stdout)
    report(host, step, "started" if started else "runs, unchanged")
    return started


def log(host: Host, service: str) -> str:
    """Returns a service's last LOG_LINES lines of log."""
    return run_step(
        host,
        "log",
        f"journalctl --user --unit={service} --lines={LOG_LINES}"
        " --no-pager 2>&1 || true\n",
    )
