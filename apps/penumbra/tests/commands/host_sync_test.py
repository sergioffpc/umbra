# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra host sync``, which brings every host to the engine's
configuration.

The engine is the API of a farm in the test's process, and each host is a fake
shell of the tests of ``penumbra host add`` (tests.commands.host_add_test),
reached by its destination. ``penumbra host add`` first installs each host, as
an administrator does, and so records its destination. The tests then change
the engine's configuration, and run the command.
"""

import contextlib
import dataclasses
import io
import itertools
import threading
import time

from fastapi import testclient

from penumbra import cli
from penumbra import client as client_module
from penumbra import models
from penumbra import token
from penumbra.commands import host_add
from penumbra.commands import host_sync
from penumbra.commands import quadlet
from penumbra.engine import api
from penumbra.engine import farm as farm_module
from penumbra.engine import output
from tests.commands import host_add_test
from tests.engine import fixtures

TOKEN = host_add_test.TOKEN
URL = host_add_test.URL
# A mount that the farm gains.
TEXTURES = "/mnt/textures"


class Unreachable(quadlet.Shell):
    """The shell of a host that ssh cannot reach."""

    def run(self, step, script, stdin=""):
        del step, script, stdin  # Unused: ssh fails before the host.
        return quadlet.Ran(255, "", "ssh: connect to host: No route to host")


class Counted(quadlet.Shell):
    """A shell that counts the hosts that run a step at the same time."""

    def __init__(self, shell: quadlet.Shell, counter: "Counter"):
        self.shell = shell
        self.counter = counter

    def run(self, step, script, stdin=""):
        with self.counter:
            return self.shell.run(step, script, stdin)


class Counter:
    """How many shells run at once, and the most that ever did."""

    def __init__(self):
        self.lock = threading.Lock()
        self.now = 0
        self.most = 0

    def __enter__(self):
        with self.lock:
            self.now += 1
            self.most = max(self.most, self.now)
        # Long enough that another host's step starts meanwhile, if it may.
        time.sleep(0.01)

    def __exit__(self, *details):
        with self.lock:
            self.now -= 1


@dataclasses.dataclass
class Machine:
    """A fake host, and its shell."""

    host: host_add_test.FakeHost
    shell: host_add_test.FakeShell


class HostSyncTestCase(fixtures.FarmTestCase):
    """A test with an engine's API, a client of it, and fake hosts."""

    def setUp(self):
        super().setUp()
        self.client = self.connect()
        self.machines: dict[str, Machine] = {}
        self.shells: dict[str, quadlet.Shell] = {}
        self.lines: list[str] = []
        self.ticks = itertools.count(step=host_add.POLL)

    def connect(self) -> client_module.Client:
        """Returns a client of the API of the test's farm."""
        http = testclient.TestClient(
            api.create_app(self.farm, TOKEN), headers=token.header(TOKEN)
        )
        return client_module.Client(http)

    def machine(self, name: str) -> Machine:
        """Makes a fake host of a name, reached at farm@<name>."""
        host = host_add_test.FakeHost(name=name)
        host.directories.add(TEXTURES)
        shell = host_add_test.FakeShell(
            host, lambda: self.introduce(name, gpus=0)
        )
        self.machines[name] = Machine(host, shell)
        self.shells[f"farm@{name}"] = shell
        return self.machines[name]

    def add(self, name: str) -> Machine:
        """Runs ``penumbra host add farm@<name>`` on a new fake host."""
        machine = self.machine(name)
        host_add.install(
            quadlet.Host(machine.shell, f"farm@{name}", lambda line: None),
            self.client,
            URL,
            TOKEN,
            clock=lambda: next(self.ticks),
            sleep=lambda seconds: None,
        )
        return machine

    def add_a_mount(self) -> None:
        """Restarts the engine with a mount more in its configuration."""
        self.configuration = self.configuration.model_copy(
            update={"mounts": (*self.configuration.mounts, TEXTURES)}
        )
        self.farm = farm_module.Farm(
            self.database,
            self.configuration,
            output.Output(self.directory / "output"),
            self.clock,
        )
        self.client = self.connect()

    def sync(self, **options) -> int:
        """Runs ``penumbra host sync``, and returns its exit status."""
        return host_sync.sync(
            self.client,
            URL,
            TOKEN,
            lambda destination: self.shells[destination],
            say=self.lines.append,
            clock=lambda: next(self.ticks),
            sleep=lambda seconds: None,
            **options,
        )


