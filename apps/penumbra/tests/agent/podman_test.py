# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of the podman command lines the agent runs."""

import unittest

from penumbra.agent import podman as podman_module


class RecordingPodman(podman_module.Podman):
    """The agent's podman, which records its arguments instead of running."""

    def __init__(self):
        super().__init__()
        self.arguments: list[tuple[str, ...]] = []

    def _run(self, *arguments: str) -> str:
        self.arguments.append(arguments)
        return ""


class RunTest(unittest.TestCase):

    def run_invocation(self) -> tuple[str, ...]:
        podman = RecordingPodman()
        podman.run(7, 3, "1-4", "umbra@sha256:00", ["render"], [], gpus=False)
        return podman.arguments[0]

    def test_the_container_runs_on_the_hosts_network(self):
        self.assertIn("--network=host", self.run_invocation())

    def test_the_container_takes_the_hosts_name(self):
        # umbra names a render node after its host name.
        self.assertIn("--uts=host", self.run_invocation())


if __name__ == "__main__":
    unittest.main()
