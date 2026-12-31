# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A farm for the tests, in the test's own process.

Each test has a farm of its own, with an empty database and a directory that
the test deletes at its end. The farm's clock moves only when the test moves
it. So a test of a time limit takes no time, and gives the same result on
every machine. Functions make the jobs, and act as a host would.

The database. The engine runs on SQLite, PostgreSQL and MariaDB
(docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md), and the
same tests run on each. The environment variable PENUMBRA_TEST_DATABASE
chooses it for the whole run. It is the URL of a database on a server, and
every test first deletes all the tables there. So the name of the database has
to have ``test`` in it, which that of a farm does not. For example:

    postgresql+psycopg://penumbra:secret@localhost/penumbra_test
    mariadb+pymysql://penumbra:secret@localhost/penumbra_test

Without the variable, each test has an SQLite file in its directory, and needs
no server.
"""

import os
import pathlib
import tempfile
import unittest

import sqlalchemy as sa

import penumbra
from penumbra import config
from penumbra import models
from penumbra.engine import database
from penumbra.engine import farm as farm_module
from penumbra.engine import output

# The image the tests' jobs pin.
IMAGE = "ghcr.io/sergioffpc/umbra@sha256:" + "0" * 64

# The variable that chooses the database of the tests.
DATABASE_ENVIRONMENT = "PENUMBRA_TEST_DATABASE"


def database_url(directory: pathlib.Path) -> str:
    """Returns the URL of the tests' database.

    Args:
        directory: The test's directory, which holds the file of SQLite.
    """
    return (
        os.environ.get(DATABASE_ENVIRONMENT)
        or f"sqlite:///{directory}/penumbra.db"
    )


def empty_database(
    case: unittest.TestCase, directory: pathlib.Path
) -> sa.Engine:
    """Returns an empty database for a test, without the engine's tables.

    Args:
        case: The test, whose end closes the connections.
        directory: The test's directory.
    """
    engine = database.connect(database_url(directory))
    case.addCleanup(engine.dispose)
    if engine.dialect.name != "sqlite":
        if "test" not in (engine.url.database or ""):
            raise ValueError(
                f"{DATABASE_ENVIRONMENT} names no database with 'test' in its"
                " name, and the tests delete every table of it"
            )
        with engine.begin() as connection:
            left = sa.MetaData()
            left.reflect(connection)
            left.drop_all(connection)
    return engine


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
    device_kind: models.DeviceKind = models.DeviceKind.CPU,
) -> models.JobSubmission:
    """Returns a resolved job of one task per frame."""
    return models.JobSubmission(
        name=name,
        user="artist",
        scene=f"/mnt/shots/{name}.usda",
        settings=None,
        root=root,
        image=IMAGE,
        device_kind=device_kind,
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


def denoise(
    name: str = "shot010",
    after: int | None = None,
    root: str = "/mnt/renders",
    device_kind: models.DeviceKind = models.DeviceKind.CPU,
) -> models.JobSubmission:
    """Returns a resolved denoise job of the scene that job() renders."""
    return models.JobSubmission(
        kind=models.JobKind.DENOISE,
        after=after,
        name=name,
        user="artist",
        scene=f"/mnt/shots/{name}.usda",
        settings=None,
        root=root,
        image=IMAGE,
        device_kind=device_kind,
    )


def encode(
    name: str = "shot010",
    after: int | None = None,
    root: str = "/mnt/renders",
) -> models.JobSubmission:
    """Returns a resolved encode job of the scene that job() renders."""
    return models.JobSubmission(
        kind=models.JobKind.ENCODE,
        after=after,
        name=name,
        user="artist",
        scene=f"/mnt/shots/{name}.usda",
        settings=None,
        root=root,
        image=IMAGE,
    )


# The software of the tests' hosts.
SYSTEM = models.HostSystem(
    podman="5.4.2",
    os="ubuntu",
    release="26.04",
    kernel="6.17.0-8-generic",
    started=999_000.0,
)


def devices(gpus: int = 2) -> models.Devices:
    """Returns the devices of a host as umbra describes them: two CPU nodes,
    and GPUs that umbra can use."""
    return models.Devices(
        cpus=[
            models.CpuNode(
                name=f"cpu{node}",
                model="AMD EPYC 9354",
                numa_node=node,
                cores=32,
                threads=64,
                memory_bytes=128 << 30,
                cache_line_bytes=64,
                core_groups=[
                    models.CoreGroup(
                        cores=32,
                        caches=[
                            models.Cache(
                                name="L1d",
                                size_bytes=32 << 10,
                                cores_per_instance=1,
                                instances=32,
                            ),
                            models.Cache(
                                name="L2",
                                size_bytes=1 << 20,
                                cores_per_instance=1,
                                instances=32,
                            ),
                            models.Cache(
                                name="L3",
                                size_bytes=32 << 20,
                                cores_per_instance=8,
                                instances=4,
                            ),
                        ],
                    )
                ],
            )
            for node in (0, 1)
        ],
        gpus=[
            models.Gpu(
                name=f"gpu{ordinal}",
                ordinal=ordinal,
                product="NVIDIA RTX 6000 Ada",
                compute_capability="8.9",
                memory_bytes=48 << 30,
                numa_node=ordinal,
                usable=True,
                reason=None,
            )
            for ordinal in range(gpus)
        ],
        driver="580.82",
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
        self.database = empty_database(self, self.directory)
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

    def introduce(self, host: str = "h1", gpus: int = 1) -> models.Welcome:
        """Introduces a host of the engine's version, with so many GPUs."""
        return self.farm.introduce(
            models.Introduction(
                host=host,
                version=penumbra.__version__,
                cpus=32,
                gpus=gpus,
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
