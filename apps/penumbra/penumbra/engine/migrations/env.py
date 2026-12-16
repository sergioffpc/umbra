# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Alembic's environment for the engine's migrations.

penumbra.engine.database runs it. The configuration's ``connection``
attribute holds the connection to migrate. The environment never connects
on its own.
"""

from alembic import context

from penumbra.engine import schema


def run() -> None:
    """Runs the migrations over the given connection, in one transaction."""
    connection = context.config.attributes["connection"]
    context.configure(
        connection=connection,
        target_metadata=schema.metadata,
        render_as_batch=True,
    )
    with context.begin_transaction():
        context.run_migrations()


run()
