# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of ``penumbra setup``, which sets up the farm's engine.

The machine is a fake shell. It knows each step by its name, and does to a
fake machine what the step's script would do: it holds the machine's
secrets, unit and service. The engine is a fake client, which answers once
the service runs. The terminal is a fake prompt, which gives scripted
answers. So the tests run no podman and no systemd. They do not show that a
real machine runs the scripts the same way.
"""

import contextlib
import dataclasses
import hashlib
import io
import itertools
import os
import pathlib
import re
import stat
import tempfile
import unittest
from unittest import mock

import penumbra
from penumbra import cli
from penumbra import client as client_module
from penumbra import config
from penumbra import models
from penumbra.commands import common
from penumbra.commands import quadlet
from penumbra.commands import setup
from penumbra.engine import database
from tests.engine import fixtures

ADDRESS = "http://engine.example:8740"
PASSWORD = "p@ss/w0rd"


@dataclasses.dataclass
class FakeMachine:
    """What the engine's machine has, as the steps see it."""

    podman: str | None = "5.4.2"
    # The SHA-256 of each podman secret's value, by its name.
    secrets: dict[str, str] = dataclasses.field(default_factory=dict)
    # The value of each secret, as the container would read it.
    values: dict[str, str] = dataclasses.field(default_factory=dict)
    linger: bool = False
    image: bool = False
    unit: str | None = None
    active: bool = False
    # Whether the engine answers once it runs.
    answers: bool = True
    # How many times systemd started the engine.
    starts: int = 0


class FakeShell(quadlet.Shell):
    """This machine's shell, which does to a FakeMachine what each step does.

    It records each step's name, script and stdin.
    """

    def __init__(self, machine: FakeMachine):
        self.machine = machine
        self.ran: list[tuple[str, str, str]] = []

    def run(self, step, script, stdin=""):
        self.ran.append((step, script, stdin))
        stdout = getattr(self, "_" + step.replace(" ", "_"))(script, stdin)
        return quadlet.Ran(0, stdout, "")

    def _podman(self, script, stdin):
        del script, stdin  # Unused: the version is the machine's.
        return "missing\n" if self.machine.podman is None else "5.4.2\n"

    def _secret(self, script, stdin):
        name = re.search(r"--label \S+ (\S+) -", script).group(1)
        digest = hashlib.sha256(stdin.encode()).hexdigest()
        assert digest in script
        if self.machine.secrets.get(name) == digest:
            return "unchanged\n"
        self.machine.secrets[name] = digest
        self.machine.values[name] = stdin
        self.machine.active = False
        return "changed\n"

    _farm_token = _secret
    _config = _secret

    def _lingering(self, script, stdin):
        del script, stdin  # Unused: the step has no arguments.
        if self.machine.linger:
            return "unchanged\n"
        self.machine.linger = True
        return "changed\n"

    def _image(self, script, stdin):
        del stdin  # Unused: the step reads nothing.
        assert penumbra.image() in script
        if self.machine.image:
            return "unchanged\n"
        self.machine.image = True
        return "changed\n"

    def _unit(self, script, stdin):
        assert setup.UNIT in script
        if self.machine.unit == stdin:
            return "unchanged\n"
        self.machine.unit = stdin
        return "changed\n"

    def _engine(self, script, stdin):
        del stdin  # Unused: the step reads nothing.
        if "if true" in script and self.machine.active:
            return "unchanged\n"
        self.machine.active = True
        self.machine.starts += 1
        return "changed\n"

    def _log(self, script, stdin):
        del script, stdin  # Unused: the log is the engine's.
        return "penumbra: cannot connect to the database\n"


class FakeEngine:
    """The engine's client, which answers while the machine's engine runs."""

    def __init__(self, machine: FakeMachine):
        self.machine = machine

    def farm(self) -> models.Farm:
        if not (self.machine.active and self.machine.answers):
            raise client_module.ClientError(None, "connection refused")
        return models.Farm(version=penumbra.__version__, image="", mounts=[])


