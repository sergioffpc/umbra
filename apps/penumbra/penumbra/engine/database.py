# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The connection to the engine's database, and the update of its tables.

The engine reaches its database through SQLAlchemy, a library that speaks to
several kinds of database. A URL says which one. The default is a file of
SQLite (penumbra.config). Only the engine connects to it.

The three databases. The farm runs the same on SQLite, PostgreSQL and MariaDB
(docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md). SQLite is
a library that writes a file. The two others are servers, programs that the
engine talks to over the network. The rest of the engine does not know which
one it has. Where one needs a setting of its own, this file makes it:

- **SQLite** checks that a row belongs to an existing row only when it is
  asked to (_sqlite_foreign_keys).
- **MariaDB** takes ``A`` and ``a`` for the same text, and leaves out the
  spaces at the end, unless a column says otherwise. The names and paths of
  the farm have to compare exactly. So every text column says so
  (_exact_string and _exact_text).

A connection that the server closed. A server closes a connection that was
idle for long, and closes all when it restarts. The engine keeps its
connections open to use them again, and would notice only as a request fails.
So SQLAlchemy tries each connection before it hands it out, and opens a new
one if the server does not answer.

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
from sqlalchemy.ext import compiler

from penumbra import models

MIGRATIONS = pathlib.Path(__file__).resolve().parent / "migrations"

# How a text column of MariaDB compares: by the code of each character, spaces
# at the end included. utf8mb4 holds every character of Unicode.
EXACT_COLLATION = "CHARACTER SET utf8mb4 COLLATE utf8mb4_nopad_bin"


class DatabaseError(Exception):
    """The engine cannot use its database.

    The message names the database, and never its password.
    """


# A URL reaches a MariaDB server as "mariadb+pymysql://" or as
# "mysql+pymysql://", since both speak one protocol. SQLAlchemy then has
# another name for the database, so the two functions below serve both names.


@compiler.compiles(sa.String, "mariadb", "mysql")
def _exact_string(
    column_type: sa.String, types: sa.TypeCompiler, **options
) -> str:
    """Returns the SQL of MariaDB for the type of a text with a length."""
    return f"{types.visit_string(column_type, **options)} {EXACT_COLLATION}"


@compiler.compiles(sa.Text, "mariadb", "mysql")
def _exact_text(column_type: sa.Text, types: sa.TypeCompiler, **options) -> str:
    """Returns the SQL of MariaDB for the type of a text without a length."""
    return f"{types.visit_text(column_type, **options)} {EXACT_COLLATION}"


def connect(url: str) -> sa.Engine:
    """Prepares the connections to a database.

    For SQLite, it creates the directory of the file. It does not reach a
    server yet: migrate does.

    Args:
        url: The database's SQLAlchemy URL.

    Returns:
        SQLAlchemy's engine, which opens connections to the database. It has
        nothing to do with penumbra's engine.

    Raises:
        DatabaseError: The URL cannot be read, no driver serves it, it has an
            option of a wrong value, or the directory cannot be created.
    """
    parsed = _parse(url)
    try:
        if parsed.get_backend_name() == "sqlite" and parsed.database not in (
            None,
            "",
            ":memory:",
        ):
            pathlib.Path(parsed.database).parent.mkdir(
                parents=True, exist_ok=True
            )
        engine = sa.create_engine(parsed, pool_pre_ping=True)
    except (ImportError, sa.exc.NoSuchModuleError) as error:
        raise DatabaseError(
            f"no driver for the database {display_name(parsed)}: {error}"
        ) from error
    # SQLAlchemy raises ValueError for an option that has to be a number.
    except (OSError, ValueError) as error:
        raise _no_connection(parsed, error) from error
    if engine.dialect.name == "sqlite":
        sa.event.listen(engine, "connect", _sqlite_foreign_keys)
    return engine


