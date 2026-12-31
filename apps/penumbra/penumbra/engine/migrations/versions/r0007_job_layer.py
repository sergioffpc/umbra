# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The layer of an encode job, the one option of ``umbra encode`` that the
jobs did not hold.

A job that is in the database already gets no layer.

Revision ID: 0007
Revises: 0006
"""

from alembic import op
import sqlalchemy as sa

revision = "0007"
down_revision = "0006"
branch_labels = None
depends_on = None


def upgrade() -> None:
    """Adds the column, unless a run that stopped halfway added it."""
    inspector = sa.inspect(op.get_bind())
    present = {column["name"] for column in inspector.get_columns("jobs")}
    if "layer" not in present:
        op.add_column("jobs", sa.Column("layer", sa.Text, nullable=True))


def downgrade() -> None:
    """Drops the column."""
    op.drop_column("jobs", "layer")
