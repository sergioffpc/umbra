# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The software and the devices of each host, as its agent sends them.

A host that is in the database already gets null for both, which stands for
unknown, until its agent sends them.

Revision ID: 0005
Revises: 0004
"""

from alembic import op
import sqlalchemy as sa

revision = "0005"
down_revision = "0004"
branch_labels = None
depends_on = None

# The new columns of the hosts.
COLUMNS = ("system", "devices")


def upgrade() -> None:
    """Adds each column, unless a run that stopped halfway added it."""
    present = {
        column["name"]
        for column in sa.inspect(op.get_bind()).get_columns("hosts")
    }
    for name in COLUMNS:
        if name not in present:
            op.add_column("hosts", sa.Column(name, sa.Text, nullable=True))


def downgrade() -> None:
    """Drops the columns."""
    for name in reversed(COLUMNS):
        op.drop_column("hosts", name)
