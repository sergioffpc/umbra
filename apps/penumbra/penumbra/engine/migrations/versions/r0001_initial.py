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
        sa.Column("name", sa.Text, nullable=False),
        sa.Column("user", sa.Text, nullable=False),
        sa.Column("scene", sa.Text, nullable=False),
        sa.Column("settings", sa.Text, nullable=True),
        sa.Column("root", sa.Text, nullable=False),
        sa.Column("image", sa.Text, nullable=False),
        sa.Column("submitted", sa.Double, nullable=False),
        sa.Column("finished", sa.Double, nullable=True),
        if_not_exists=True,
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
        sa.Column("name", sa.String(255), nullable=False),
        sa.Column("first", sa.Double, nullable=False),
        sa.Column("last", sa.Double, nullable=False),
        sa.Column("step", sa.Double, nullable=False),
        sa.Column("directory", sa.Text, nullable=False),
        sa.Column("state", sa.String(255), nullable=False),
        sa.Column("front", sa.Integer, nullable=False),
        sa.Column("attempts", sa.Integer, nullable=False),
        sa.Column("stop", sa.Integer, nullable=False),
        sa.UniqueConstraint("job_id", "name"),
        if_not_exists=True,
    )
    op.create_index("ix_tasks_job_id", "tasks", ["job_id"], if_not_exists=True)
    op.create_index("ix_tasks_state", "tasks", ["state"], if_not_exists=True)
    op.create_table(
        "hosts",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column("name", sa.String(255), nullable=False, unique=True),
        sa.Column("state", sa.String(255), nullable=False),
        sa.Column("cpus", sa.Integer, nullable=False),
        sa.Column("gpus", sa.Integer, nullable=False),
        sa.Column("memory", sa.BigInteger, nullable=False),
        sa.Column("version", sa.Text, nullable=False),
        sa.Column("last_seen", sa.Double, nullable=False),
        sa.Column("reason", sa.Text, nullable=True),
        sa.Column("faults", sa.Integer, nullable=False),
        sa.Column("missing", sa.Text, nullable=False),
        if_not_exists=True,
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
        sa.Column("state", sa.String(255), nullable=False),
        sa.Column("started", sa.Double, nullable=False),
        sa.Column("ended", sa.Double, nullable=True),
        sa.Column("exit_status", sa.Integer, nullable=True),
        sa.Column("fault", sa.Text, nullable=True),
        if_not_exists=True,
    )
    op.create_index(
        "ix_invocations_task_id", "invocations", ["task_id"], if_not_exists=True
    )
    op.create_index(
        "ix_invocations_state", "invocations", ["state"], if_not_exists=True
    )
    op.create_table(
        "events",
        sa.Column("id", sa.Integer, primary_key=True, autoincrement=True),
        sa.Column("time", sa.Double, nullable=False),
        sa.Column(
            "job_id",
            sa.Integer,
            sa.ForeignKey("jobs.id", ondelete="CASCADE"),
            nullable=True,
        ),
        sa.Column("task", sa.Text, nullable=True),
        sa.Column("host", sa.Text, nullable=True),
        sa.Column("text", sa.Text, nullable=False),
        if_not_exists=True,
    )
    op.create_index(
        "ix_events_job_id", "events", ["job_id"], if_not_exists=True
    )


def downgrade() -> None:
    """Drops the tables."""
    for table in ("events", "invocations", "hosts", "tasks", "jobs"):
        op.drop_table(table, if_exists=True)
