# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The first schema: jobs, tasks, hosts, invocations and events.

Revision ID: 0001
Revises: none
"""

from alembic import op
import sqlalchemy as sa

revision = "0001"
down_revision = None
branch_labels = None
depends_on = None


def upgrade() -> None:
    """Creates the tables."""
    op.create_table(
        "jobs",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column("name", sa.String, nullable=False),
        sa.Column("user", sa.String, nullable=False),
        sa.Column("scene", sa.String, nullable=False),
        sa.Column("settings", sa.String, nullable=True),
        sa.Column("root", sa.String, nullable=False),
        sa.Column("image", sa.String, nullable=False),
        sa.Column("submitted", sa.Float, nullable=False),
        sa.Column("finished", sa.Float, nullable=True),
    )
    op.create_table(
        "tasks",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column(
            "job_id",
            sa.Integer,
            sa.ForeignKey("jobs.id", ondelete="CASCADE"),
            nullable=False,
        ),
        sa.Column("position", sa.Integer, nullable=False),
        sa.Column("name", sa.String, nullable=False),
        sa.Column("first", sa.Float, nullable=False),
        sa.Column("last", sa.Float, nullable=False),
        sa.Column("step", sa.Float, nullable=False),
        sa.Column("directory", sa.String, nullable=False),
        sa.Column("state", sa.String, nullable=False),
        sa.Column("front", sa.Integer, nullable=False),
        sa.Column("attempts", sa.Integer, nullable=False),
        sa.Column("stop", sa.Integer, nullable=False),
        sa.UniqueConstraint("job_id", "name"),
    )
    op.create_index("ix_tasks_job_id", "tasks", ["job_id"])
    op.create_index("ix_tasks_directory", "tasks", ["directory"])
    op.create_index("ix_tasks_state", "tasks", ["state"])
    op.create_table(
        "hosts",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column("name", sa.String, nullable=False, unique=True),
        sa.Column("state", sa.String, nullable=False),
        sa.Column("cpus", sa.Integer, nullable=False),
        sa.Column("gpus", sa.Integer, nullable=False),
        sa.Column("memory", sa.BigInteger, nullable=False),
        sa.Column("version", sa.String, nullable=False),
        sa.Column("last_seen", sa.Float, nullable=False),
        sa.Column("reason", sa.String, nullable=True),
        sa.Column("faults", sa.Integer, nullable=False),
        sa.Column("missing", sa.String, nullable=False),
    )
    op.create_table(
        "invocations",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column(
            "task_id",
            sa.Integer,
            sa.ForeignKey("tasks.id", ondelete="CASCADE"),
            nullable=False,
        ),
        sa.Column(
            "host_id", sa.Integer, sa.ForeignKey("hosts.id"), nullable=False
        ),
        sa.Column("state", sa.String, nullable=False),
        sa.Column("started", sa.Float, nullable=False),
        sa.Column("ended", sa.Float, nullable=True),
        sa.Column("exit_status", sa.Integer, nullable=True),
        sa.Column("fault", sa.String, nullable=True),
    )
    op.create_index("ix_invocations_task_id", "invocations", ["task_id"])
    op.create_index("ix_invocations_state", "invocations", ["state"])
    op.create_table(
        "events",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column("time", sa.Float, nullable=False),
        sa.Column(
            "job_id",
            sa.Integer,
            sa.ForeignKey("jobs.id", ondelete="CASCADE"),
            nullable=True,
        ),
        sa.Column("task", sa.String, nullable=True),
        sa.Column("host", sa.String, nullable=True),
        sa.Column("text", sa.String, nullable=False),
    )
    op.create_index("ix_events_job_id", "events", ["job_id"])


def downgrade() -> None:
    """Drops the tables."""
    for table in ("events", "invocations", "hosts", "tasks", "jobs"):
        op.drop_table(table)
