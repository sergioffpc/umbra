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

The order of the queue. The engine sorts the queued tasks by three columns,
and the first one is the next to run (penumbra.engine.farm):

1. the id of the job, so that the oldest job comes first;
2. ``front``, 1 before 0, so that a task that ran and has to go on comes
   first of its job;
3. ``position``, the order of the job's frames.

The migrations in migrations/versions/ make these tables in the database. A
test checks that the two agree.
"""

import sqlalchemy as sa

metadata = sa.MetaData()

jobs = sa.Table(
    "jobs",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("name", sa.String, nullable=False),
    sa.Column("user", sa.String, nullable=False),
    sa.Column("scene", sa.String, nullable=False),
    sa.Column("settings", sa.String, nullable=True),
    sa.Column("root", sa.String, nullable=False),
    sa.Column("image", sa.String, nullable=False),
    sa.Column("submitted", sa.Float, nullable=False),
    # When the job finished. Null while a task is queued or running.
    sa.Column("finished", sa.Float, nullable=True),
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
    sa.Column("name", sa.String, nullable=False),
    sa.Column("first", sa.Float, nullable=False),
    sa.Column("last", sa.Float, nullable=False),
    sa.Column("step", sa.Float, nullable=False),
    sa.Column("directory", sa.String, nullable=False, index=True),
    sa.Column("state", sa.String, nullable=False, index=True),
    # 1 when the task is queued again after a suspend, a loss or a fault of
    # its host. Such a task goes first of its job.
    sa.Column("front", sa.Integer, nullable=False, default=0),
    # How many invocations of the task failed in a way that is worth a retry:
    # with any status but 0, 2, 75 and 130.
    sa.Column("attempts", sa.Integer, nullable=False, default=0),
    # 1 once someone stopped the task. Any end of its invocation but exit 0
    # then leaves it stopped.
    sa.Column("stop", sa.Integer, nullable=False, default=0),
    sa.UniqueConstraint("job_id", "name"),
)

hosts = sa.Table(
    "hosts",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("name", sa.String, nullable=False, unique=True),
    sa.Column("state", sa.String, nullable=False),
    sa.Column("cpus", sa.Integer, nullable=False),
    sa.Column("gpus", sa.Integer, nullable=False),
    sa.Column("memory", sa.BigInteger, nullable=False),
    sa.Column("version", sa.String, nullable=False),
    sa.Column("last_seen", sa.Float, nullable=False),
    # The fault that quarantined the host. Null before a quarantine, and once
    # someone enables the host.
    sa.Column("reason", sa.String, nullable=True),
    # The host's faults in a row: images it could not download, containers it
    # could not start.
    sa.Column("faults", sa.Integer, nullable=False, default=0),
    # The farm's mounts the host lacks, comma-separated. Empty when it
    # lacks none.
    sa.Column("missing", sa.String, nullable=False, default=""),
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
    sa.Column("state", sa.String, nullable=False, index=True),
    sa.Column("started", sa.Float, nullable=False),
    sa.Column("ended", sa.Float, nullable=True),
    sa.Column("exit_status", sa.Integer, nullable=True),
    sa.Column("fault", sa.String, nullable=True),
)

events = sa.Table(
    "events",
    metadata,
    sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
    sa.Column("time", sa.Float, nullable=False),
    sa.Column(
        "job_id",
        sa.Integer,
        sa.ForeignKey("jobs.id", ondelete="CASCADE"),
        nullable=True,
        index=True,
    ),
    sa.Column("task", sa.String, nullable=True),
    sa.Column("host", sa.String, nullable=True),
    sa.Column("text", sa.String, nullable=False),
)
