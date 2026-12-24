# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What Alembic runs to apply the migrations.

Alembic, the library that brings the tables up to date, loads this file and
runs it (penumbra.engine.database). It works on the connection that
penumbra.engine.database gives it, in the configuration's ``connection``
attribute. It never connects on its own.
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
