# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra agent`` runs the agent of this host until SIGTERM or SIGINT.

What an agent does is in penumbra.agent.agent. This command sets it up:

1. It reads the farm token (penumbra.token), the secret without which the
   engine answers no call.
2. It takes the engine's address from --engine, or PENUMBRA_ENGINE.
3. It takes from --podman the address of the host's podman. That is a Unix
   socket, a file through which programs of one machine talk. The agent runs
   in a container of its own, which is given the socket.
4. It counts what the host has: its CPUs, its memory, and its NVIDIA GPUs.
   The NVIDIA driver shows each GPU as a file, /dev/nvidia0, /dev/nvidia1
   and so on. If there is any, the agent asks umbra which ones it can use
   (penumbra.agent.gpus).
5. It reads the host's software: podman's version and the host's OS, from
   podman, and the kernel's release, which the agent's container shares with
   the host. If podman does not answer, the first two are unknown.
6. It repeats the agent's step.

The host goes by the machine's name, or by --name. On SIGTERM or SIGINT, the
command ends the step it is in, and the agent shuts down: it stops its
invocation, reports it and says goodbye.

--follow names the local tag of the agent's own image. With it, an agent
whose version the engine refuses moves the tag to the engine's version, and
ends with 0, so that systemd starts it again on that version
(penumbra.agent.agent). Without it, the agent ends with 1.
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
from penumbra import models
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
    parser.add_argument(
        "--follow",
        metavar="TAG",
        help="the local tag of the agent's image, which the agent moves to"
        " the engine's version when the engine refuses its own",
    )
    parser.set_defaults(run=run)


def gpus() -> int:
    """Returns how many NVIDIA GPUs the host shows."""
    return len(glob.glob("/dev/nvidia[0-9]*"))


def memory() -> int:
    """Returns the host's memory, in bytes."""
    return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")


def system(podman: podman_module.Podman) -> models.HostSystem:
    """Returns the host's software, and the agent's start, which is now."""
    try:
        facts = podman.system()
    except podman_module.PodmanError as error:
        logging.getLogger("penumbra.agent").warning(
            "cannot ask podman for its version and the host's OS: %s", error
        )
        facts = podman_module.System(podman=None, os=None, release=None)
    return models.HostSystem(
        podman=facts.podman,
        os=facts.os,
        release=facts.release,
        kernel=os.uname().release,
        started=time.time(),
    )


def run(arguments: argparse.Namespace) -> int:
    """Runs the agent until SIGTERM or SIGINT.

    Returns:
        0 once stopped, or once moved to the engine's version. 2 when there
        is no farm token or its file is refused, or when --podman is no URL
        of a podman service. 1 when the engine refuses the agent's version,
        and --follow is not given.
    """
    logging.basicConfig(
        level=logging.INFO, format="penumbra agent: %(message)s"
    )
    # httpx, the HTTP library, logs each request at INFO. The agent makes
    # several in each heartbeat period, to podman and to the engine.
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
            system=system(podman),
        ),
        time.monotonic,
        follow=arguments.follow,
    )
    stopping = threading.Event()
    for number in (signal.SIGTERM, signal.SIGINT):
        signal.signal(number, lambda *_: stopping.set())
    try:
        while not stopping.is_set():
            agent.step()
            stopping.wait(agent.period)
    except agent_module.AgentError as error:
        # The invocation may run, as when an upgrade of the engine refuses an
        # agent that has a task.
        agent.shutdown()
        print(f"penumbra: {error}", file=sys.stderr)
        return 1
    except agent_module.Upgraded as upgraded:
        logging.getLogger("penumbra.agent").info("%s", upgraded)
        return 0
    agent.shutdown()
    return 0
