# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the migrations, which bring an engine's database up to date.

penumbra.engine.database says what a migration is. The tables are described
twice: by the migrations, and by penumbra.engine.schema. These tests show that
the two agree, on the database of the tests (tests.engine.fixtures).
"""

import pathlib
import sqlite3
import tempfile
import unittest

from alembic import autogenerate
from alembic import migration
from alembic import script
import sqlalchemy as sa

from penumbra.engine import database
from penumbra.engine import schema
from tests.engine import fixtures

# The tables of an SQLite file whose text columns have no length and whose
# times are FLOAT. A farm's file may hold such tables at revision 0001.
OLD_TABLES = """
CREATE TABLE jobs (
    id INTEGER NOT NULL,
    name VARCHAR NOT NULL,
    user VARCHAR NOT NULL,
    scene VARCHAR NOT NULL,
    settings VARCHAR,
    root VARCHAR NOT NULL,
    image VARCHAR NOT NULL,
    submitted FLOAT NOT NULL,
    finished FLOAT,
    PRIMARY KEY (id)
);
CREATE TABLE tasks (
    id INTEGER NOT NULL,
    job_id INTEGER NOT NULL,
    position INTEGER NOT NULL,
    name VARCHAR NOT NULL,
    first FLOAT NOT NULL,
    last FLOAT NOT NULL,
    step FLOAT NOT NULL,
    directory VARCHAR NOT NULL,
    state VARCHAR NOT NULL,
    front INTEGER NOT NULL,
    attempts INTEGER NOT NULL,
    stop INTEGER NOT NULL,
    PRIMARY KEY (id),
    UNIQUE (job_id, name),
    FOREIGN KEY(job_id) REFERENCES jobs (id) ON DELETE CASCADE
);
CREATE INDEX ix_tasks_job_id ON tasks (job_id);
CREATE INDEX ix_tasks_directory ON tasks (directory);
CREATE INDEX ix_tasks_state ON tasks (state);
CREATE TABLE hosts (
    id INTEGER NOT NULL,
    name VARCHAR NOT NULL,
    state VARCHAR NOT NULL,
    cpus INTEGER NOT NULL,
    gpus INTEGER NOT NULL,
    memory BIGINT NOT NULL,
    version VARCHAR NOT NULL,
    last_seen FLOAT NOT NULL,
    reason VARCHAR,
    faults INTEGER NOT NULL,
    missing VARCHAR NOT NULL,
    PRIMARY KEY (id),
    UNIQUE (name)
);
CREATE TABLE invocations (
    id INTEGER NOT NULL,
    task_id INTEGER NOT NULL,
    host_id INTEGER NOT NULL,
    state VARCHAR NOT NULL,
    started FLOAT NOT NULL,
    ended FLOAT,
    exit_status INTEGER,
    fault VARCHAR,
    PRIMARY KEY (id),
    FOREIGN KEY(task_id) REFERENCES tasks (id) ON DELETE CASCADE,
    FOREIGN KEY(host_id) REFERENCES hosts (id)
);
CREATE INDEX ix_invocations_task_id ON invocations (task_id);
CREATE INDEX ix_invocations_state ON invocations (state);
CREATE TABLE events (
    id INTEGER NOT NULL,
    time FLOAT NOT NULL,
    job_id INTEGER,
    task VARCHAR,
    host VARCHAR,
    text VARCHAR NOT NULL,
    PRIMARY KEY (id),
    FOREIGN KEY(job_id) REFERENCES jobs (id) ON DELETE CASCADE
);
CREATE INDEX ix_events_job_id ON events (job_id);
CREATE TABLE alembic_version (version_num VARCHAR(32) NOT NULL PRIMARY KEY);
INSERT INTO alembic_version VALUES ('0001');
"""


class MigrationsTest(unittest.TestCase):
    """The migrations make the tables of penumbra.engine.schema."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)
        self.engine = fixtures.empty_database(self, self.directory)
        self.scripts = script.ScriptDirectory.from_config(
            database.migrations_config()
        )

    def differences(self) -> list:
        """Returns how the database's schema differs from the tables'."""
        with self.engine.connect() as connection:
            context = migration.MigrationContext.configure(connection)
            return autogenerate.compare_metadata(context, schema.metadata)

    def current(self) -> str | None:
        """Returns the revision that the database is at, or None before any."""
        with self.engine.connect() as connection:
            return migration.MigrationContext.configure(
                connection
            ).get_current_revision()

    def test_an_empty_database_is_migrated_to_the_tables(self):
        """Migrating an empty database builds the tables of the schema module.

        The database ends at the newest revision, with no difference.
        """
        database.migrate(self.engine)
        self.assertEqual(self.current(), self.scripts.get_current_head())
        self.assertEqual(self.differences(), [])

    def test_each_revision_migrates_the_one_before(self):
        """Each revision migrates the database that the one before it left.

        The test migrates one revision at a time, from the first to the newest.
        """
        revisions = list(reversed(list(self.scripts.walk_revisions())))
        for revision in revisions:
            database.migrate(self.engine, revision.revision)
            self.assertEqual(self.current(), revision.revision)
        self.assertEqual(self.differences(), [])

    def test_migrating_a_migrated_database_changes_nothing(self):
        """Migrating a migrated database changes nothing.

        A host row written between two migrations is still there, alone.
        """
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                schema.hosts.insert().values(
                    name="h1",
                    state="enabled",
                    cpus=1,
                    gpus=0,
                    memory=1,
                    version="0",
                    last_seen=0,
                    faults=0,
                    missing="",
                )
            )
        database.migrate(self.engine)
        with self.engine.connect() as connection:
            count = connection.execute(
                sa.select(sa.func.count()).select_from(schema.hosts)
            ).scalar()
        self.assertEqual(count, 1)

    def test_a_revision_that_stopped_halfway_is_run_again(self):
        """A revision that stopped halfway goes on when it is run again.

        MariaDB keeps the tables that a failed revision has made. Here two of
        the five are missing, and no revision is recorded. Migrating again makes
        them, and the row of a host is still there.
        """
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            schema.events.drop(connection)
            schema.invocations.drop(connection)
            connection.execute(sa.text("DROP TABLE alembic_version"))
            connection.execute(
                schema.hosts.insert().values(
                    name="h1",
                    state="enabled",
                    cpus=1,
                    gpus=0,
                    memory=1,
                    version="0",
                    last_seen=0,
                )
            )
        database.migrate(self.engine)
        self.assertEqual(self.current(), self.scripts.get_current_head())
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            names = connection.execute(sa.select(schema.hosts.c.name))
            self.assertEqual(names.scalars().all(), ["h1"])

    def test_the_kind_of_a_job_is_added_to_the_jobs_there(self):
        """The revision that adds a job's kind keeps the jobs that are there.

        A job of the revision before it gets a kind. If the revision stops
        after its one change, it can run again.
        """
        database.migrate(self.engine, "0002")
        with self.engine.begin() as connection:
            connection.execute(
                sa.insert(
                    sa.table(
                        "jobs",
                        *(
                            sa.column(name)
                            for name in (
                                "name",
                                "user",
                                "scene",
                                "root",
                                "image",
                                "submitted",
                            )
                        ),
                    )
                ).values(
                    name="shot",
                    user="ana",
                    scene="/a.usda",
                    root="/r",
                    image="i",
                    submitted=1.0,
                )
            )
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                sa.text("UPDATE alembic_version SET version_num = '0002'")
            )
        database.migrate(self.engine)
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            kinds = connection.execute(sa.select(schema.jobs.c.device_kind))
            self.assertEqual(kinds.scalars().all(), ["cpu"])

    def test_the_jobs_there_are_renders_that_follow_none(self):
        """The revision that adds a job's kind and the job that it follows
        keeps the jobs and tasks that are there.

        A job of the revision before it is a render, follows no job, and has
        no options of a denoise. Its task has no reason. If the revision stops
        after its first change, it can run again.
        """
        database.migrate(self.engine, "0005")
        with self.engine.begin() as connection:
            connection.execute(
                sa.insert(
                    sa.table(
                        "jobs",
                        *(
                            sa.column(name)
                            for name in (
                                "id",
                                "name",
                                "user",
                                "scene",
                                "root",
                                "image",
                                "submitted",
                            )
                        ),
                    )
                ).values(
                    id=1,
                    name="shot",
                    user="ana",
                    scene="/a.usda",
                    root="/r",
                    image="i",
                    submitted=1.0,
                )
            )
            connection.execute(
                sa.insert(
                    sa.table(
                        "tasks",
                        *(
                            sa.column(name)
                            for name in (
                                "job_id",
                                "position",
                                "name",
                                "first",
                                "last",
                                "step",
                                "directory",
                                "state",
                                "front",
                                "attempts",
                                "stop",
                            )
                        ),
                    )
                ).values(
                    job_id=1,
                    position=0,
                    name="1-1",
                    first=1,
                    last=1,
                    step=1,
                    directory="/r/a/final/1-1",
                    state="queued",
                    front=0,
                    attempts=0,
                    stop=0,
                )
            )
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                sa.text("UPDATE alembic_version SET version_num = '0005'")
            )
            connection.execute(sa.text("ALTER TABLE tasks DROP COLUMN reason"))
        database.migrate(self.engine)
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            row = connection.execute(
                sa.select(
                    schema.jobs.c.kind,
                    schema.jobs.c.after_job,
                    schema.jobs.c.frames,
                    schema.jobs.c.overwrite,
                    schema.tasks.c.reason,
                ).join_from(schema.jobs, schema.tasks)
            ).one()
        self.assertEqual(tuple(row), ("render", None, None, 0, None))

    def test_the_jobs_there_get_no_layer(self):
        """The revision that adds an encode's layer keeps the jobs there.

        A job of the revision before it has no layer. If the revision is run
        again after its change, it changes nothing.
        """
        database.migrate(self.engine, "0006")
        with self.engine.begin() as connection:
            connection.execute(
                sa.insert(
                    sa.table(
                        "jobs",
                        *(
                            sa.column(name)
                            for name in (
                                "name",
                                "user",
                                "scene",
                                "root",
                                "image",
                                "kind",
                                "submitted",
                            )
                        ),
                    )
                ).values(
                    name="shot",
                    user="ana",
                    scene="/a.usda",
                    root="/r",
                    image="i",
                    kind="denoise",
                    submitted=1.0,
                )
            )
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                sa.text("UPDATE alembic_version SET version_num = '0006'")
            )
        database.migrate(self.engine)
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            row = connection.execute(
                sa.select(schema.jobs.c.kind, schema.jobs.c.layer)
            ).one()
        self.assertEqual(tuple(row), ("denoise", None))

    def test_the_hosts_there_get_no_destination(self):
        """The revision that adds a host's destination keeps the hosts there.

        A host of the revision before it has none. If the revision stops
        after its one change, it can run again.
        """
        database.migrate(self.engine, "0003")
        with self.engine.begin() as connection:
            connection.execute(
                sa.insert(
                    sa.table(
                        "hosts",
                        *(
                            sa.column(name)
                            for name in (
                                "name",
                                "state",
                                "cpus",
                                "gpus",
                                "memory",
                                "version",
                                "last_seen",
                                "faults",
                                "missing",
                            )
                        ),
                    )
                ).values(
                    name="h1",
                    state="enabled",
                    cpus=1,
                    gpus=0,
                    memory=1,
                    version="0",
                    last_seen=0,
                    faults=0,
                    missing="",
                )
            )
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                sa.text("UPDATE alembic_version SET version_num = '0003'")
            )
        database.migrate(self.engine)
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            destinations = connection.execute(
                sa.select(schema.hosts.c.destination)
            )
            self.assertEqual(destinations.scalars().all(), [None])

    def test_the_hosts_there_get_unknown_devices(self):
        """The revision that adds a host's software and devices keeps the
        hosts that are there.

        A host of the revision before it has neither, which is null. If the
        revision stops after its first change, it can run again.
        """
        database.migrate(self.engine, "0004")
        with self.engine.begin() as connection:
            connection.execute(
                sa.insert(
                    sa.table(
                        "hosts",
                        *(
                            sa.column(name)
                            for name in (
                                "name",
                                "state",
                                "cpus",
                                "gpus",
                                "memory",
                                "version",
                                "last_seen",
                                "faults",
                                "missing",
                            )
                        ),
                    )
                ).values(
                    name="h1",
                    state="enabled",
                    cpus=1,
                    gpus=0,
                    memory=1,
                    version="0",
                    last_seen=0,
                    faults=0,
                    missing="",
                )
            )
        database.migrate(self.engine)
        with self.engine.begin() as connection:
            connection.execute(
                sa.text("UPDATE alembic_version SET version_num = '0004'")
            )
            connection.execute(sa.text("ALTER TABLE hosts DROP COLUMN devices"))
        database.migrate(self.engine)
        self.assertEqual(self.differences(), [])
        with self.engine.connect() as connection:
            row = connection.execute(
                sa.select(schema.hosts.c.system, schema.hosts.c.devices)
            ).one()
        self.assertEqual(tuple(row), (None, None))

    def test_an_older_sqlite_file_goes_on(self):
        """A file of SQLite with the older types goes on with its rows.

        Its text columns have no length, its times are FLOAT, and the run
        directories have an index. After the migration, the index is gone, and
        a time is read as it was written.
        """
        path = self.directory / "old.db"
        old = sqlite3.connect(path)
        old.executescript(OLD_TABLES)
        old.execute(
            "INSERT INTO hosts VALUES"
            " (1, 'h1', 'enabled', 1, 0, 1, '0', 1766620800.123457, NULL, 0,"
            " '')"
        )
        old.commit()
        old.close()
        engine = database.connect(f"sqlite:///{path}")
        self.addCleanup(engine.dispose)
        database.migrate(engine)
        with engine.connect() as connection:
            row = connection.execute(schema.hosts.select()).one()
            indexes = {
                index["name"]
                for index in sa.inspect(connection).get_indexes("tasks")
            }
        self.assertEqual((row.name, row.last_seen), ("h1", 1766620800.123457))
        self.assertEqual(indexes, {"ix_tasks_job_id", "ix_tasks_state"})


if __name__ == "__main__":
    unittest.main()
