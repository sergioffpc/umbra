# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra host add``, which installs the agent on a host.

The engine is the API of a farm in the test's process. The host is a fake
shell, which takes the place of ``ssh``. It knows each step by its name, and
does to a fake host what the step's script would do: it holds the host's
secret, units, image and services. In a dry run, it changes none of them, and
says what would change. Its agent joins the farm as it starts. So
the tests run no SSH and no podman. They do not show that a real host runs the
scripts the same way.
"""

import contextlib
import dataclasses
import hashlib
import io
import itertools
import unittest

from fastapi import testclient

import penumbra
from penumbra import cli
from penumbra import client as client_module
from penumbra import token
from penumbra.commands import common
from penumbra.commands import host_add
from penumbra.commands import quadlet
from penumbra.engine import api
from tests.engine import fixtures

TOKEN = "s3cret"
URL = "http://engine.example:8740"


@dataclasses.dataclass
class FakeHost:
    """What a host has, as the steps see it."""

    podman: str | None = "5.4.2"
    rootless: bool = True
    cdi: bool = False
    directories: set[str] = dataclasses.field(
        default_factory=lambda: {"/mnt/renders", "/mnt/shots"}
    )
    secret_digest: str | None = None
    socket: bool = False
    linger: bool = False
    may_linger: bool = True
    tagged: str | None = None
    unit: str | None = None
    active: bool = False
    # Whether the agent joins the farm as it starts.
    joins: bool = True
    # How many times systemd started the agent.
    starts: int = 0
    # The host's name, as uname -n prints it.
    name: str = "render07"


class FakeShell(quadlet.Shell):
    """A host's shell, which does to a FakeHost what each step's script does.

    It records each step's name, script and stdin. ``stop`` is called when
    systemd stops a running agent, before it starts again.
    """

    def __init__(self, host: FakeHost, farm_introduce, stop=lambda: None):
        self.host = host
        self.introduce = farm_introduce
        self.stop = stop
        self.ran: list[tuple[str, str, str]] = []
        self.dry = False

    def run(self, step, script, stdin=""):
        self.ran.append((step, script, stdin))
        self.dry = "\ndry=1\n" in script
        stdout = getattr(self, "_" + step.replace(" ", "_").replace(".", "_"))(
            script, stdin
        )
        return quadlet.Ran(0, stdout, "")

    def _podman(self, script, stdin):
        del script, stdin  # Unused: the facts are the host's.
        if self.host.podman is None:
            return "missing\n"
        rootless = "true" if self.host.rootless else "false"
        cdi = "gpus" if self.host.cdi else "cpus"
        return f"{rootless} {self.host.podman}\nfarm\n{self.host.name}\n{cdi}\n"

    def _mounts(self, script, stdin):
        del stdin  # Unused: the step reads nothing.
        mounts = script.split("for mount in ")[1].split("; do")[0].split()
        return "".join(
            f"{mount}\n"
            for mount in mounts
            if mount not in self.host.directories
        )

    def _farm_token(self, script, stdin):
        digest = hashlib.sha256(stdin.encode()).hexdigest()
        assert digest in script
        if self.host.secret_digest == digest:
            return "unchanged\n"
        if self.dry:
            return "changed\n"
        self.host.secret_digest = digest
        if self.host.active:
            self.stop()
        self.host.active = False
        return "changed\n"

    def _podman_socket(self, script, stdin):
        del script, stdin  # Unused: the step has no arguments.
        if self.host.socket:
            return "unchanged\n"
        if self.dry:
            return "changed\n"
        self.host.socket = True
        return "changed\n"

    def _lingering(self, script, stdin):
        del script, stdin  # Unused: the step has no arguments.
        if self.host.linger:
            return "unchanged\n"
        if self.dry:
            return "changed\n"
        if not self.host.may_linger:
            return "refused\n"
        self.host.linger = True
        return "changed\n"

    def _image(self, script, stdin):
        del stdin  # Unused: the step reads nothing.
        image = penumbra.image()
        assert image in script
        if self.host.tagged == image:
            return "unchanged\n"
        if self.dry:
            return "changed\n"
        self.host.tagged = image
        return "changed\n"

    def _unit(self, script, stdin):
        del script  # Unused: the unit is on stdin.
        if self.host.unit == stdin:
            return "unchanged\n"
        before = self.host.unit or ""
        if not self.dry:
            self.host.unit = stdin
        return before + "\nchanged\n"

    def _agent(self, script, stdin):
        del stdin  # Unused: the step reads nothing.
        if "if true" in script and self.host.active:
            return "unchanged\n"
        if self.dry:
            return "changed\n"
        if self.host.active:
            self.stop()
        self.host.active = True
        self.host.starts += 1
        if self.host.joins:
            self.introduce()
        return "changed\n"

    def _log(self, script, stdin):
        del script, stdin  # Unused: the log is the agent's.
        return "penumbra agent: cannot reach the engine\n"


class HostAddTestCase(fixtures.FarmTestCase):
    """A test with an engine's API, a client of it, and a fake host."""

    def setUp(self):
        super().setUp()
        http = testclient.TestClient(
            api.create_app(self.farm, TOKEN), headers=token.header(TOKEN)
        )
        self.client = client_module.Client(http)
        self.host = FakeHost()
        self.shell = FakeShell(self.host, lambda: self.introduce("render07"))
        self.lines: list[str] = []
        self.ticks = itertools.count(step=host_add.POLL)

    def add(self) -> None:
        """Runs ``penumbra host add farm@render07`` on the fake host."""
        host_add.install(
            quadlet.Host(self.shell, "farm@render07", self.lines.append),
            self.client,
            URL,
            TOKEN,
            clock=lambda: next(self.ticks),
            sleep=lambda seconds: None,
        )

    def steps(self) -> list[str]:
        """Returns the names of the steps that ran, in their order."""
        return [step for step, _, _ in self.shell.ran]

    def refused(self) -> str:
        """Runs the command, and returns the message that ends it."""
        with self.assertRaises(common.CommandError) as failed:
            self.add()
        return failed.exception.message


