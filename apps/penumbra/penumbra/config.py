# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's configuration: the TOML file that its administrator writes.

A file that sets every key reads:

    database = "sqlite:////var/lib/penumbra/penumbra.db"
    data = "/var/lib/penumbra"         # the invocations' output
    listen = "0.0.0.0:8740"            # the address and the port
    image = "ghcr.io/sergioffpc/umbra:0.3.0"   # the farm's current image
    mounts = ["/mnt/renders", "/mnt/shots"]    # the farm's shared mounts
    grace = 300           # seconds from SIGTERM to SIGKILL
    heartbeat = 10        # H: seconds between two steps of an agent
    fence = 60            # F: an agent cut off this long stops its task
    loss = 420            # L: a host silent this long loses its task
    retries = 2           # retries of a task that failed with 1 or a signal
    quarantine = 3        # K: faults of a host in a row that take it out
    retention = 604800    # seconds a finished job is kept: 7 days

Every key has a default. Those of ``image`` and ``mounts`` are empty. An
engine without mounts starts, but ``penumbra render`` then refuses every
scene, since none is inside a mount. So a farm sets at least these two.

The order of the times. Two hosts must never write into one run directory. So
an agent that is cut off from the engine has to have stopped its task before
the engine gives that task to another host (penumbra.agent.agent, on
fencing). The first host needs, at most:

1. F seconds, until the agent may stop its task;
2. up to H seconds more, until the agent's next step notices;
3. the grace period, until SIGKILL ends umbra.

L has to be longer than the three together. With the defaults, that is
60 + 10 + 300 = 370 s, and L is 420 s. F has to be longer than H. Otherwise
one heartbeat that fails would already stop a task. The engine refuses a
configuration that breaks either rule.

The database. The key is a URL of the form that the library SQLAlchemy
takes. The farm runs on three databases, and the URL chooses one:

    sqlite:////var/lib/penumbra/penumbra.db
    postgresql+psycopg://penumbra:PASSWORD@db.example/penumbra
    mariadb+pymysql://penumbra:PASSWORD@db.example/penumbra

The default is SQLite, a database in one file, which needs no server. The
part after the ``+`` names the driver, the library that talks to that
database. penumbra's requirements hold these two, and SQLite's comes with
Python. The password is in the URL, so the file is then a secret of its
owner. penumbra.engine.database says what differs between the three.
"""

import pathlib
import tomllib
from typing import Self

import pydantic

# The directory of the output files, and of the default database. The
# penumbra image has it.
DEFAULT_DATA = "/var/lib/penumbra"
DEFAULT_PORT = 8740


class ConfigError(Exception):
    """The configuration cannot be read, or is refused."""


class EngineConfig(pydantic.BaseModel):
    """The engine's configuration. The module describes each key."""

    model_config = pydantic.ConfigDict(extra="forbid", frozen=True)

    database: str = ""
    data: str = DEFAULT_DATA
    listen: str = f"0.0.0.0:{DEFAULT_PORT}"
    image: str = ""
    mounts: tuple[str, ...] = ()
    grace: float = pydantic.Field(default=300, gt=0)
    heartbeat: float = pydantic.Field(default=10, gt=0)
    fence: float = pydantic.Field(default=60, gt=0)
    loss: float = pydantic.Field(default=420, gt=0)
    retries: int = pydantic.Field(default=2, ge=0)
    quarantine: int = pydantic.Field(default=3, ge=1)
    retention: float = pydantic.Field(default=604800, ge=0)

    @pydantic.field_validator("mounts")
    @classmethod
    def absolute_mounts(cls, mounts: tuple[str, ...]) -> tuple[str, ...]:
        """Refuses a mount that is not an absolute path."""
        for mount in mounts:
            if not pathlib.PurePosixPath(mount).is_absolute():
                raise ValueError(f"the mount '{mount}' is not absolute")
        return mounts

    @pydantic.model_validator(mode="after")
    def loss_after_fencing(self) -> Self:
        """Refuses times that let two hosts write into one run directory.

        L must be longer than F, H and the grace period together, and F
        longer than H. The module says why.
        """
        if self.loss <= self.fence + self.heartbeat + self.grace:
            raise ValueError(
                f"loss ({self.loss:g} s) must be longer than fence"
                f" ({self.fence:g} s), heartbeat ({self.heartbeat:g} s) and"
                f" grace ({self.grace:g} s) together, so that a host cut off"
                " has stopped writing before another takes its task"
            )
        if self.fence <= self.heartbeat:
            raise ValueError(
                f"fence ({self.fence:g} s) must be longer than heartbeat"
                f" ({self.heartbeat:g} s)"
            )
        return self

    def database_url(self) -> str:
        """Returns the database's URL.

        The URL is the database key, or else a SQLite file in data.
        """
        return self.database or f"sqlite:///{self.data}/penumbra.db"

    def address(self) -> tuple[str, int]:
        """Returns the address and the port that the engine listens on.

        An address left out, as in ``:8740``, means every address of the
        machine.
        """
        host, _, port = self.listen.rpartition(":")
        return host.strip("[]") or "0.0.0.0", int(port)


def problem_text(problem: dict) -> str:
    """Returns a problem that Pydantic found as ``<key>: <what is wrong>``."""
    key = ".".join(str(part) for part in problem["loc"]) or "config"
    return f"{key}: {problem["msg"]}"


def load(path: pathlib.Path) -> EngineConfig:
    """Reads the engine's configuration.

    Args:
        path: The TOML file.

    Raises:
        ConfigError: The file cannot be read, or a key is unknown or
            refused. The message names each such key.
    """
    try:
        with path.open("rb") as file:
            values = tomllib.load(file)
    except OSError as error:
        raise ConfigError(f"cannot read '{path}': {error.strerror}") from error
    except tomllib.TOMLDecodeError as error:
        raise ConfigError(f"'{path}' is not TOML: {error}") from error
    return validate(values, str(path))


def validate(values: dict, source: str) -> EngineConfig:
    """Returns the configuration of some keys, as the engine accepts them.

    The engine checks its file with this function as it starts, and
    ``penumbra setup`` before it writes one.

    Args:
        values: The keys and their values, as TOML gives them.
        source: What the message names, such as the file.

    Raises:
        ConfigError: A key is unknown or refused. The message names each such
            key.
    """
    try:
        return EngineConfig(**values)
    except pydantic.ValidationError as error:
        problems = "; ".join(
            problem_text(problem) for problem in error.errors()
        )
        raise ConfigError(f"'{source}': {problems}") from error
