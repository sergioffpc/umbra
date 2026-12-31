# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The tables of the engine's database.

There are five. An arrow goes from a row to the row that it belongs to:

    events ──▶ jobs ◀── tasks ◀── invocations ──▶ hosts

- ``jobs``: what users submitted;
- ``tasks``: the parts of each job. The queue is the tasks whose state is
  ``queued``;
- ``hosts``: the machines whose agents introduced themselves;
- ``invocations``: each time that a host ran a task;
- ``events``: a line of text for each thing that happened, which
  ``penumbra log -f`` shows. An event of a host alone belongs to no job.

What the invocations print is in files instead (penumbra.engine.output).
penumbra.models says what a job, a task and an invocation are. Times are
seconds since the epoch, the start of 1970 in UTC.

The order of the queue. For each host that asks, the engine sorts the queued
tasks by four columns, and the first one is the next to run
(penumbra.engine.farm):

1. ``device_kind`` of the job. A host with a GPU gets the tasks of GPU jobs
   first, and one without a GPU gets none of them;
2. the id of the job, so that the oldest job comes first;
3. ``front``, 1 before 0, so that a task that ran and has to go on comes
   first of its job;
4. ``position``, the order of the job's frames.

The types of the columns. The tables are the same in SQLite, PostgreSQL and
MariaDB (penumbra.engine.database), so each type has to suit the three:

- a text is a ``Text``, which has no length to outgrow. A run directory is a
  path, and may have thousands of characters;
- a text that an index holds is a ``String`` of INDEXED characters. MariaDB
  indexes a text only if it has a length, and at most 3072 bytes of it;
- a time or a time code is a ``Double``. MariaDB's ``FLOAT`` keeps about 7
  digits. The seconds since the epoch have 10 before the point.

An index is a sorted copy of a column, in which the database finds a value
without reading every row. ``directory`` has none, since a path may be longer
than an index takes. The engine looks for a run directory only among the
tasks that are queued or running, and the index of ``state`` finds those.

