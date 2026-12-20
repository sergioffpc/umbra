# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The invocations' output, one file each.

The files are under the engine's data directory, never in the database.
An agent sends its invocation's new output with each heartbeat, as lines of
podman's log, each with its time stamp. The engine appends the lines, as
they came, to ``<data>/output/<invocation>.log``. The file is the
invocation's whole output, which ``penumbra log`` shows. The engine
deletes the file with its job once the retention period is over.
"""

from collections.abc import Iterable
import pathlib


class Output:
    """The output files of the invocations, in a directory."""

    def __init__(self, directory: pathlib.Path):
        """Keeps the files in a directory, created if it is missing."""
        self._directory = directory
        directory.mkdir(parents=True, exist_ok=True)

    def path(self, invocation: int) -> pathlib.Path:
        """Returns the file of an invocation's output."""
        return self._directory / f"{invocation}.log"

    def append(self, invocation: int, lines: Iterable[str]) -> None:
        """Appends lines to an invocation's output, each ending in a newline."""
        text = "".join(f"{line.rstrip(chr(10))}\n" for line in lines)
        if text:
            with self.path(invocation).open("a", encoding="utf-8") as file:
                file.write(text)

    def read(self, invocation: int, offset: int = 0) -> bytes:
        """Returns an invocation's output from a byte offset on.

        An invocation with no output gives nothing.
        """
        try:
            with self.path(invocation).open("rb") as file:
                file.seek(offset)
                return file.read()
        except FileNotFoundError:
            return b""

    def size(self, invocation: int) -> int:
        """Returns the size in bytes of an invocation's output."""
        try:
            return self.path(invocation).stat().st_size
        except FileNotFoundError:
            return 0

    def delete(self, invocation: int) -> None:
        """Deletes an invocation's output, if it has any."""
        self.path(invocation).unlink(missing_ok=True)
