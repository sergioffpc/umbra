# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The revisions of the engine's tables, one file each.

A revision's ``down_revision`` names the revision that comes before it. So
the files form a chain, which Alembic follows from the first to the newest.

A revision that stops halfway. Suppose that the disk fills up after a revision
made the second of its tables. PostgreSQL takes the first two back. MariaDB
does not: each change of a table stands at once. The next start of the engine
runs the whole revision again, and its first step then finds its table there
already. So each step of a revision has to be one that can run twice:

- a step that makes something says ``if_not_exists=True``, and one that drops
  something says ``if_exists=True``;
- a step without such an option, such as one that adds a column, first looks
  whether its work is done.

The types. A revision takes the types that penumbra.engine.schema lists, since
it runs on SQLite, PostgreSQL and MariaDB alike.
"""
