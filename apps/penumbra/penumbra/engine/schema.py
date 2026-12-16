# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's tables, through SQLAlchemy Core.

The database holds only the queue and its history. That is the jobs, their
tasks, the invocations of each task, the hosts, and the engine's events.
The invocations' output is in files (penumbra.engine.output). Times are
seconds since the epoch.

A task's queue position sorts by three keys, in order:

1. its job's id;
2. ``front``: a task queued again after a suspend or a loss goes first of
   its job;
3. its position in the job's frames.

The migrations of migrations/versions/ build these tables. A test checks
that the two agree.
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
    # 1 when the task is queued again after a suspend or a loss. Such a
    # task goes first of its job.
    sa.Column("front", sa.Integer, nullable=False, default=0),
    # The task's retries: its invocations that failed with 1, a signal or
    # any other status but 0, 2, 75 and 130.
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
    # The fault that quarantined the host. Null until a quarantine, and
    # again once the host is enabled.
    sa.Column("reason", sa.String, nullable=True),
    # The host's faults in a row: images it could not pull, containers it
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
