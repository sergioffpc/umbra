# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's database, connected by URL and migrated at start-up.

SQLAlchemy reaches the database by its URL: a file of SQLite by default, or
PostgreSQL or MySQL. Only the engine connects to it.

At start-up, Alembic upgrades the schema to the newest revision of
migrations/versions/. An empty database is built from nothing. An engine
of a newer release thus migrates the database that an older one left.

SQLite enforces foreign keys only when a connection asks it to. Every
connection here asks.
"""

import pathlib

from alembic import command
from alembic import config as alembic_config
import sqlalchemy as sa

MIGRATIONS = pathlib.Path(__file__).resolve().parent / "migrations"


def connect(url: str) -> sa.Engine:
    """Connects to a database, creating the directory of an SQLite file.

    Args:
        url: The database's SQLAlchemy URL.

    Returns:
        The engine of its connections.
    """
    parsed = sa.engine.make_url(url)
    if parsed.get_backend_name() == "sqlite" and parsed.database not in (
        None,
        "",
        ":memory:",
    ):
        pathlib.Path(parsed.database).parent.mkdir(parents=True, exist_ok=True)
    engine = sa.create_engine(url)
    if engine.dialect.name == "sqlite":
        sa.event.listen(engine, "connect", _sqlite_foreign_keys)
    return engine


def _sqlite_foreign_keys(connection, record) -> None:
    """Has an SQLite connection enforce foreign keys and their cascades."""
    del record  # Unused: the connection is enough.
    cursor = connection.cursor()
    cursor.execute("PRAGMA foreign_keys=ON")
    cursor.close()


def migrations_config() -> alembic_config.Config:
    """Returns Alembic's configuration of the engine's migrations."""
    configuration = alembic_config.Config()
    configuration.set_main_option("script_location", str(MIGRATIONS))
    return configuration


def migrate(engine: sa.Engine, revision: str = "head") -> None:
    """Upgrades the database's schema to a revision.

    Args:
        engine: The database.
        revision: The revision to upgrade to. The default is the
            newest.
    """
    configuration = migrations_config()
    with engine.begin() as connection:
        configuration.attributes["connection"] = connection
        command.upgrade(configuration, revision)
