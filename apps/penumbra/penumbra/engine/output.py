# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What the invocations print, one file each.

The text of a render can be long, and nobody searches it. So the engine
keeps it in plain files under its data directory, and not in the database.
The output of invocation 31 is in ``<data>/output/31.log``.

An agent sends the new lines of its invocation with each heartbeat. Each
line starts with the time that podman noted. The engine adds the lines at the
end of the file, as they came. ``penumbra log`` shows the file.

The file holds each line once, even if the agent restarted while the invocation
ran. The engine tells the agent how many lines the file has, and the agent
sends those after them (penumbra.agent.agent, on a restart). The last lines are
missing if podman cannot give them to the agent, or if the engine refuses them.

The engine deletes the file when it forgets the job, after the retention
period.
"""

from collections.abc import Iterable
import pathlib


class Output:
    """The output files of the invocations, in a directory."""

    def __init__(self, directory: pathlib.Path):
        """Keeps the files in a directory, and creates it if it is missing."""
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
        """Returns an invocation's output from a position on.

        Args:
            invocation: The invocation's id.
            offset: How many bytes to skip from the start.

        Returns:
            The output, empty for an invocation that printed nothing.
        """
        try:
            with self.path(invocation).open("rb") as file:
                file.seek(offset)
                return file.read()
        except FileNotFoundError:
            return b""

    def lines(self, invocation: int) -> int:
        """Returns how many lines of an invocation's output the file holds."""
        return self.read(invocation).count(b"\n")

    def size(self, invocation: int) -> int:
        """Returns the size in bytes of an invocation's output."""
        try:
            return self.path(invocation).stat().st_size
        except FileNotFoundError:
            return 0

    def delete(self, invocation: int) -> None:
        """Deletes an invocation's output, if it has any."""
        self.path(invocation).unlink(missing_ok=True)
