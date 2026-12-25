# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the engine's database: what it keeps, and how it fails.

penumbra.engine.database says what SQLite, PostgreSQL and MariaDB do in ways
of their own. These tests show that the farm sees no difference, on the
database that the run chooses (tests.engine.fixtures).
"""

import contextlib
import io
import os
import pathlib
import random
import string
import tempfile
import time
import unittest
from unittest import mock

import sqlalchemy as sa

from penumbra import cli
from penumbra import models
from penumbra.engine import database
from penumbra.engine import farm as farm_module
from tests.engine import fixtures

# How a server lists its connections, but for the one that asks, and closes
# one of them, by the name that SQLAlchemy gives the server.
CONNECTIONS = {
    "postgresql": (
        "SELECT pid FROM pg_stat_activity WHERE datname = current_database()"
        " AND pid <> pg_backend_pid()",
        "SELECT pg_terminate_backend({})",
    ),
    "mariadb": (
        "SELECT id FROM information_schema.processlist WHERE db = DATABASE()"
        " AND id <> CONNECTION_ID()",
        "KILL {}",
    ),
}


class ExactTest(fixtures.FarmTestCase):
    """The farm reads back exactly what it wrote."""

    def test_times_and_time_codes_are_kept_exactly(self):
        """A time and a time code come back with every digit.

        The time has microseconds after its ten digits. The time codes have as
        many digits as a double keeps.
        """
        self.clock.now = 1766620800.123457
        submission = fixtures.job(frames=(1,))
        submission.tasks[0].first = 101.12345678901234
        submission.tasks[0].last = 1234567.0000000002
        submission.tasks[0].step = 1 / 3
        job = self.farm.submit(submission)
        task = self.farm.task(job.id, "1-1")
        self.assertEqual(self.farm.job(job.id).submitted, 1766620800.123457)
        self.assertEqual(
            (task.first, task.last, task.step),
            (101.12345678901234, 1234567.0000000002, 1 / 3),
        )

    def test_names_that_differ_only_in_case_or_a_space_are_two(self):
        """Names that differ only in case, or in a space at the end, are two.

        The farm holds hosts of such names apart, tasks of one job, and the
        run directories of two jobs.
        """
        for host in ("node", "Node", "node "):
            self.introduce(host)
        self.farm.disable("Node")
        self.assertEqual(
            {host.name: host.state for host in self.farm.hosts()},
            {
                "node": models.HostState.ENABLED,
                "Node": models.HostState.DISABLED,
                "node ": models.HostState.ENABLED,
            },
        )
        submission = fixtures.job(frames=(1, 2, 3))
        for task, name in zip(submission.tasks, ("a", "A", "a ")):
            task.name = name
            task.directory = f"/mnt/renders/{name}"
        job = self.farm.submit(submission).id
        self.assertEqual(self.farm.task(job, "A").directory, "/mnt/renders/A")
        other = fixtures.job("other", (1,))
        other.tasks[0].directory = "/MNT/renders/a"
        self.farm.submit(other)

    def test_a_long_run_directory_is_kept_and_found(self):
        """A run directory with the longest path of Linux is kept and found.

        It has 4095 characters of no pattern, so that no database makes it
        short by compressing it. A second job with the same directory is
        refused, as with any other.
        """
        letters = random.Random(0).choices(string.ascii_letters + "é/", k=4090)
        directory = "/mnt/" + "".join(letters)
        submission = fixtures.job(frames=(1,))
        submission.tasks[0].directory = directory
        job = self.farm.submit(submission).id
        self.assertEqual(self.farm.task(job, "1-1").directory, directory)
        with self.assertRaises(farm_module.Conflict):
            self.farm.submit(submission)


class DroppedConnectionTest(fixtures.FarmTestCase):
    """The farm goes on after the server closed its connections."""

    def test_the_farm_goes_on_after_the_server_drops_its_connection(self):
        """A connection that the server closed is replaced before its use.

        The farm keeps a connection open. Another client has the server close
        it, as an idle time or a restart would. The farm's next call works.
        """
        if self.database.dialect.name not in CONNECTIONS:
            self.skipTest("SQLite has no server that drops a connection")
        others, close = CONNECTIONS[self.database.dialect.name]
        self.introduce()
        server = sa.create_engine(self.database.url, poolclass=sa.pool.NullPool)
        with server.connect() as connection:
            kept = connection.scalars(sa.text(others)).all()
            self.assertTrue(kept)
            for one in kept:
                connection.execute(sa.text(close.format(one)))
        until = time.monotonic() + 30
        while time.monotonic() < until:
            with server.connect() as connection:
                if not set(kept) & set(connection.scalars(sa.text(others))):
                    break
            time.sleep(0.01)
        self.assertEqual([host.name for host in self.farm.hosts()], ["h1"])


class UnusableTest(unittest.TestCase):
    """A database that the engine cannot use is a clear error."""

    def engine_fails(self, url: str) -> str:
        """Runs ``penumbra engine`` on a database, and returns its errors.

        The engine has to exit with 1.
        """
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        configuration = pathlib.Path(directory.name) / "engine.toml"
        configuration.write_text(f'database = "{url}"\n', encoding="utf-8")
        errors = io.StringIO()
        with (
            mock.patch.dict(os.environ, {"PENUMBRA_TOKEN": "t"}),
            contextlib.redirect_stderr(errors),
        ):
            status = cli.main(["engine", "--config", str(configuration)])
        self.assertEqual(status, 1, errors.getvalue())
        return errors.getvalue()

    def test_a_server_that_does_not_answer_is_named_without_the_password(self):
        """The error names the server, and never the password.

        No program listens on port 1 of this machine.
        """
        for driver in ("postgresql+psycopg", "mariadb+pymysql"):
            with self.subTest(driver=driver):
                errors = self.engine_fails(
                    f"{driver}://farm:s3cret@127.0.0.1:1/penumbra"
                )
                self.assertIn(f"{driver}://farm@127.0.0.1:1/penumbra", errors)
                self.assertNotIn("s3cret", errors)

    def test_a_password_that_is_not_encoded_does_not_show(self):
        """A URL that a password breaks is refused without showing it.

        An ``@`` in the password has to be written as ``%40``. Otherwise the
        rest of the password would pass for the name of the server.
        """
        for url in (
            "postgresql+psycopg://farm:s3@cret@db.example/penumbra",
            "postgresql+psycopg://farm:s3@cr?et@db.example/penumbra",
            "postgresql+psycopg://farm:s3cret@db.example:port/penumbra",
            "postgresql+psycopg//farm:s3cret@db.example/penumbra",
        ):
            with self.subTest(url=url):
                errors = self.engine_fails(url)
                self.assertIn("%40", errors)
                self.assertNotIn("cr", errors.replace("cannot", ""))

    def test_an_option_that_the_driver_refuses_is_an_error(self):
        """An option of the URL that the driver refuses is a clear error.

        One option is unknown to the driver, and the other is no number.
        """
        for option in ("unknown=1", "connect_timeout=abc"):
            with self.subTest(option=option):
                errors = self.engine_fails(
                    f"mariadb+pymysql://farm:s3cret@127.0.0.1:1/x?{option}"
                )
                self.assertIn("mariadb+pymysql://farm@127.0.0.1:1/x", errors)

    def test_a_database_without_a_driver_is_refused(self):
        """A database that no installed driver serves is named in the error."""
        errors = self.engine_fails("mariadb+nodriver://farm:s3cret@db/penumbra")
        self.assertIn("no driver", errors)
        self.assertIn("mariadb+nodriver://farm@db/penumbra", errors)
        self.assertNotIn("s3cret", errors)

    def test_a_wrong_password_is_an_error_that_does_not_show_it(self):
        """A server that refuses the password is named, not the password."""
        url = os.environ.get(fixtures.DATABASE_ENVIRONMENT)
        if not url:
            self.skipTest("SQLite has no password")
        wrong = sa.make_url(url).set(password="wr0ng")
        with self.assertRaises(database.DatabaseError) as refused:
            database.migrate(database.connect(wrong.render_as_string(False)))
        self.assertIn(wrong.host, str(refused.exception))
        self.assertNotIn("wr0ng", str(refused.exception))


if __name__ == "__main__":
    unittest.main()
