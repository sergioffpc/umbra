# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The SSH destination of each host, which ``penumbra host add`` records.

A host that is in the database already gets none, as one whose agent was
started by hand.

Revision ID: 0004
Revises: 0003
"""

from alembic import op
import sqlalchemy as sa

revision = "0004"
down_revision = "0003"
branch_labels = None
depends_on = None


def upgrade() -> None:
    """Adds the column, unless a run that stopped halfway added it."""
    columns = sa.inspect(op.get_bind()).get_columns("hosts")
    if any(column["name"] == "destination" for column in columns):
        return
    op.add_column("hosts", sa.Column("destination", sa.Text, nullable=True))


def downgrade() -> None:
    """Drops the column."""
    op.drop_column("hosts", "destination")
