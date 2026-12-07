# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's engine: the daemon that holds the queue, the hosts and the
history of every invocation, and serves them over HTTP
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

- ``schema``: its tables, through SQLAlchemy Core;
- ``database``: the connection, and the schema migrated by Alembic
  (``migrations/``) at start-up;
- ``farm``: what the engine does with its state: the queue, the exit
  statuses, losses, quarantine and retention, with no HTTP;
- ``output``: the invocations' output, one file each, and the stream of the
  farm's output;
- ``api``: the HTTP API over the farm, with FastAPI;
- ``command``: ``penumbra engine``.
"""
