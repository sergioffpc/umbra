# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's tables, through SQLAlchemy Core.

The database holds the queue and its history only: the jobs, their tasks,
the invocations of each task and the hosts, and the engine's events. The
invocations' output is in files (penumbra.engine.output). Times are seconds
since the epoch. A task's queue position is its job's id, then ``front``
(a task queued again after a suspend or a loss goes first of its job), then
its position in the job's frames.

The migrations of migrations/versions/ build these tables, and a test holds
them equal.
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
    # When it stopped being active; null while a task is queued or running.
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
    # 1 when queued again after a suspend or a loss: first of its job.
    sa.Column("front", sa.Integer, nullable=False, default=0),
    # Its invocations that failed with 1 or a signal.
    sa.Column("attempts", sa.Integer, nullable=False, default=0),
    # 1 once stopped: a suspend (75) then leaves it stopped.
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
    # Why it takes no work: its quarantine's last fault, or the mounts it
    # lacks; null when it takes work.
    sa.Column("reason", sa.String, nullable=True),
    # Its faults in a row: images it could not pull, containers it could
    # not start.
    sa.Column("faults", sa.Integer, nullable=False, default=0),
    # The farm's mounts it lacks, comma-separated; empty when none.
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
