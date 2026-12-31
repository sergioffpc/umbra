# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra engine`` runs the engine until it is stopped.

What the engine is, penumbra.engine says. This command sets it up:

1. It reads the configuration (penumbra.config) from the file of --config, or
   of PENUMBRA_CONFIG, or from /etc/penumbra/engine.toml if that exists.
   Without a file, every key has its default.
2. It reads the farm token (penumbra.token).
3. It connects to the database, and brings the tables up to date.
4. It serves the API over HTTP, with the web server uvicorn. Every second it
   also sweeps the farm: it looks for lost tasks, and for old jobs to forget.

SIGINT and SIGTERM stop it. The queue is in the database, so the next start
goes on from there.
"""

import argparse
import os
import pathlib
import sys

import uvicorn

from penumbra import config as config_module
from penumbra import token as token_module
from penumbra.engine import api
from penumbra.engine import database
from penumbra.engine import farm as farm_module
from penumbra.engine import output

DEFAULT_CONFIG = pathlib.Path("/etc/penumbra/engine.toml")
CONFIG_ENVIRONMENT = "PENUMBRA_CONFIG"
# How often the engine sweeps the farm, in seconds.
SWEEP = 1.0


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``engine`` to penumbra's commands."""
    parser = commands.add_parser(
        "engine",
        help="run the engine, which holds the queue and the hosts",
        description="Runs penumbra's engine: the queue, the hosts and the"
        " history of every invocation, served over HTTP.",
    )
    parser.add_argument(
        "--config",
        type=pathlib.Path,
        help="the engine's TOML configuration (default: $PENUMBRA_CONFIG,"
        f" or {DEFAULT_CONFIG} when it exists)",
    )
    parser.add_argument(
        "--token-file",
        type=pathlib.Path,
        help="the file of the farm token, readable by its owner alone"
        " (default: $PENUMBRA_TOKEN, or the file of $PENUMBRA_TOKEN_FILE or"
        " ~/.config/penumbra/token)",
    )
    parser.set_defaults(run=run)


def configuration(path: pathlib.Path | None) -> config_module.EngineConfig:
    """Returns the engine's configuration, from a file or the defaults.

    Args:
        path: The file of --config, if given.

    Raises:
        config_module.ConfigError: The file cannot be read, or is refused.
    """
    if path is None and os.environ.get(CONFIG_ENVIRONMENT):
        path = pathlib.Path(os.environ[CONFIG_ENVIRONMENT])
    if path is None and DEFAULT_CONFIG.exists():
        path = DEFAULT_CONFIG
    if path is None:
        return config_module.EngineConfig()
    return config_module.load(path)


def run(arguments: argparse.Namespace) -> int:
    """Runs the engine until it is stopped.

    Returns:
        0 once SIGINT stopped it. 2 when its configuration or token is
        refused. 1 when it cannot use its database. After SIGTERM the function
        does not return: uvicorn shuts down, then lets the signal end the
        process.
    """
    try:
        engine_config = configuration(arguments.config)
        token = token_module.load(arguments.token_file)
    except (config_module.ConfigError, token_module.TokenError) as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 2
    try:
        connection = database.connect(engine_config.database_url())
        database.migrate(connection)
    except database.DatabaseError as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 1
    farm = farm_module.Farm(
        connection,
        engine_config,
        output.Output(pathlib.Path(engine_config.data) / "output"),
    )
    host, port = engine_config.address()
    uvicorn.run(
        api.create_app(farm, token, sweep=SWEEP),
        host=host,
        port=port,
        log_level="info",
    )
    return 0
