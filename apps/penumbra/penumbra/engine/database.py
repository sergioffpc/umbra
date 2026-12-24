# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The connection to the engine's database, and the update of its tables.

The engine reaches its database through SQLAlchemy, a library that speaks to
several kinds of database. A URL says which one. The default is a file of
SQLite (penumbra.config). Only the engine connects to it.

The problem of an old database. A new release of penumbra may need another
column in a table. But the database of a farm was made by an older release,
and holds jobs that nobody wants to lose.

The solution is migrations. Each change of the tables is a small program, a
revision, in migrations/versions/. The library Alembic records in the
database which revision it is at. As the engine starts, Alembic runs the
revisions that the database lacks, in order. An empty database lacks them
all, so it gets every table the same way.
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
        SQLAlchemy's engine, which opens connections to the database. It has
        nothing to do with penumbra's engine.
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
    """Has an SQLite connection enforce foreign keys and their cascades.

    A foreign key says that a row belongs to a row of another table, as a
    task belongs to a job. SQLite checks foreign keys only on a connection
    that asks for it.
    """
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
        revision: The revision to upgrade to. ``head`` is the newest.
    """
    configuration = migrations_config()
    with engine.begin() as connection:
        configuration.attributes["connection"] = connection
        command.upgrade(configuration, revision)
