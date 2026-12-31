# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra denoise`` checks a denoise job, then queues it.

The problem. A render job leaves frames with their noise. ``umbra denoise``
takes the noise out of the frames on disk, so it has to run once every frame
is rendered, and the render job may end hours after it is submitted. The user
would have to wait for it, and submit the denoise then.

The solution. A denoise is a job of its own, which may follow the render job
with --after
(docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).
Its one task waits until that job completed, and a host then runs
``umbra denoise`` on the job's scene, settings and root (penumbra.models). A
render job that is stopped stops the denoise job, and one that fails fails
it. Without --after, the job may run at once, on the frames that are on disk.

The user gives a scene, and the options of ``umbra denoise`` that say which
frames to denoise: --render-settings, --root, --frames and --overwrite.
--devices says on which kind of device, ``all,cpu``, the default, or
``all,gpu``, as for ``penumbra render``. The command then takes these steps:

1. **Mounts.** It refuses a scene or a root outside the farm's mounts.
2. **Image.** It downloads the image of umbra, the farm's current one or that
   of --image, and finds its digest, as ``penumbra render`` does.
3. **Dry run.** It runs ``umbra denoise --dry-run`` in the image, with the
   job's options. umbra checks the scene's products and their vars, and reads
   no frame, so the job can be checked before its frames are rendered
   (apps/umbra/README.md, "Checking a denoise without denoising"). If umbra
   refuses, the command ends with umbra's message. The line also names
   umbra's build, which has to be penumbra's own.
4. **Queue.** It sends the job to the engine. The engine refuses an --after
   that it does not know, a job of another scene, settings or root, and a job
   that ended without completing.

With --wait, the command then waits until the job has finished, and exits as
``penumbra render --wait`` does: 0 when the denoise completed, 75 when it was
stopped, and 1 when it failed. A job that is refused exits with 2.
"""

import argparse
from collections.abc import Callable
import getpass
import os

from penumbra import frames
from penumbra import models
from penumbra.commands import common
from penumbra.commands import render


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``denoise`` to penumbra's commands."""
    parser = commands.add_parser(
        "denoise",
        help="check a denoise job and queue it, after another job",
        description="Checks a job with umbra denoise --dry-run in its image,"
        " and queues it. With --after, it waits until that job completed.",
    )
    parser.add_argument("scene", help="the scene's USD file")
    parser.add_argument(
        "--after",
        type=int,
        metavar="JOB",
        help="the job to follow: the denoise waits until it completed",
    )
    parser.add_argument(
        "--frames",
        metavar="START..END",
        help="the time codes to denoise (default: every frame on disk)",
    )
    parser.add_argument(
        "--render-settings",
        metavar="NAME",
        help="the name of the RenderSettings prim (default: the stage's)",
    )
    parser.add_argument(
        "--devices",
        type=render.device_kind,
        default="all,cpu",
        metavar="all,cpu|all,gpu",
        help="the kind of device to denoise on (default: all,cpu)",
    )
    parser.add_argument(
        "--root",
        help="the directory of the run directories (default: output)",
    )
    parser.add_argument(
        "--overwrite",
        action="store_true",
        help="denoise again the frames that have the layer umbraDenoise",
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
    parser.set_defaults(run=lambda arguments: common.run(denoise, arguments))


def denoise_arguments(
    arguments: argparse.Namespace, scene: str, root: str
) -> list[str]:
    """Returns the arguments of umbra that the job's task runs."""
    return frames.denoise_arguments(
        scene,
        root,
        arguments.render_settings,
        arguments.devices,
        arguments.frames,
        arguments.overwrite,
    )


def denoise(arguments: argparse.Namespace) -> int:
    """Checks and queues a denoise job. With --wait, waits for it too."""
    return queue(
        arguments,
        denoise_arguments,
        kind=models.JobKind.DENOISE,
        device_kind=arguments.devices,
        frames=arguments.frames,
        overwrite=arguments.overwrite,
    )


def queue(
    arguments: argparse.Namespace,
    command_of: Callable[[argparse.Namespace, str, str], list[str]],
    **options: object,
) -> int:
    """Checks and queues a job of one task, and waits for it with --wait.

    The steps are those of the docstring above, for a denoise job and for an
    encode job (penumbra.commands.encode).

    Args:
        arguments: The command's arguments: the scene, --after,
            --render-settings, --root, --image, --name and --wait.
        command_of: Returns the arguments of umbra that the job's task runs,
            from the command's arguments, the scene and the root, both
            absolute. The dry run gives them with --dry-run.
        **options: The fields of the job's submission that its kind adds.
    """
    engine = common.client(arguments)
    podman = getattr(arguments, "podman", None) or render.LocalPodman()
    farm = engine.farm()
    scene = os.path.abspath(arguments.scene)
    root = os.path.abspath(arguments.root or "output")
    render.check_mounts(scene, root, farm.mounts)
    image = podman.resolve(arguments.image or farm.image)
    command = command_of(arguments, scene, root)
    checked = podman.dry_run(
        image, [command[0], "--dry-run", *command[1:]], farm.mounts
    )
    if checked.returncode != 0:
        raise common.CommandError(
            common.EXIT_USAGE,
            "umbra refuses the job: " + checked.stderr.strip(),
        )
    resolved = render.read_dry_run(checked.stdout)
    job = engine.submit(
        models.JobSubmission(
            after=arguments.after,
            name=arguments.name
            or f"{resolved["scene"]}/{resolved["settings"]}",
            user=os.environ.get("USER") or getpass.getuser(),
            scene=scene,
            settings=arguments.render_settings,
            root=root,
            image=image,
            **options,
        )
    )
    print(
        f"job {job.id} queued"
        + ("" if job.after is None else f", after job {job.after}")
    )
    if not arguments.wait:
        return common.EXIT_SUCCESS
    return render.wait(engine, job.id, getattr(arguments, "poll", render.POLL))
