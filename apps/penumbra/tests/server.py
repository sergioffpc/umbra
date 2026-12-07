# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""An app served by uvicorn on the loopback, in a thread, for the tests
that need a real server: streamed output, and the agent and command line
against an engine."""

from collections.abc import Iterator
import contextlib
import threading
import time

import uvicorn


@contextlib.contextmanager
def serve(app) -> Iterator[str]:
    """Serves an ASGI app on a free port of the loopback while the context
    lasts, and gives its URL."""
    server = uvicorn.Server(
        uvicorn.Config(app, host="127.0.0.1", port=0, log_level="error")
    )
    thread = threading.Thread(target=server.run, daemon=True)
    thread.start()
    deadline = time.monotonic() + 10
    while not server.started:
        if time.monotonic() > deadline or not thread.is_alive():
            raise RuntimeError("the test server did not start")
        time.sleep(0.01)
    port = server.servers[0].sockets[0].getsockname()[1]
    try:
        yield f"http://127.0.0.1:{port}"
    finally:
        server.should_exit = True
        thread.join(10)
