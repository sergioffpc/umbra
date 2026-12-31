# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra, umbra's render farm manager. This file owns what a render farm is.

The problem. An animation is a long row of still images, its frames. A shot
of 10 seconds at 24 frames per second has 240 of them. If umbra takes an hour
for each, one machine renders that shot for 240 hours, which is 10 days.

The solution. A render farm is many machines that each render frames of their
own. No frame is ready sooner than on one machine. But many frames render at
once: 40 machines render the 240 frames in 6 hours. Three machines share out
the first nine frames like this:

    machine    time ──▶
    gpu01      │ frame 1 │ frame 4 │ frame 7 │
    gpu02      │ frame 2 │ frame 5 │ frame 8 │
    gpu03      │ frame 3 │ frame 6 │ frame 9 │

A cluster is something else: its machines render one frame together, so that
the frame itself is ready sooner (include/umbra/network/discovery/cluster.h).

What penumbra does. Someone has to split the frames, give them to the
machines that are free, and act when a machine fails. penumbra does this
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md):

1. A user submits a job: a scene, and which of its frames to render.
2. penumbra splits the job into tasks of a few frames each. A task is one run
   of ``umbra render --frames=a..b``, in a run directory of its own.
3. The tasks wait in a queue, first in, first out.
4. Each free machine takes the next task, and renders it.
5. The number that umbra exits with says what becomes of the task: it is
   done, it goes back into the queue, or it failed.
6. A second job may denoise the frames once the render job completed. Its one
   task runs ``umbra denoise`` (penumbra.models). A third may then encode
   their movies, with ``umbra encode``.

The programs. penumbra is one Python package, and one command with several
parts. They run on different machines, and talk over HTTP:

    a user's machine      the engine's machine     each host
    ┌─────────────────┐   ┌─────────────────┐   ┌────────────────┐
    │ penumbra render │──▶│ penumbra engine │◀──│ penumbra agent │
    │ status, log, …  │   │ queue, history  │   │       │        │
    └─────────────────┘   └─────────────────┘   │       ▼        │
                                                │  umbra render  │
                                                └────────────────┘

An arrow goes from the program that calls to the one that answers. The
engine never calls anyone. Each idea has a file that explains it in full:

- job, task and invocation: penumbra.models;
- the engine: penumbra.engine;
- the host and the queue: penumbra.engine.farm;
- the agent, and how it keeps two hosts off one task: penumbra.agent.agent;
- umbra's exit statuses: penumbra.exit_status;
- how a job that stopped goes on: penumbra.commands.run_directory;
- the secret that the programs share: penumbra.token.

Why only umbra. penumbra runs no other program. A farm manager for any
program has to be told, for each, what its exit statuses mean, how to stop it
without losing work, and how to go on later. penumbra knows this of umbra
(docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md), so
nobody has to say it, and nobody can say it wrong.

The version. penumbra is released together with umbra. __version__ is
umbra's version. __commit__ is the full name of the git commit that penumbra
is built from, as umbra names its own (include/umbra/base/core/build.h).
forge/penumbra.py writes it into the copy that it packs for a release. In the
source tree it is "unknown". ``penumbra render`` refuses an image that holds
umbra of another version or commit.

The image. The engine and the agents run from one image, penumbra's, which a
release tags with its version: ``ghcr.io/sergioffpc/penumbra:<version>``.
IMAGE_REPOSITORY is the part before the ``:``. An agent runs the image of the
engine's version (penumbra.agent.upgrade).
"""

__version__ = "0.6.1"
__commit__ = "unknown"
IMAGE_REPOSITORY = "ghcr.io/sergioffpc/penumbra"


def image() -> str:
    """Returns penumbra's image of this version."""
    return f"{IMAGE_REPOSITORY}:{__version__}"
