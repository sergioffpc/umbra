# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's engine, the daemon of a render farm.

The engine holds the queue, the hosts and the history of every invocation.
It serves them over HTTP
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). The
package holds these modules:

- ``schema``: the engine's tables, through SQLAlchemy Core;
- ``database``: the connection, and the schema migrated by Alembic
  (``migrations/``) at start-up;
- ``farm``: the rules that change the engine's state, with no HTTP. They
  cover the queue, the exit statuses, losses, quarantine and retention;
- ``output``: the invocations' output, one file each, and the stream of the
  farm's output;
- ``api``: the HTTP API over the farm, with FastAPI;
- ``command``: ``penumbra engine``.
"""