class FakePrompt:
    """A terminal that gives scripted answers, and records the questions.

    An empty answer takes the default, as on a terminal.
    """

    def __init__(self, answers=(), passwords=(), terminal=True):
        self.answers = list(answers)
        self.passwords = list(passwords)
        self.terminal = terminal
        self.questions: list[str] = []

    def is_terminal(self):
        return self.terminal

    def ask(self, question, default):
        self.questions.append(question)
        if not self.answers:
            raise AssertionError(f"an unscripted question: {question}")
        return self.answers.pop(0) or default

    def ask_password(self, question):
        self.questions.append(question)
        return self.passwords.pop(0)


class SetupTestCase(unittest.TestCase):
    """A test with a directory of its own, a fake machine and an engine."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)
        self.renders = self.directory / "renders"
        self.shots = self.directory / "shots"
        self.renders.mkdir()
        self.shots.mkdir()
        self.mounts = f"{self.renders},{self.shots}"
        self.config = self.directory / "config" / "engine.toml"
        self.token_file = self.directory / "config" / "token"
        environment = mock.patch.dict(
            os.environ, {"PENUMBRA_TOKEN_FILE": str(self.token_file)}
        )
        environment.start()
        self.addCleanup(environment.stop)
        os.environ.pop(setup.PASSWORD_ENVIRONMENT, None)
        self.machine = FakeMachine()
        self.shell = FakeShell(self.machine)
        self.stdout = ""
        self.stderr = ""

    def setup(self, *arguments: str, prompt: FakePrompt | None = None) -> int:
        """Runs ``penumbra setup`` with arguments, and returns its status.

        Its output is in self.stdout and self.stderr.
        """
        ticks = itertools.count(step=setup.POLL)
        with (
            contextlib.redirect_stdout(io.StringIO()) as stdout,
            contextlib.redirect_stderr(io.StringIO()) as stderr,
        ):
            status = cli.main(
                ["setup", "--config", str(self.config), *arguments],
                shell=self.shell,
                prompt=prompt or FakePrompt(terminal=False),
                client=FakeEngine(self.machine),
                clock=lambda: next(ticks),
                sleep=lambda seconds: None,
            )
        self.stdout = stdout.getvalue()
        self.stderr = stderr.getvalue()
        return status

    def setup_yes(self, *arguments: str) -> int:
        """Runs ``penumbra setup --yes`` with the mounts and the address."""
        return self.setup(
            "--yes", "--mounts", self.mounts, "--address", ADDRESS, *arguments
        )

    def steps(self) -> list[str]:
        """Returns the names of the steps that ran, in their order."""
        return [step for step, _, _ in self.shell.ran]


class QuestionsTest(SetupTestCase):
    """The questions, and what their answers set up."""

    def test_scripted_answers_set_up_the_engine(self):
        """Answers on a terminal write engine.toml, the secrets and the unit.

        The engine starts and answers, and the last lines give the next
        steps with the engine's address.
        """
        prompt = FakePrompt([self.mounts, "", "", "", ADDRESS])
        self.assertEqual(self.setup(prompt=prompt), 0, self.stderr)
        self.assertEqual(len(prompt.questions), 5)
        written = config.load(self.config)
        self.assertEqual(written.mounts, (str(self.renders), str(self.shots)))
        self.assertEqual(written.image, setup.UMBRA_IMAGE)
        self.assertEqual(written.database, "")
        self.assertEqual(written.listen, "0.0.0.0:8740")
        token = self.token_file.read_text(encoding="utf-8").strip()
        self.assertEqual(len(token), 64)
        for path in (self.token_file, self.config):
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
        self.assertEqual(self.machine.values["penumbra-token"], token)
        self.assertEqual(
            self.machine.values["penumbra-config"],
            self.config.read_text(encoding="utf-8"),
        )
        self.assertEqual(
            self.steps(),
            [
                "podman",
                "farm token",
                "config",
                "lingering",
                "image",
                "unit",
                "engine",
            ],
        )
        self.assertEqual(self.machine.starts, 1)
        self.assertIn("engine: engine: answers", self.stdout)
        self.assertIn(
            f"penumbra host add <user>@<host> --engine={ADDRESS}", self.stdout
        )
        self.assertIn(f"export PENUMBRA_ENGINE={ADDRESS}", self.stdout)

    def test_a_refused_answer_is_asked_again(self):
        """A mount that this machine lacks is named, and asked again."""
        missing = str(self.directory / "missing")
        prompt = FakePrompt([missing, self.mounts, "", "", "", ADDRESS])
        self.assertEqual(self.setup(prompt=prompt), 0, self.stderr)
        self.assertIn(f"'{missing}'", self.stderr)
        self.assertEqual(prompt.questions[0], prompt.questions[1])

    def test_the_unit_runs_the_engine_with_its_secrets(self):
        """The unit runs penumbra's image on the machine's network.

        It holds the volume, both secrets, and comes back after an exit and
        a reboot.
        """
        self.assertEqual(self.setup_yes(), 0, self.stderr)
        self.assertEqual(
            self.machine.unit,
            f"""# penumbra's engine, written by penumbra setup.
