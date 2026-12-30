# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The kind of each job, the job that it follows, and the options of a denoise.

A job that is in the database already gets ``render``, follows no job, and has
no frames and no overwrite of a denoise. Its tasks get no reason.

Revision ID: 0006
Revises: 0005
"""

from alembic import op
import sqlalchemy as sa

revision = "0006"
down_revision = "0005"
branch_labels = None
depends_on = None


def columns() -> dict[str, list[sa.Column]]:
    """Returns the new columns, by the name of their table."""
    return {
        "jobs": [
            sa.Column(
                "kind",
                sa.String(255),
                nullable=False,
                server_default="render",
            ),
            sa.Column("after_job", sa.Integer, nullable=True),
            sa.Column("frames", sa.Text, nullable=True),
            sa.Column(
                "overwrite", sa.Integer, nullable=False, server_default="0"
            ),
        ],
        "tasks": [sa.Column("reason", sa.Text, nullable=True)],
    }


def upgrade() -> None:
    """Adds each column, unless a run that stopped halfway added it."""
    inspector = sa.inspect(op.get_bind())
    for table, new in columns().items():
        present = {column["name"] for column in inspector.get_columns(table)}
        for column in new:
            if column.name not in present:
                op.add_column(table, column)


def downgrade() -> None:
    """Drops the columns."""
    for table, new in reversed(columns().items()):
        for column in reversed(new):
            op.drop_column(table, column.name)
