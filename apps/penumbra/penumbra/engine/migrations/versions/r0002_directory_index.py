# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""No index of the run directories, whose paths may be too long for one.

A farm's SQLite file may hold such an index. On any other database, this
revision finds nothing to drop. penumbra.engine.schema says why the column has
no index.

Revision ID: 0002
Revises: 0001
"""

from alembic import op

revision = "0002"
down_revision = "0001"
branch_labels = None
depends_on = None


def upgrade() -> None:
    """Drops the index, if it is there."""
    op.drop_index("ix_tasks_directory", "tasks", if_exists=True)


def downgrade() -> None:
    """Leaves the index out: revision 0001 works without it."""