[Unit]
Description=penumbra's engine
StartLimitIntervalSec=0
Wants=network-online.target
After=network-online.target

[Container]
ContainerName=penumbra-engine
Image={penumbra.image()}
Network=host
Volume=penumbra:/var/lib/penumbra
Secret=penumbra-token,type=env,target=PENUMBRA_TOKEN
Secret=penumbra-config,type=mount,target=/etc/penumbra/engine.toml
Exec=engine

[Service]
Restart=always
RestartSec=10

[Install]
WantedBy=default.target
""",
        )

    def test_a_token_that_exists_is_kept(self):
        """A farm token that exists is the one that the secret holds."""
        self.token_file.parent.mkdir()
        self.token_file.write_text("s3cret\n", encoding="utf-8")
        self.token_file.chmod(0o600)
        self.assertEqual(self.setup_yes(), 0, self.stderr)
        self.assertEqual(self.machine.values["penumbra-token"], "s3cret")
        self.assertNotIn("s3cret", self.stdout + self.stderr)

    def test_advanced_asks_the_times(self):
        """--advanced asks the times, and writes those that differ."""
        prompt = FakePrompt(
            [self.mounts, "", "", "", ADDRESS, "120", "", "", "", "", "", ""]
        )
        self.assertEqual(self.setup("--advanced", prompt=prompt), 0)
        self.assertEqual(config.load(self.config).grace, 120)
        self.assertEqual(len(prompt.questions), 12)


class RefusedTest(SetupTestCase):
    """A configuration that the engine would refuse changes nothing."""

    def test_an_invalid_configuration_is_refused_before_anything_starts(self):
        """Times that the engine refuses end the command at once.

        No step runs, and neither the token nor engine.toml is written.
        """
        self.assertEqual(self.setup_yes("--loss", "100"), 2)
        self.assertIn("loss", self.stderr)
        self.assertEqual(self.steps(), [])
        self.assertFalse(self.token_file.exists())
        self.assertFalse(self.config.exists())

    def test_a_missing_mount_is_refused_naming_it(self):
        """A mount that this machine lacks is refused, and named."""
        missing = str(self.directory / "missing")
        status = self.setup(
            "--yes",
            "--mounts",
            f"{self.renders},{missing}",
            "--address",
            ADDRESS,
        )
        self.assertEqual(status, 2)
        self.assertIn(f"'{missing}'", self.stderr)
        self.assertEqual(self.steps(), [])

    def test_a_farm_without_mounts_is_refused(self):
        """--yes without mounts is refused: a farm needs one."""
        self.assertEqual(self.setup("--yes", "--address", ADDRESS), 2)
        self.assertIn("needs a mount", self.stderr)

    def test_an_address_of_localhost_is_refused(self):
        """The engine's address is for the hosts, so localhost is refused."""
        status = self.setup(
            "--yes", "--mounts", self.mounts, "--address", "http://localhost"
        )
        self.assertEqual(status, 2)
        self.assertEqual(self.steps(), [])

    def test_an_engine_that_does_not_answer_fails_with_its_log(self):
        """An engine that does not answer within WAIT fails with its log."""
        self.machine.answers = False
        self.assertEqual(self.setup_yes(), 1)
        self.assertIn("does not answer", self.stderr)
        self.assertIn("cannot connect to the database", self.stderr)
        self.assertEqual(self.steps()[-1], "log")

    def test_a_machine_without_podman_fails(self):
        """A machine without podman fails at the step of podman."""
        self.machine.podman = None
        self.assertEqual(self.setup_yes(), 1)
        self.assertIn("podman is not installed", self.stderr)
        self.assertEqual(self.steps(), ["podman"])


