# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra agent`` runs the agent of this host until SIGTERM.

The agent reaches the engine at --engine, or PENUMBRA_ENGINE, with the farm
token (penumbra.token). It reaches podman's REST API at --podman, the URL
of the rootless podman socket that the agent's container is given.

The agent introduces the host under --name, the machine's name by default.
The introduction gives the host's CPUs, its memory, and its NVIDIA GPUs as
/dev/nvidia<N> shows them. On SIGTERM or SIGINT, the agent stops its
invocation, which suspends. It then reports the invocation and says
goodbye.
"""

import argparse
import glob
import logging
import os
import pathlib
import signal
import socket
import sys
import threading
import time

from penumbra import client
from penumbra import token as token_module
from penumbra.agent import agent as agent_module
from penumbra.agent import engine as engine_module
from penumbra.agent import podman as podman_module


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``agent`` to penumbra's commands."""
    parser = commands.add_parser(
        "agent",
        help="run the agent of this host, which runs its tasks",
        description="Runs penumbra's agent on this host: takes tasks from"
        " the engine and runs each as a container of umbra's image.",
    )
    parser.add_argument(
        "--engine",
        help=f"the engine's URL (default: ${client.ENVIRONMENT}, or"
        f" {client.DEFAULT_URL})",
    )
    parser.add_argument(
        "--podman",
        default=podman_module.DEFAULT_URL,
        help="the URL of the podman service: unix://<path> or"
        " tcp://<host>:<port> (default: %(default)s)",
    )
    parser.add_argument(
        "--name", help="the host's name (default: the machine's)"
    )
    parser.add_argument(
        "--token-file",
        help="the file of the farm token, readable by its owner alone",
    )
    parser.set_defaults(run=run)


def gpus() -> int:
    """Returns the NVIDIA GPUs the host shows."""
    return len(glob.glob("/dev/nvidia[0-9]*"))


def memory() -> int:
    """Returns the host's memory, in bytes."""
    return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")


def run(arguments: argparse.Namespace) -> int:
    """Runs the agent until SIGTERM or SIGINT.

    Returns:
        0 once stopped. 2 when the token is refused, or --podman names no
        podman service. 1 when the engine refuses the agent.
    """
    logging.basicConfig(
        level=logging.INFO, format="penumbra agent: %(message)s"
    )
    # httpx logs each request at INFO: those to podman and to the engine,
    # several every heartbeat period.
    logging.getLogger("httpx").setLevel(logging.WARNING)
    try:
        farm_token = token_module.load(
            None
            if arguments.token_file is None
            else pathlib.Path(arguments.token_file)
        )
    except token_module.TokenError as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 2
    try:
        podman = podman_module.Podman(arguments.podman)
    except podman_module.PodmanError as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 2
    agent = agent_module.Agent(
        engine_module.Engine.connect(
            arguments.engine or client.engine_url(), farm_token
        ),
        podman,
        agent_module.Host(
            name=arguments.name or socket.gethostname(),
            cpus=os.cpu_count() or 1,
            gpus=gpus(),
            memory=memory(),
        ),
        time.monotonic,
    )
    stopping = threading.Event()
    for number in (signal.SIGTERM, signal.SIGINT):
        signal.signal(number, lambda *_: stopping.set())
    try:
        while not stopping.is_set():
            agent.step()
            stopping.wait(agent.period)
    except agent_module.AgentError as error:
        print(f"penumbra: {error}", file=sys.stderr)
        return 1
    agent.shutdown()
    return 0
