# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A farm for the tests, in the test's own process.

Each test has a farm of its own, with an SQLite database in a directory that
the test deletes at its end. The farm's clock moves only when the test moves
it. So a test of a time limit takes no time, and gives the same result on
every machine. Functions make the jobs, and act as a host would.
"""

import pathlib
import tempfile
import unittest

import penumbra
from penumbra import config
from penumbra import models
from penumbra.engine import database
from penumbra.engine import farm as farm_module
from penumbra.engine import output

# The image the tests' jobs pin.
IMAGE = "ghcr.io/sergioffpc/umbra@sha256:" + "0" * 64


class Clock:
    """A clock that moves only when the test calls advance."""

    def __init__(self, now: float = 1_000_000.0):
        self.now = now

    def __call__(self) -> float:
        return self.now

    def advance(self, seconds: float) -> None:
        """Moves the clock on."""
        self.now += seconds


def job(
    name: str = "shot010",
    frames: tuple[int, ...] = (1, 2, 3),
    root: str = "/mnt/renders",
) -> models.JobSubmission:
    """Returns a resolved job of one task per frame."""
    return models.JobSubmission(
        name=name,
        user="artist",
        scene=f"/mnt/shots/{name}.usda",
        settings=None,
        root=root,
        image=IMAGE,
        tasks=[
            models.TaskSubmission(
                name=f"{frame}-{frame}",
                first=frame,
                last=frame,
                directory=f"{root}/{name}/final/{frame}-{frame}",
            )
            for frame in frames
        ],
    )


class FarmTestCase(unittest.TestCase):
    """A test with a farm of its own."""

    # The farm's times are shorter than the defaults, and keep their order: L,
    # 60 s, is longer than F, H and the grace period, 20 + 5 + 30 = 55 s.
    configuration = config.EngineConfig(
        image="ghcr.io/sergioffpc/umbra:latest",
        mounts=("/mnt/renders", "/mnt/shots"),
        grace=30,
        heartbeat=5,
        fence=20,
        loss=60,
        retries=2,
        quarantine=3,
        retention=3600,
    )

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)
        self.database = database.connect(
            f"sqlite:///{self.directory}/penumbra.db"
        )
        self.addCleanup(self.database.dispose)
        database.migrate(self.database)
        self.clock = Clock()
        self.configuration = self.configure()
        self.farm = farm_module.Farm(
            self.database,
            self.configuration,
            output.Output(self.directory / "output"),
            self.clock,
        )

    def configure(self) -> config.EngineConfig:
        """Returns the farm's configuration, once self.directory exists."""
        return self.configuration

    def introduce(self, host: str = "h1") -> models.Welcome:
        """Introduces a host of the engine's version."""
        return self.farm.introduce(
            models.Introduction(
                host=host,
                version=penumbra.__version__,
                cpus=32,
                gpus=1,
                memory=64 << 30,
            )
        )

    def take(self, host: str = "h1") -> models.Assignment:
        """Has a host take a task, and fails the test when there is none."""
        assignment = self.farm.take(host)
        self.assertIsNotNone(assignment)
        return assignment

    def report(
        self,
        assignment: models.Assignment,
        status: int | None,
        host: str = "h1",
        fault: str | None = None,
    ) -> None:
        """Reports how an invocation ended, as its host's agent would.

        Args:
            assignment: The invocation.
            status: Its exit status. None if it did not run.
            host: The host.
            fault: Why the host could not run it, if it did not run.
        """
        self.farm.report(
            models.Report(
                host=host,
                invocation=assignment.invocation,
                exit_status=status,
                fault=fault,
            )
        )

    def state(self, job_id: int, task: str) -> models.TaskState:
        """Returns a task's state."""
        return self.farm.task(job_id, task).state