class StepsTest(HostAddTestCase):
    """The steps on a host, in their order."""

    def test_the_steps_run_in_order_and_the_host_joins(self):
        """The steps run in the module's order, one line each.

        The host joins the farm, and the last line says so.
        """
        self.add()
        self.assertEqual(
            self.steps(),
            [
                "podman",
                "mounts",
                "farm token",
                "podman.socket",
                "lingering",
                "image",
                "unit",
                "agent",
            ],
        )
        self.assertEqual(len(self.lines), 9)
        self.assertIn("render07 is in the farm", self.lines[-1])
        self.assertEqual([h.name for h in self.farm.hosts()], ["render07"])

    def test_the_destination_is_recorded_with_the_engine(self):
        """The engine keeps the destination under the host's name."""
        self.add()
        self.assertEqual(self.farm.hosts()[0].destination, "farm@render07")

    def test_the_token_goes_on_stdin_and_is_printed_nowhere(self):
        """The farm token reaches the host only on the stdin of its step.

        No script holds it, nor any line that the command prints.
        """
        self.add()
        for step, script, stdin in self.shell.ran:
            self.assertNotIn(TOKEN, script, step)
            if step != "farm token":
                self.assertNotIn(TOKEN, stdin, step)
        token_step = [r for r in self.shell.ran if r[0] == "farm token"]
        self.assertEqual(token_step[0][2], TOKEN)
        self.assertFalse([line for line in self.lines if TOKEN in line])

    def test_a_second_run_changes_nothing(self):
        """A second run on an installed host changes nothing.

        Every step that changes something says ``unchanged``, and the agent
        does not start again.
        """
        self.add()
        unit = self.host.unit
        self.lines.clear()
        self.add()
        self.assertEqual(self.host.starts, 1)
        self.assertEqual(self.host.unit, unit)
        for line in self.lines[2:-1]:
            self.assertIn("unchanged", line)

    def test_a_new_token_starts_the_agent_again(self):
        """A new farm token makes the secret again, and restarts the agent."""
        self.add()
        host_add.install(
            quadlet.Host(self.shell, "farm@render07", self.lines.append),
            self.client,
            URL,
            "an0ther",
            clock=lambda: next(self.ticks),
            sleep=lambda seconds: None,
        )
        self.assertEqual(self.host.starts, 2)

    def test_an_agent_that_does_not_join_fails_with_its_log(self):
        """An agent that the engine does not list fails after WAIT.

        The message holds the agent's log.
        """
        self.host.joins = False
        message = self.refused()
        self.assertIn("does not list render07", message)
        self.assertIn("cannot reach the engine", message)
        self.assertEqual(self.steps()[-1], "log")


