# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The kind of device of each job, as penumbra.models.DeviceKind says.

A job that is in the database already gets ``cpu``, the kind of a job whose user
names none.

Revision ID: 0003
Revises: 0002
"""

from alembic import op
import sqlalchemy as sa

revision = "0003"
down_revision = "0002"
branch_labels = None
depends_on = None


def upgrade() -> None:
    """Adds the column, unless a run that stopped halfway added it."""
    columns = sa.inspect(op.get_bind()).get_columns("jobs")
    if any(column["name"] == "device_kind" for column in columns):
        return
    op.add_column(
        "jobs",
        sa.Column(
            "device_kind",
            sa.String(255),
            nullable=False,
            server_default="cpu",
        ),
    )


def downgrade() -> None:
    """Drops the column."""
    op.drop_column("jobs", "device_kind")
