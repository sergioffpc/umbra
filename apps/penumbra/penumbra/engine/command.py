# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra engine`` runs the engine until it is stopped.

The engine starts in these steps:

1. It reads its configuration (penumbra.config). The file is --config, or
   PENUMBRA_CONFIG, or /etc/penumbra/engine.toml when that exists. Without
   a file, the engine takes the defaults.
2. It reads the farm token (penumbra.token).
3. It connects to its database and migrates the schema.
4. It serves its API with uvicorn on the configured address. Every second,
   it sweeps the farm for lost tasks and old jobs.

The engine runs until SIGINT or SIGTERM.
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
    """Returns the engine's configuration, from a file or the defaults."""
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
        0 once stopped. 2 when its configuration or token is refused.
    """
    try:
        engine_config = configuration(arguments.config)
        token = token_module.load(arguments.token_file)
    except (config_module.ConfigError, token_module.TokenError) as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 2
    connection = database.connect(engine_config.database_url())
    database.migrate(connection)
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