class SyncTest(HostSyncTestCase):
    """What the command does to each host, and the line it prints."""

    def test_a_host_that_is_the_same_changes_nothing(self):
        """A host that has the engine's configuration is the same.

        Its agent does not start again.
        """
        machine = self.add("render07")
        self.assertEqual(self.sync(), 0)
        self.assertEqual(self.lines, ["render07: same"])
        self.assertEqual(machine.host.starts, 1)

    def test_a_host_with_a_new_mount_is_recreated(self):
        """A mount more in the engine's configuration rewrites the unit.

        The line names the unit's new line, and the agent starts again.
        """
        machine = self.add("render07")
        self.add_a_mount()
        self.assertEqual(self.sync(), 0)
        self.assertEqual(
            self.lines,
            [
                "render07: changed: unit"
                " (+Volume=/mnt/textures:/mnt/textures), agent"
            ],
        )
        self.assertEqual(machine.host.starts, 2)
        self.assertIn("Volume=/mnt/textures:/mnt/textures\n", machine.host.unit)

    def test_a_host_without_a_destination_is_skipped(self):
        """A host whose agent was started by hand is left as it is.

        Its line says to run ``penumbra host add`` once, and the command
        exits with 1.
        """
        self.introduce("render09")
        self.assertEqual(self.sync(), 1)
        self.assertEqual(
            self.lines,
            [
                "render09: skipped: its agent was started by hand: run"
                " 'penumbra host add <destination>' once"
            ],
        )

    def test_an_unreachable_host_does_not_stop_the_others(self):
        """A host that ssh cannot reach fails, and the next one is synced."""
        self.add("render01")
        self.shells["farm@render01"] = Unreachable()
        machine = self.add("render02")
        self.add_a_mount()
        self.assertEqual(self.sync(), 1)
        self.assertEqual(len(self.lines), 2)
        self.assertEqual(
            self.lines[0],
            "render01: failed: cannot reach farm@render01 over ssh:"
            " ssh: connect to host: No route to host",
        )
        self.assertTrue(self.lines[1].startswith("render02: changed: unit"))
        self.assertEqual(machine.host.starts, 2)

    def test_a_dry_run_changes_nothing(self):
        """A dry run says what would change, and changes nothing."""
        machine = self.add("render07")
        unit = machine.host.unit
        self.add_a_mount()
        self.assertEqual(self.sync(run=quadlet.Run.DRY), 0)
        self.assertEqual(
            self.lines,
            [
                "render07: would change: unit"
                " (+Volume=/mnt/textures:/mnt/textures), agent"
            ],
        )
        self.assertEqual(machine.host.unit, unit)
        self.assertEqual(machine.host.starts, 1)

    def test_only_the_hosts_named_are_synced(self):
        """``--host`` syncs the hosts it names, and an unknown one fails."""
        self.add("render01")
        other = self.add("render02")
        self.add_a_mount()
        self.assertEqual(self.sync(names=["render01", "render99"]), 1)
        self.assertEqual(
            sorted(self.lines),
            [
                "render01: changed: unit"
                " (+Volume=/mnt/textures:/mnt/textures), agent",
                "render99: skipped: the engine lists no such host",
            ],
        )
        self.assertEqual(other.host.starts, 1)

    def test_a_unit_without_a_last_newline_is_written_again(self):
        """A unit edited by hand, without a newline at its end, differs.

        The unit is written again, and the agent starts again.
        """
        machine = self.add("render07")
        machine.host.unit = machine.host.unit.rstrip("\n")
        self.assertEqual(self.sync(), 0)
        self.assertEqual(self.lines, ["render07: changed: unit, agent"])
        self.assertTrue(machine.host.unit.endswith("\n"))
        self.assertEqual(machine.host.starts, 2)

    def test_a_host_of_another_name_fails(self):
        """A destination that now reaches a host of another name fails.

        The host is left as it is.
        """
        machine = self.add("render07")
        machine.host.name = "render08"
        self.add_a_mount()
        self.assertEqual(self.sync(), 1)
        self.assertEqual(
            self.lines,
            [
                "render07: failed: the host is named render08, and the engine"
                " knows farm@render07 as render07"
            ],
        )
        self.assertEqual(machine.host.starts, 1)

    def test_a_missing_mount_fails_the_host(self):
        """A host that lacks the new mount fails, and names it."""
        machine = self.add("render07")
        machine.host.directories.discard(TEXTURES)
        self.add_a_mount()
        self.assertEqual(self.sync(), 1)
        self.assertEqual(
            self.lines,
            [
                "render07: failed: the host lacks the farm's mounts"
                " '/mnt/textures'"
            ],
        )


