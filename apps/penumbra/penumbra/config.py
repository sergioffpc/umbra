# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The engine's configuration, a TOML file.

Every key has a default, so an empty file configures an engine on one
machine. A file that sets every key reads:

    database = "sqlite:////var/lib/penumbra/penumbra.db"
    data = "/var/lib/penumbra"         # the invocations' output
    listen = "0.0.0.0:8740"
    image = "ghcr.io/sergioffpc/umbra:0.3.0"   # the farm's current image
    mounts = ["/mnt/renders", "/mnt/shots"]    # the farm's shared mounts
    grace = 300           # seconds between SIGTERM and SIGKILL
    heartbeat = 10        # H: seconds between two heartbeats of an agent
    fence = 60            # F: an agent cut off this long stops its task
    loss = 420            # L: a task silent this long is queued again
    retries = 2           # retries of a task that failed with 1 or a signal
    quarantine = 3        # K: host faults in a row that quarantine a host
    retention = 604800    # seconds a finished job is kept: 7 days

L must be longer than F, H and the grace period together. Otherwise two
hosts could write into one run directory
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md):

1. An agent cut off from the engine for F seconds stops its invocation. It
   notices at its first step past F, up to a heartbeat period H later.
2. The agent sends SIGTERM, then SIGKILL after the grace period.
3. The engine queues the task again, on another host, only after L
   seconds without a heartbeat.

The engine refuses a configuration that breaks this rule. It also refuses
a fencing F not longer than H.

The database is any database SQLAlchemy reaches by URL: SQLite by default,
or PostgreSQL or MySQL. Only the engine connects to it.
"""

import pathlib
import tomllib
from typing import Self

import pydantic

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
        """Refuses timings that let two hosts write one run directory.

        A loss L must be longer than the fencing F, the heartbeat period H
        and the grace period together. An agent sees that it is cut off at
        its first step past F, up to H later. F must be longer than H.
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
        """Returns the host and port the engine listens on."""
        host, _, port = self.listen.rpartition(":")
        return host.strip("[]") or "0.0.0.0", int(port)


def problem_text(problem: dict) -> str:
    """Returns a problem of a validation as ``<key>: <what is wrong>``."""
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
    try:
        return EngineConfig(**values)
    except pydantic.ValidationError as error:
        problems = "; ".join(
            problem_text(problem) for problem in error.errors()
        )
        raise ConfigError(f"'{path}': {problems}") from error