class ChecksTest(HostAddTestCase):
    """The checks, which fail with what the host lacks."""

    def test_a_host_without_podman_fails(self):
        """A host without podman fails, and the command changes nothing."""
        self.host.podman = None
        self.assertIn("podman is not installed", self.refused())
        self.assertEqual(self.steps(), ["podman"])

    def test_a_podman_that_is_not_rootless_fails(self):
        """A podman that runs as root fails."""
        self.host.rootless = False
        self.assertIn("not rootless", self.refused())

    def test_an_old_podman_fails_with_the_oldest_it_takes(self):
        """podman 4.4 fails, and the message names 4.6."""
        self.host.podman = "4.4.1"
        message = self.refused()
        self.assertIn("4.4.1", message)
        self.assertIn("4.6", message)

    def test_a_missing_mount_fails_naming_it(self):
        """A host without a mount of the farm fails, and names it.

        No step after the check runs.
        """
        self.host.directories = {"/mnt/renders"}
        message = self.refused()
        self.assertIn("'/mnt/shots'", message)
        self.assertNotIn("'/mnt/renders'", message)
        self.assertEqual(self.steps(), ["podman", "mounts"])

    def test_a_user_who_may_not_linger_gets_the_command_to_run(self):
        """A user whom loginctl refuses lingering gets sudo's command."""
        self.host.may_linger = False
        self.assertIn("sudo loginctl enable-linger farm", self.refused())

    def test_an_engine_url_of_this_machine_is_refused(self):
        """An engine's URL of localhost is refused before any step."""
        with contextlib.redirect_stderr(io.StringIO()) as stderr:
            status = cli.main(
                [
                    "host",
                    "add",
                    "farm@render07",
                    "--engine",
                    "http://localhost",
                ],
                client=self.client,
                shell=self.shell,
                token=TOKEN,
            )
        self.assertEqual(status, 2)
        self.assertIn("--engine", stderr.getvalue())
        self.assertEqual(self.steps(), [])

    def test_ssh_that_cannot_reach_the_host_fails(self):
        """ssh's own failure, status 255, names the destination."""
        self.shell.run = lambda step, script, stdin="": quadlet.Ran(
            255, "", "ssh: Could not resolve hostname render07"
        )
        message = self.refused()
        self.assertIn("cannot reach farm@render07 over ssh", message)


class UnitTest(HostAddTestCase):
    """The Quadlet unit of the agent."""

    def test_a_host_without_gpus_gets_no_device(self):
        """A host without the CDI file gets a unit without the GPUs."""
        self.add()
        self.assertNotIn("AddDevice", self.host.unit)

    def test_a_host_with_the_cdi_file_gets_the_gpus(self):
        """A host with the CDI file gets the GPUs' device."""
        self.host.cdi = True
        self.add()
        self.assertIn("AddDevice=nvidia.com/gpu=all\n", self.host.unit)

    def test_the_text_of_the_unit(self):
        """The unit runs the local tag with the agent's options.

        It names the host, the socket, the mounts, the secret and the engine,
        follows the tag, and comes back after an exit and a reboot. Its stop
        gives the grace period and a margin.
        """
        text = host_add.unit(
            URL, "render07", ["/mnt/renders", "/mnt/shots"], 30, True
        )
        self.assertEqual(
            text,
            """# penumbra's agent, written by penumbra host add.
[Unit]
Description=penumbra's agent
StartLimitIntervalSec=0
Wants=network-online.target podman.socket
After=network-online.target podman.socket

[Container]
ContainerName=penumbra-agent
Image=localhost/penumbra-agent:current
Pull=never
Network=host
HostName=render07
User=0
Group=0
Volume=%t/podman/podman.sock:/run/podman/podman.sock
Volume=/mnt/renders:/mnt/renders
Volume=/mnt/shots:/mnt/shots
AddDevice=nvidia.com/gpu=all
Secret=penumbra-token,type=env,target=PENUMBRA_TOKEN
PodmanArgs=--stop-timeout=90
Exec=agent --engine=http://engine.example:8740\
 --podman=unix:///run/podman/podman.sock\
 --follow=localhost/penumbra-agent:current

[Service]
Restart=always
RestartSec=10
TimeoutStopSec=120

[Install]
WantedBy=default.target
""",
        )

    def test_a_percent_sign_is_escaped(self):
        """A ``%`` of a mount is doubled, since it starts a specifier."""
        text = host_add.unit(URL, "render07", ["/mnt/100%"], 30, False)
        self.assertIn("Volume=/mnt/100%%:/mnt/100%%\n", text)


class VersionTest(unittest.TestCase):
    """How the command reads podman's version."""

    def test_versions_compare_by_their_numbers(self):
        """4.10 is later than 4.6, and a release candidate counts as such."""
        self.assertGreater(quadlet.version_tuple("4.10.0"), (4, 6))
        self.assertEqual(quadlet.version_tuple("5.0.0-rc1"), (5, 0, 0))


if __name__ == "__main__":
    unittest.main()
