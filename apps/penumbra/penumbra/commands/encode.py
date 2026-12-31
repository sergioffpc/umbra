# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra encode`` checks an encode job, then queues it.

The problem. ``umbra encode`` makes a movie of each product from the frames on
disk, so it has to run once every frame is rendered, and denoised when the
movie is to show the denoised frames. The jobs that render and denoise them may
end hours after they are submitted. The user would have to wait for them, and
submit the encode then.

The solution. An encode is a job of its own, which may follow the job whose
frames it encodes with --after, as a denoise job follows a render job
(docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md). Its one
task waits until that job completed, and a host then runs ``umbra encode`` on
the job's scene, settings and root (penumbra.models). A job followed that is
stopped stops the encode job, and one that fails fails it. Without --after,
the job may run at once, on the frames that are on disk.

The user gives a scene, and the options of ``umbra encode``:
--render-settings, --root, --layer and --overwrite. ``umbra encode`` encodes on
the CPU, so the job is a CPU job, and takes no --devices
(docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md). The command then
takes the steps of ``penumbra denoise`` (penumbra.commands.denoise): it refuses
a scene or a root outside the farm's mounts, resolves the image, runs ``umbra
encode --dry-run`` in it, and sends the job to the engine. The dry run reads no
frame, so the job can be checked before its frames are rendered. It refuses a
movie that exists, unless --overwrite is given
(apps/umbra/README.md, "Checking an encode without encoding"). If umbra
refuses, the command ends with umbra's message.

Each movie has one name, so a task that goes on after a stop or a failure
would find the movies of its first invocation. Its later invocations give
``--overwrite``, and encode every movie again
(docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md).

With --wait, the command then waits until the job has finished, and exits as
``penumbra render --wait`` does: 0 when the encode completed, 75 when it was
stopped, and 1 when it failed. A job that is refused exits with 2.
"""

import argparse

from penumbra import frames
from penumbra import models
from penumbra.commands import common
from penumbra.commands import denoise


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``encode`` to penumbra's commands."""
    parser = commands.add_parser(
        "encode",
        help="check an encode job and queue it, after another job",
        description="Checks a job with umbra encode --dry-run in its image,"
        " and queues it. With --after, it waits until that job completed.",
    )
    parser.add_argument("scene", help="the scene's USD file")
    parser.add_argument(
        "--after",
        type=int,
        metavar="JOB",
        help="the job to follow: the encode waits until it completed",
    )
    parser.add_argument(
        "--render-settings",
        metavar="NAME",
        help="the name of the RenderSettings prim (default: the stage's)",
    )
    parser.add_argument(
        "--root",
        help="the directory of the run directories (default: output)",
    )
    parser.add_argument(
        "--layer",
        metavar="NAME",
        help="the layer that the movies show (default: umbra encode's choice)",
    )
    parser.add_argument(
        "--overwrite",
        action="store_true",
        help="replace the movies that exist",
    )
    parser.add_argument(
        "--image",
        metavar="REF",
        help="umbra's image (default: the farm's current one)",
    )
    parser.add_argument(
        "--name", help="the job's name (default: <scene>/<settings>)"
    )
    parser.add_argument(
        "--wait",
        action="store_true",
        help="wait for the job and exit as penumbra render --wait does",
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(encode, arguments))


def encode_arguments(
    arguments: argparse.Namespace, scene: str, root: str
) -> list[str]:
    """Returns the arguments of umbra that the job's first invocation runs."""
    return frames.encode_arguments(
        scene,
        root,
        arguments.render_settings,
        arguments.layer,
        arguments.overwrite,
    )


def encode(arguments: argparse.Namespace) -> int:
    """Checks and queues an encode job. With --wait, waits for it too."""
    if arguments.layer == "":
        raise common.CommandError(
            common.EXIT_USAGE, "--layer needs the name of a layer"
        )
    return denoise.queue(
        arguments,
        encode_arguments,
        kind=models.JobKind.ENCODE,
        device_kind=models.DeviceKind.CPU,
        overwrite=arguments.overwrite,
        layer=arguments.layer,
    )
