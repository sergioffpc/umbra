# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Renders a scene on a cluster of umbra render nodes on this machine, for
the macro benchmarks (forge/bench_macro.py).

A cluster's render waits at the end of each frame for the render node that
renders the last batch, while the others have nothing left to take: the
frame's tail, which more devices make larger. To measure it without a
second machine, this runs a coordinator with no render node of its own and
RENDER_NODES render nodes (`umbra render-node`), each a process on its own
CPU device, pinned to a CPU set of its own, disjoint from the others', so
that they render side by side as machines of a cluster do, rather than
share every core. The CPUs it may run on are split as evenly as they go;
the coordinator, which only folds films and writes, runs on all of them.
Each render node finds the coordinator at an address of its own machine,
so it connects over the loopback, and is given the loopback's T.

The render nodes find their coordinator by mDNS, which needs an interface with
multicast other than loopback: the cluster runs in a network namespace of
its own with the veth pair that forge/cluster_network.py makes, so the
host's network is never touched. That needs unprivileged user namespaces,
or CAP_SYS_ADMIN as root.

Usage: python3 -m forge.bench_cluster ROOT SCENE [UMBRA_RENDER_OPTION...]
renders SCENE with ``--stats --root=ROOT`` and the options given, then
stops the render nodes. Its exit status is the coordinator's.
"""

from collections.abc import Sequence
import os
import shlex
import signal
import subprocess
import sys

from forge import cluster_network

UMBRA = "build/release/bin/umbra"
# The render nodes of the cluster.
RENDER_NODES = 4
# The argument that tells the run inside the namespace from the call that
# enters it.
INSIDE = "--inside-namespace"
# How long a render node may take to leave once stopped.
LEAVE_SECONDS = 30
# The variable that names the interface of the namespace.
INTERFACE_VARIABLE = "UMBRA_TEST_INTERFACE"


def cpu_sets(cpus: Sequence[int], count: int) -> list[set[int]]:
    """Splits `cpus` into `count` disjoint sets of consecutive CPUs, as
    even as they go; fewer when there are fewer CPUs."""
    count = min(count, len(cpus))
    size, extra = divmod(len(cpus), count)
    sets = []
    start = 0
    for index in range(count):
        end = start + size + (1 if index < extra else 0)
        sets.append(set(cpus[start:end]))
        start = end
    return sets


def start_render_node(
    command: Sequence[str], cpus: set[int]
) -> subprocess.Popen:
    """Starts a render node on `cpus`: the child inherits this process's
    CPU affinity, set for it and restored after."""
    allowed = os.sched_getaffinity(0)
    os.sched_setaffinity(0, cpus)
    try:
        return subprocess.Popen(command)  # pylint: disable=consider-using-with
    finally:
        os.sched_setaffinity(0, allowed)


def render(root: str, scene: str, options: Sequence[str]) -> int:
    """Runs the cluster inside the namespace and returns the coordinator's
    exit status."""
    interface = os.environ.get(INTERFACE_VARIABLE, cluster_network.INTERFACE)
    cluster = f"bench-{os.getpid()}"
    network = [f"--cluster={cluster}", f"--interface={interface}"]
    sets = cpu_sets(sorted(os.sched_getaffinity(0)), RENDER_NODES)
    render_nodes = [
        start_render_node(
            [UMBRA, "-q", "render-node", *network, "--devices=cpu0"], cpus
        )
        for cpus in sets
    ]
    try:
        command = [
            UMBRA,
            "-q",
            "render",
            scene,
            "--devices=none",
            *network,
            "--stats",
            f"--root={root}",
            *options,
        ]
        print(
            f"+ {shlex.join(command)} ({len(render_nodes)} render nodes)",
            file=sys.stderr,
            flush=True,
        )
        return subprocess.run(command, check=False).returncode
    finally:
        for render_node in render_nodes:
            render_node.send_signal(signal.SIGTERM)
        for render_node in render_nodes:
            try:
                render_node.wait(timeout=LEAVE_SECONDS)
            except subprocess.TimeoutExpired:
                render_node.kill()
                render_node.wait()


def main(argv: Sequence[str] | None = None) -> int:
    """Enters a network namespace of its own and renders the scene there.

    Args:
        argv: ROOT, SCENE and the render's options; after INSIDE, the same
            once inside the namespace.

    Returns:
        The coordinator's exit status; 1 when the namespace or its network
        cannot be made, or the arguments are missing.
    """
    args = list(argv or ())
    inside = bool(args) and args[0] == INSIDE
    if inside:
        args = args[1:]
    if len(args) < 2:
        print(__doc__, file=sys.stderr)
        return 1
    if inside:
        return render(args[0], args[1], args[2:])
    return cluster_network.main(
        [sys.executable, "-m", "forge.bench_cluster", INSIDE, *args]
    )


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
