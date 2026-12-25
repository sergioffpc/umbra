# The engine runs on SQLite, PostgreSQL and MariaDB

This decision revises
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md. That record
said that the engine's database can be any that SQLAlchemy reaches by its URL.
The image held no driver but SQLite's, and MariaDB refused the tables. The
engine now supports three databases by name.

## Why

SQLite needs no server, which suits a small farm. A studio that already runs a
database server has other wishes. It wants its backups, its monitoring and its
one place for data to cover the farm too. penumbra does not choose the server
for it, so it must not depend on one.

A claim that any database works is worth nothing without a test. Databases
differ where SQLAlchemy cannot hide it: in the types, in how text compares, and
in what happens to a change of the tables that fails. So the claim is made for
a few, and each of them is tested.

## The decision

- **Three databases are supported:** SQLite, PostgreSQL and MariaDB. All are
  open source. Supported means three things. The penumbra image holds a driver,
  and the wheel installs it. The nightly run of CI tests the engine against a
  real server. The manual says how to use it. SQLite stays the default.
- **Another database is not refused.** An image that adds its driver may work,
  and nobody tests it. MySQL does not, though it speaks MariaDB's protocol: the
  migrations use `CREATE INDEX IF NOT EXISTS`, and the text columns a
  collation, that only MariaDB has.
- **The drivers** are psycopg 3 for PostgreSQL and PyMySQL for MariaDB.
  Python's standard library has SQLite's. PyMySQL is written in Python alone,
  under the MIT license.
- **libpq comes from psycopg's binary wheel,** `psycopg-binary`. libpq is
  PostgreSQL's client library, on which psycopg stands. The wheel exists for
  amd64 and arm64, and brings libpq with the libraries it needs. So the image
  compiles nothing, and an engine installed with pipx works too.
- **One schema serves the three.** The engine's code names no kind of database.
  The one exception is `penumbra/engine/database.py`, which connects, and makes
  the settings that one database needs:
  - A text that no index holds has no length. A text that an index holds has
    at most 255 characters.
  - Times and time codes are doubles.
  - The run directories have no index. A path has up to 4095 characters. An
    index of MariaDB takes at most 3072 bytes, and one of PostgreSQL 2704. The
    engine looks for a run directory only among the queued and running tasks,
    which the index of the states finds.
  - Text on MariaDB has the collation `utf8mb4_nopad_bin`. It compares each
    character by its code, and spaces at the end count.
- **A connection is tried before it is used.** A server closes idle
  connections, and may restart.
- **Each step of a migration can run twice.** MariaDB commits each change of a
  table at once, so a migration that fails halfway leaves a part of its work.
  The next start of the engine runs it again, and each step first looks whether
  its work is done.
- **The first migration changed its types.** It could not run on MariaDB, and
  a later one cannot mend it. A file of SQLite that the older one made stays
  valid, since SQLite stores the old and the new types alike.

## psycopg is the second copyleft dependency

psycopg is LGPL-3.0-only. umbra's rule asks for permissive licenses, with
FFmpeg as the one exception
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). psycopg becomes
the second, for penumbra alone. No binary of umbra links it, and umbra's image
does not hold it. penumbra uses it as a library and changes nothing in it, so
penumbra stays under Apache-2.0.

The wheel of penumbra names psycopg as a dependency, and does not contain it.
The penumbra image does contain it, so the image meets what the license asks:

- `/opt/penumbra/share/licenses/psycopg-binary/` holds the texts of the LGPL 3
  and of the GPL 3, which the LGPL 3 builds on. A `README` there says that the
  image uses psycopg, and where its source is.
- A user may replace psycopg with a build of their own. It is a package of its
  own in the virtual environment, and Python loads whichever is there.

`psycopg-binary` contains more libraries than libpq: OpenSSL, MIT Kerberos,
OpenLDAP, Cyrus SASL, libcom_err, keyutils and libcrypt. keyutils and libcrypt
are under the LGPL 2.1. The same directory holds the license of each.

One package that penumbra already had is under a copyleft license of a weaker
kind: certifi, MPL-2.0. Its copyleft covers its own files alone, which penumbra
does not change.

## Considered options

- **SQLite alone.** Rejected: penumbra would depend on one database, and a
  studio could not keep the farm's state on its own server.
- **libpq from Ubuntu's package, in the chiseled image,** with psycopg's part
  in Python alone. Ubuntu would then update libpq, and the scan of the image
  would see it. Rejected: that part of psycopg finds libpq through Python's
  `ctypes.util.find_library`, which runs `ldconfig`, a compiler or a linker.
  The image has none of these programs
  (docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md), so psycopg
  does not find the library that is there.
- **pg8000 or asyncpg for PostgreSQL.** Both have a permissive license.
  Rejected: the maintainer chose psycopg, which is also the driver that
  SQLAlchemy takes by default for PostgreSQL.
- **MariaDB's own connector for Python, or mysqlclient.** Rejected: both need
  MariaDB's client library in C, which is one more thing to ship.
- **An index on the beginning of a run directory, or on its hash.** Rejected:
  each names a kind of database in the schema, or adds a column, for a search
  that the index of the states already makes short.

## Consequences

- A farm on SQLite goes on as it is. Its next start drops one index.
- The nightly run and a release start two servers for penumbra's tests. A
  pull request tests SQLite. A developer tests another one with
  `PENUMBRA_TEST_DATABASE`.
- The scan of the penumbra image knows `psycopg-binary` by its name and
  version. It does not see the libraries inside, OpenSSL among them. A fix of
  one of them reaches penumbra as a new version of `psycopg-binary`.
- A change of the schema has to suit the three databases. The nightly run finds
  one that does not.
- Moving a farm from one database to another is the administrator's work: let
  the queue run empty, and start the engine on the other.