def kind(engine: sa.Engine) -> models.DatabaseKind:
    """Returns the kind of a database, which says nothing of its URL.

    A MariaDB reached as ``mysql+pymysql://`` is a MariaDB all the same.
    """
    name = engine.dialect.name
    if name in ("mariadb", "mysql"):
        return models.DatabaseKind.MARIADB
    return models.DatabaseKind(name)


def _parse(url: str) -> sa.URL:
    """Reads a database's URL.

    A password may hold an ``@`` that nobody wrote as ``%40``. The part after
    it would then pass for the name of the server, and show in messages. So
    such a URL is refused.

    Args:
        url: The text of the database key.

    Returns:
        The URL in its parts.

    Raises:
        DatabaseError: The URL cannot be read. The message leaves the URL
            out, since the URL may hold a password.
    """
    try:
        parsed = sa.make_url(url)
        server = parsed.get_backend_name() != "sqlite"
    except (sa.exc.ArgumentError, ValueError):
        parsed = None
    if parsed is None or (
        server
        and (
            url.count("@") > 1
            or "@" in f"{parsed.host or ""}{parsed.database or ""}"
        )
    ):
        # Outside the except clause, so that no traceback shows the URL.
        raise DatabaseError(
            "the database key is not a URL such as"
            " postgresql+psycopg://USER:PASSWORD@SERVER/DATABASE; write a"
            " special character of the password by its code, such as %40 for @"
        )
    return parsed


def display_name(url: sa.URL) -> str:
    """Returns how messages name a database: its URL without the password.

    The options after the ``?`` stay out too, since one may be a password.
    """
    return sa.URL.create(
        url.drivername,
        username=url.username,
        host=url.host,
        port=url.port,
        database=url.database,
    ).render_as_string()


def shown(url: str) -> str:
    """Returns how messages name the database of a URL: without its password.

    Raises:
        DatabaseError: The URL cannot be read.
    """
    return display_name(_parse(url))


def _no_connection(url: sa.URL, error: BaseException) -> DatabaseError:
    """Returns the error of a database that refuses a connection."""
    return DatabaseError(
        f"cannot connect to the database {display_name(url)}: {_reason(error)}"
    )


def _reason(error: BaseException) -> str:
    """Returns what a driver said of an error, on one line."""
    return " ".join(str(getattr(error, "orig", None) or error).split())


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


def check(engine: sa.Engine) -> None:
    """Opens one connection to a database, and closes it.

    For a server, this shows that it answers, and takes the URL's user and
    password.

    Raises:
        DatabaseError: The engine cannot connect to the database. The message
            names the database without its password.
    """
    try:
        engine.connect().close()
    # A driver raises OSError for a file that an option names, such as a
    # certificate, and TypeError for an option that it does not know.
    except (sa.exc.DBAPIError, OSError, TypeError) as error:
        raise _no_connection(engine.url, error) from error


def migrations_config() -> alembic_config.Config:
    """Returns Alembic's configuration of the engine's migrations."""
    configuration = alembic_config.Config()
    configuration.set_main_option("script_location", str(MIGRATIONS))
    return configuration


def migrate(engine: sa.Engine, revision: str = "head") -> None:
    """Upgrades the database's schema to a revision.

    A revision that fails halfway may leave a part of its tables in the
    database. Running it again goes on from there
    (penumbra.engine.migrations.versions).

    Args:
        engine: The database.
        revision: The revision to upgrade to. ``head`` is the newest.

    Raises:
        DatabaseError: The engine cannot connect to the database, or it
            refuses a change of its tables.
    """
    check(engine)
    configuration = migrations_config()
    try:
        with engine.begin() as connection:
            configuration.attributes["connection"] = connection
            command.upgrade(configuration, revision)
    except sa.exc.DBAPIError as error:
        raise DatabaseError(
            "cannot bring the tables of the database"
            f" {display_name(engine.url)} up to date: {_reason(error)}."
            " Correct the cause, and start the engine again: it goes on from"
            " there"
        ) from error