class ParallelTest(HostSyncTestCase):
    """How many hosts the command syncs at once."""

    def setUp(self):
        super().setUp()
        self.counter = Counter()
        for name in ("render01", "render02", "render03", "render04"):
            self.add(name)
            self.shells[f"farm@{name}"] = Counted(
                self.shells[f"farm@{name}"], self.counter
            )
        self.add_a_mount()

    def test_hosts_are_synced_one_at_a_time(self):
        """By default, one host at a time is synced."""
        self.assertEqual(self.sync(), 0)
        self.assertEqual(len(self.lines), 4)
        self.assertEqual(self.counter.most, 1)

    def test_parallel_keeps_to_n(self):
        """With ``parallel`` 2, two hosts at most are synced at once."""
        self.assertEqual(self.sync(parallel=2), 0)
        self.assertEqual(len(self.lines), 4)
        self.assertEqual(self.counter.most, 2)


class RecreateTest(HostSyncTestCase):
    """The agent that starts again, and the task that it ran."""

    def test_the_task_goes_back_to_the_queue(self):
        """An agent recreated with its task stops it with the grace period.

        systemd stops the agent as its unit says: the agent's container has
        the grace period and a margin. The agent reports its task with 75, as
        umbra exits after its checkpoint, and says goodbye. The task is queued
        again, first of its job, for another host.
        """
        machine = self.add("render07")
        job = self.farm.submit(fixtures.job(frames=(1,))).id
        assignment = self.take("render07")

        def stop() -> None:
            self.report(assignment, 75, host="render07")
            self.farm.goodbye("render07")

        machine.shell.stop = stop
        self.add_a_mount()
        self.assertEqual(self.sync(), 0)
        self.assertIn("PodmanArgs=--stop-timeout=90\n", machine.host.unit)
        self.assertEqual(self.state(job, "1-1"), models.TaskState.QUEUED)
        self.assertEqual(machine.host.starts, 2)


class CommandLineTest(HostSyncTestCase):
    """``penumbra host sync`` on the command line."""

    def run_command(self, *arguments: str) -> tuple[int, str, str]:
        """Runs penumbra's command line, and returns its status and output."""
        with (
            contextlib.redirect_stdout(io.StringIO()) as stdout,
            contextlib.redirect_stderr(io.StringIO()) as stderr,
        ):
            status = cli.main(
                ["host", "sync", "--engine", URL, *arguments],
                client=self.client,
                shells=lambda destination: self.shells[destination],
                token=TOKEN,
                clock=lambda: next(self.ticks),
                sleep=lambda seconds: None,
            )
        return status, stdout.getvalue(), stderr.getvalue()

    def test_the_options_reach_the_command(self):
        """``--dry-run`` and ``--host`` reach the sync."""
        self.add("render01")
        self.add("render02")
        self.add_a_mount()
        status, stdout, _ = self.run_command(
            "--dry-run", "--host", "render02", "--parallel", "2"
        )
        self.assertEqual(status, 0)
        self.assertEqual(
            stdout,
            "render02: would change: unit"
            " (+Volume=/mnt/textures:/mnt/textures), agent\n",
        )

    def test_parallel_of_zero_is_a_usage_error(self):
        """``--parallel`` takes 1 or more."""
        with self.assertRaises(SystemExit) as exited:
            self.run_command("--parallel", "0")
        self.assertEqual(exited.exception.code, 2)

    def test_a_name_after_sync_is_a_usage_error(self):
        """A host's name goes after ``--host``, not after ``sync``."""
        status, _, stderr = self.run_command("render01")
        self.assertEqual(status, 2)
        self.assertIn("--host", stderr)

    def test_sync_options_belong_to_sync(self):
        """``--dry-run`` is refused with another action."""
        with contextlib.redirect_stderr(io.StringIO()) as stderr:
            status = cli.main(
                ["host", "disable", "render01", "--dry-run"],
                client=self.client,
            )
        self.assertEqual(status, 2)
        self.assertIn("host sync", stderr.getvalue())