class TerminalTest(SetupTestCase):
    """The command with options, and without a terminal."""

    def test_yes_with_options_runs_without_a_terminal(self):
        """--yes with options asks nothing, and needs no terminal."""
        prompt = FakePrompt(terminal=False)
        self.assertEqual(
            self.setup(
                "--yes",
                "--mounts",
                self.mounts,
                "--address",
                ADDRESS,
                "--listen",
                "10.0.0.5:9000",
                "--image",
                "umbra:test",
                prompt=prompt,
            ),
            0,
            self.stderr,
        )
        self.assertEqual(prompt.questions, [])
        written = config.load(self.config)
        self.assertEqual(written.listen, "10.0.0.5:9000")
        self.assertEqual(written.image, "umbra:test")

    def test_no_terminal_without_yes_is_a_usage_error(self):
        """Without a terminal and without --yes, nothing is asked or done."""
        self.assertEqual(self.setup("--mounts", self.mounts), 2)
        self.assertIn("--yes", self.stderr)
        self.assertEqual(self.steps(), [])


class SecondRunTest(SetupTestCase):
    """A second run, which changes only what is asked."""

    def test_a_second_run_with_no_change_restarts_nothing(self):
        """A second run starts nothing again, and writes nothing."""
        self.assertEqual(self.setup_yes(), 0, self.stderr)
        text = self.config.read_text(encoding="utf-8")
        self.assertEqual(self.setup("--yes"), 0, self.stderr)
        self.assertEqual(self.machine.starts, 1)
        self.assertEqual(self.config.read_text(encoding="utf-8"), text)
        self.assertIn("runs, unchanged", self.stdout)
        self.assertIn(f"--engine={ADDRESS}", self.stdout)

    def test_a_second_run_shows_the_configuration_and_asks_once(self):
        """On a terminal, a second run shows the configuration, and asks
        only whether to change it."""
        self.assertEqual(self.setup_yes(), 0, self.stderr)
        prompt = FakePrompt(["n"])
        self.assertEqual(self.setup(prompt=prompt), 0, self.stderr)
        self.assertEqual(len(prompt.questions), 1)
        self.assertIn(f"mounts: {self.renders}, {self.shots}", self.stdout)
        self.assertEqual(self.machine.starts, 1)

    def test_a_change_restarts_the_engine_and_warns_of_fencing(self):
        """A new image restarts the engine, and says what a long restart
        does to the agents."""
        self.assertEqual(self.setup_yes(), 0, self.stderr)
        self.assertEqual(self.setup("--yes", "--image", "umbra:new"), 0)
        self.assertEqual(self.machine.starts, 2)
        self.assertEqual(config.load(self.config).image, "umbra:new")
        self.assertIn("longer than fence (60 s)", self.stdout)


