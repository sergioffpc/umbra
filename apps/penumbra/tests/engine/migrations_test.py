# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the migrations, which bring an engine's database up to date.

penumbra.engine.database says what a migration is. The tables are described
twice: by the migrations, and by penumbra.engine.schema. These tests show that
the two agree, on SQLite.
"""

import pathlib
import tempfile
import unittest

from alembic import autogenerate
from alembic import migration
from alembic import script
import sqlalchemy as sa

from penumbra.engine import database
from penumbra.engine import schema


class MigrationsTest(unittest.TestCase):
    """The migrations make the tables of penumbra.engine.schema."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.engine = database.connect(
            f"sqlite:///{pathlib.Path(directory.name)}/penumbra.db"
        )
        self.addCleanup(self.engine.dispose)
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


if __name__ == "__main__":
    unittest.main()
