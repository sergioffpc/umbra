# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A real web server for the tests, on the test's own machine.

Most tests call the API without a server, through a client that hands each
request straight to the app. That client gives an answer only once the answer
has ended, and a stream of output never ends. So the tests of the stream use
this server. It runs uvicorn, as the engine does, in a thread of the test's
process.
"""

from collections.abc import Iterator
import contextlib
import threading
import time

import uvicorn


@contextlib.contextmanager
def serve(app) -> Iterator[str]:
    """Serves an app while the context lasts, and gives its URL.

    The server listens on 127.0.0.1, the address by which a machine reaches
    itself, on a port that was free.

    Args:
        app: The app, of the kind that uvicorn runs, as FastAPI makes.
    """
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