class DatabaseTest(SetupTestCase):
    """The check of the database, and its password."""

    def test_the_tests_database_passes_the_check(self):
        """The database of the tests passes, on SQLite, PostgreSQL or MariaDB.

        PENUMBRA_TEST_DATABASE chooses it (tests.engine.fixtures). An SQLite
        file in the engine's data passes without a server.
        """
        url = fixtures.database_url(self.directory)
        setup.check_database(url, str(self.directory))

    def test_a_server_that_does_not_answer_is_refused_without_its_password(
        self,
    ):
        """A PostgreSQL or MariaDB server that refuses fails, and the message
        names it without its password."""
        for scheme in ("postgresql+psycopg", "mariadb+pymysql"):
            with self.subTest(scheme):
                url = f"{scheme}://penumbra:s3cretpw@127.0.0.1:1/penumbra"
                with self.assertRaises(common.CommandError) as failed:
                    setup.check_database(url, "/var/lib/penumbra")
                self.assertIn("127.0.0.1", failed.exception.message)
                self.assertNotIn("s3cretpw", failed.exception.message)

    def test_a_server_that_does_not_answer_is_asked_again(self):
        """A database that refuses is named, and its question asked again,
        before any other question."""
        url = "postgresql+psycopg://penumbra:pw@127.0.0.1:1/penumbra"
        prompt = FakePrompt([self.mounts, "", url, "", "", ADDRESS])
        self.assertEqual(self.setup(prompt=prompt), 0, self.stderr)
        self.assertIn("cannot connect to the database", self.stderr)
        self.assertEqual(prompt.questions[2], prompt.questions[3])
        self.assertEqual(config.load(self.config).database, "")

    def test_an_sqlite_file_outside_the_volume_is_refused(self):
        """An SQLite file outside the engine's data would not outlive it."""
        with self.assertRaises(common.CommandError) as failed:
            setup.check_database(
                "sqlite:////tmp/penumbra.db", "/var/lib/penumbra"
            )
        self.assertIn("outside the engine's volume", failed.exception.message)
        setup.check_database(
            "sqlite:////var/lib/penumbra/farm.db", "/var/lib/penumbra"
        )

    def test_no_password_appears_in_the_output_or_a_script(self):
        """The password asked for reaches only engine.toml and its secret.

        It is written in the URL by its codes, and is in no line printed, no
        script and no stdin but that of the configuration's secret.
        """
        url = "postgresql+psycopg://penumbra@db.example/penumbra"
        prompt = FakePrompt([self.mounts, "", url, "", ADDRESS], [PASSWORD])
        with mock.patch.object(database, "check"):
            self.assertEqual(self.setup(prompt=prompt), 0, self.stderr)
            self.assertEqual(
                config.load(self.config).database,
                "postgresql+psycopg://penumbra:p%40ss%2Fw0rd@db.example"
                "/penumbra",
            )
            self.assertEqual(self.setup("--yes"), 0, self.stderr)
        self.assertEqual(self.machine.starts, 1)
        output = self.stdout + self.stderr
        self.assertIn(
            "database: postgresql+psycopg://penumbra@db.example", output
        )
        for secret in (PASSWORD, "p%40ss%2Fw0rd"):
            self.assertNotIn(secret, output)
            for step, script, stdin in self.shell.ran:
                self.assertNotIn(secret, script, step)
                if step != "config":
                    self.assertNotIn(secret, stdin, step)

    def test_a_script_gives_the_password_in_the_environment(self):
        """--yes takes a server's password from PENUMBRA_DATABASE_PASSWORD."""
        url = "mariadb+pymysql://penumbra@db.example/penumbra"
        with (
            mock.patch.object(database, "check") as check,
            mock.patch.dict(os.environ, {setup.PASSWORD_ENVIRONMENT: "pw"}),
        ):
            self.assertEqual(self.setup_yes("--database", url), 0, self.stderr)
        check.assert_called_once()
        self.assertEqual(
            config.load(self.config).database,
            "mariadb+pymysql://penumbra:pw@db.example/penumbra",
        )


if __name__ == "__main__":
    unittest.main()