The migrations in migrations/versions/ make these tables in the database. A
test checks that the two agree.
"""

import sqlalchemy as sa

metadata = sa.MetaData()

# The most characters of a text that an index holds. No name of a file or of
# a machine is longer. A character takes at most 4 bytes, so an index has
# room for it.
INDEXED = 255

jobs = sa.Table(
    "jobs",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("name", sa.Text, nullable=False),
    sa.Column("user", sa.Text, nullable=False),
    sa.Column("scene", sa.Text, nullable=False),
    sa.Column("settings", sa.Text, nullable=True),
    sa.Column("root", sa.Text, nullable=False),
    sa.Column("image", sa.Text, nullable=False),
    # A penumbra.models.DeviceKind. The default is the kind of the jobs that
    # are there when the migration adds the column.
    sa.Column(
        "device_kind",
        sa.String(INDEXED),
        nullable=False,
        server_default="cpu",
    ),
    # A penumbra.models.JobKind. The default is the kind of the jobs that are
    # there when the migration adds the column.
    sa.Column(
        "kind",
        sa.String(INDEXED),
        nullable=False,
        server_default="render",
    ),
    # The id of the job that this one follows. Null for one that follows
    # none. It is no foreign key: the engine may forget the job followed
    # before the job that follows it.
    sa.Column("after_job", sa.Integer, nullable=True),
    # The --frames of a denoise job, as its user wrote them. Null for every
    # frame on disk, and for a render job, whose tasks hold their frames.
    sa.Column("frames", sa.Text, nullable=True),
    # 1 when a denoise job denoises again the frames that have the layer, or
    # an encode job replaces the movies that exist.
    sa.Column("overwrite", sa.Integer, nullable=False, server_default="0"),
    # The --layer of an encode job. Null for umbra encode's choice, and for
    # the other kinds.
    sa.Column("layer", sa.Text, nullable=True),
    sa.Column("submitted", sa.Double, nullable=False),
    # When the job finished. Null while a task is queued or running.
    sa.Column("finished", sa.Double, nullable=True),
)

tasks = sa.Table(
    "tasks",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column(
        "job_id",
        sa.Integer,
        sa.ForeignKey("jobs.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    ),
    sa.Column("position", sa.Integer, nullable=False),
    sa.Column("name", sa.String(INDEXED), nullable=False),
    # The one task of a denoise job has no frames and no run directory of its
    # own. It holds 0, 0 and 1, and an empty directory, which its view shows
    # as none.
    sa.Column("first", sa.Double, nullable=False),
    sa.Column("last", sa.Double, nullable=False),
    sa.Column("step", sa.Double, nullable=False),
    sa.Column("directory", sa.Text, nullable=False),
    sa.Column("state", sa.String(INDEXED), nullable=False, index=True),
    # 1 when the task is queued again after a suspend, a loss or a fault of
    # its host. Such a task goes first of its job.
    sa.Column("front", sa.Integer, nullable=False, default=0),
    # How many invocations of the task failed in a way that is worth a retry:
    # with any status but 0, 2, 75 and 130.
    sa.Column("attempts", sa.Integer, nullable=False, default=0),
    # 1 once someone stopped the task. Any end of its invocation but exit 0
    # then leaves it stopped.
    sa.Column("stop", sa.Integer, nullable=False, default=0),
    # Why the task ended without running: the job that its job follows was
    # stopped or failed. Null otherwise.
    sa.Column("reason", sa.Text, nullable=True),
    sa.UniqueConstraint("job_id", "name"),
)

hosts = sa.Table(
    "hosts",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("name", sa.String(INDEXED), nullable=False, unique=True),
    sa.Column("state", sa.String(INDEXED), nullable=False),
    sa.Column("cpus", sa.Integer, nullable=False),
    sa.Column("gpus", sa.Integer, nullable=False),
    sa.Column("memory", sa.BigInteger, nullable=False),
    sa.Column("version", sa.Text, nullable=False),
    sa.Column("last_seen", sa.Double, nullable=False),
    # The fault that quarantined the host. Null before a quarantine, and once
    # someone enables the host.
    sa.Column("reason", sa.Text, nullable=True),
    # The host's faults in a row (penumbra.engine.farm, on quarantine).
    sa.Column("faults", sa.Integer, nullable=False, default=0),
    # The farm's mounts the host lacks, comma-separated. Empty when it
    # lacks none.
    sa.Column("missing", sa.Text, nullable=False, default=""),
    # What ``ssh`` takes to reach the host, such as ``farm@render07``, as
    # ``penumbra host add`` recorded it. Null for a host whose agent was
    # started by hand.
    sa.Column("destination", sa.Text, nullable=True),
    # The host's software, a penumbra.models.HostSystem as JSON. Null until
    # its agent has said.
    sa.Column("system", sa.Text, nullable=True),
    # The host's devices, a penumbra.models.Devices as JSON. Null until its
    # agent has sent what umbra described.
    sa.Column("devices", sa.Text, nullable=True),
)

invocations = sa.Table(
    "invocations",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column(
        "task_id",
        sa.Integer,
        sa.ForeignKey("tasks.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    ),
    sa.Column("host_id", sa.Integer, sa.ForeignKey("hosts.id"), nullable=False),
    sa.Column("state", sa.String(INDEXED), nullable=False, index=True),
    sa.Column("started", sa.Double, nullable=False),
    sa.Column("ended", sa.Double, nullable=True),
    sa.Column("exit_status", sa.Integer, nullable=True),
    sa.Column("fault", sa.Text, nullable=True),
)

events = sa.Table(
    "events",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("time", sa.Double, nullable=False),
    sa.Column(
        "job_id",
        sa.Integer,
        sa.ForeignKey("jobs.id", ondelete="CASCADE"),
        nullable=True,
        index=True,
    ),
    sa.Column("task", sa.Text, nullable=True),
    sa.Column("host", sa.Text, nullable=True),
    sa.Column("text", sa.Text, nullable=False),
)
