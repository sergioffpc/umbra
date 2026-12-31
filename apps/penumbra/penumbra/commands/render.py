# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra render`` checks a job, then queues it, or resumes it.

The problem. A job may wait for hours before a host takes it. If its scene has
a mistake, such as a wrong name of the render settings, the user would hear of
it only then. So the command checks everything that it can on the user's own
machine, before it queues the job.

The user gives a scene, and the options of ``umbra render`` that say which
frames to render and where to write them: --frames, --step,
--render-settings and --root. --devices says on which kind of device, with
``all,cpu``, the default, or ``all,gpu``. The command then takes these steps:

1. **Mounts.** It refuses a scene or a root outside the farm's mounts, the
   shared directories. The hosts would not find it at the same path.
2. **Image.** It downloads the image of umbra, the farm's current one or that
   of --image, and finds its digest. A tag such as ``:0.6.1`` may name another
   image tomorrow. A digest is computed from the contents, so it always names
   the same one. Every invocation of the job runs that digest, so a task that
   was suspended goes on with the umbra that began it
   (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
3. **Dry run.** It runs ``umbra render --dry-run`` in the image. umbra makes
   its checks, renders nothing, and prints one line with what it would render
   (apps/umbra/commands/render.h): the scene's and the settings' names, the
   parent of the run directories, the frames, and the kind of device of each
   checkpoint in the run directories. If umbra refuses, the
   command ends with umbra's message. The line also names umbra's version and
   commit. They have to be penumbra's own, since another build may mean
   something else by the same line.
4. **Tasks.** It splits the frames into tasks of --chunk frames, and names
   each as umbra names its run directory (penumbra.frames).
5. **Run directories.** It looks at the run directory of each task
   (penumbra.commands.run_directory). Completed tasks are left out. If a run
   directory refuses its task, or holds work of the other kind of device, the
   whole job is refused, and the message names each such directory.
6. **Queue.** It sends the job to the engine. The engine refuses it if one of
   its run directories belongs to a job still in the queue.

Rendering a job again, with the same options and --chunk, resumes it. The
options give the same run directories, and step 5 finds what each one holds.

With --wait, the command then waits until the job has finished, and exits as
``umbra render`` would (penumbra.exit_status):

- 0 when every task completed;
- 75 when the job was stopped;
- 1 when a task failed or was cancelled.

A job that is refused exits with 2, with --wait or without. An image that
cannot be downloaded, or an engine that cannot be reached, exits with 1.
"""

import argparse
from collections.abc import Sequence
import getpass
import json
import os
import pathlib
import subprocess
import time

import penumbra
from penumbra import exit_status
from penumbra import frames as frames_module
from penumbra import models
from penumbra.agent import podman as podman_module
from penumbra.commands import common
from penumbra.commands import run_directory

# How often --wait asks the engine for the job's state, in seconds.
POLL = 2.0


class LocalPodman:
    """podman on the submitting machine.

    It resolves the job's image and runs the job's dry-run.
    """

    def __init__(self, program: str = "podman"):
        self._program = program

    def _run(self, *arguments: str) -> subprocess.CompletedProcess[str]:
        """Runs podman to its end, and returns its output and exit status.

        Raises:
            common.CommandError: There is no podman to run.
        """
        try:
            return subprocess.run(
                [self._program, *arguments],
                capture_output=True,
                text=True,
                check=False,
            )
        except OSError as error:
            raise common.CommandError(
                common.EXIT_FAILURE, f"cannot run podman: {error.strerror}"
            ) from error

    def resolve(self, image: str) -> str:
        """Pulls an image and returns it by digest.

        Returns:
            The image as <repository>@sha256:<digest>. An image that was
            pushed to several repositories has a digest in each. The method
            prefers that of the repository the user named.

        Raises:
            common.CommandError: The image cannot be pulled, or has no
                digest.
        """
        pulled = self._run("pull", "--quiet", image)
        if pulled.returncode != 0:
            raise common.CommandError(
                common.EXIT_FAILURE,
                f"cannot pull {image}: {pulled.stderr.strip()}",
            )
        inspected = self._run("image", "inspect", "--format=json", image)
        digests = []
        if inspected.returncode == 0:
            for entry in json.loads(inspected.stdout or "[]"):
                digests += entry.get("RepoDigests") or []
        repository = podman_module.repository_of(image)
        for digest in digests:
            if podman_module.repository_of(digest) == repository:
                return digest
        if digests:
            return digests[0]
        raise common.CommandError(
            common.EXIT_FAILURE, f"{image} has no digest: push it to a registry"
        )

    def dry_run(
        self, image: str, arguments: Sequence[str], mounts: Sequence[str]
    ) -> subprocess.CompletedProcess[str]:
        """Runs umbra in the image, in a container as a task's would be.

        The container has the farm's mounts at the same paths, and the
        machine's network and name. It has no GPU, since a dry run renders
        nothing.

        Args:
            image: The image.
            arguments: The arguments of umbra.
            mounts: The farm's mounts.

        Returns:
            How podman ended. Its exit status is umbra's, unless podman could
            not run the container.
        """
        return self._run(
            "run",
            "--rm",
            "--network=host",
            "--uts=host",
            "--user=0:0",
            *(f"--volume={mount}:{mount}" for mount in mounts),
            image,
            *arguments,
        )


def add_parser(commands: argparse._SubParsersAction) -> None:
    """Adds ``render`` to penumbra's commands."""
    parser = commands.add_parser(
        "render",
        help="check a job and queue it, or resume it",
        description="Checks a job with umbra render --dry-run in its image,"
        " splits its frames into tasks, reads each task's run directory,"
        " and queues the tasks that did not complete.",
    )
    parser.add_argument("scene", help="the scene's USD file")
    parser.add_argument(
        "--frames",
        metavar="START..END",
        help="the time codes to render (default: the stage's)",
    )
    parser.add_argument(
        "--step", help="the time codes between two frames (default: 1)"
    )
    parser.add_argument(
        "--render-settings",
        metavar="NAME",
        help="the name of the RenderSettings prim (default: the stage's)",
    )
    parser.add_argument(
        "--devices",
        type=device_kind,
        default="all,cpu",
        metavar="all,cpu|all,gpu",
        help="the kind of device to render on (default: all,cpu)",
    )
    parser.add_argument(
        "--root",
        help="the directory of the run directories (default: output)",
    )
    parser.add_argument(
        "--chunk",
        type=chunk_size,
        default=1,
        metavar="N",
        help="the frames of a task (default: 1)",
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
        help="wait for the job and exit as umbra render would",
    )
    common.add_engine_options(parser)
    parser.set_defaults(run=lambda arguments: common.run(render, arguments))


def device_kind(text: str) -> models.DeviceKind:
    """Reads --devices: ``all,cpu`` or ``all,gpu``.

    umbra takes other values, such as ``gpu0``. They name devices of one
    machine, and a job runs on any host.
    """
    for kind in models.DeviceKind:
        if text == f"all,{kind}":
            return kind
    raise argparse.ArgumentTypeError(
        f"a job renders on all the devices of one kind, not on '{text}':"
        " write all,cpu or all,gpu"
    )


def chunk_size(text: str) -> int:
    """Reads --chunk, a count of frames above 0."""
    if not text.isdigit() or int(text) < 1:
        raise argparse.ArgumentTypeError(
            f"--chunk needs a count of frames above 0, not '{text}'"
        )
    return int(text)


def inside(path: str, mounts: Sequence[str]) -> bool:
    """Returns whether an absolute path is inside one of the mounts."""
    return any(
        pathlib.PurePosixPath(path).is_relative_to(mount) for mount in mounts
    )


def check_mounts(scene: str, root: str, mounts: Sequence[str]) -> None:
    """Refuses a scene or a root outside the farm's mounts."""
    for what, path in (("scene", scene), ("root", root)):
        if not inside(path, mounts):
            raise common.CommandError(
                common.EXIT_USAGE,
                f"the {what} '{path}' is outside the farm's mounts ("
                + ", ".join(f"'{mount}'" for mount in mounts)
                + "): the hosts would not see it",
            )


def dry_run_arguments(
    arguments: argparse.Namespace, scene: str, root: str
) -> list[str]:
    """Returns the arguments of ``umbra render --dry-run`` of a job."""
    command = ["render", "--dry-run"]
    for option in ("frames", "step", "render-settings"):
        value = getattr(arguments, option.replace("-", "_"))
        if value is not None:
            command.append(f"--{option}={value}")
    command.append(f"--devices=all,{arguments.devices}")
    return [*command, f"--root={root}", scene]


def read_dry_run(stdout: str) -> dict:
    """Returns the line that ``umbra render --dry-run`` printed, as an object.

    apps/umbra/README.md, "Checking a render without rendering it", describes
    the line. Its version and commit have to be penumbra's own.

    Raises:
        common.CommandError: The line names no build, or another build
            than penumbra's.
    """
    resolved = json.loads(stdout)
    if not isinstance(resolved, dict):
        resolved = {}
    version, commit = resolved.get("version"), resolved.get("commit")
    if not isinstance(version, str) or not isinstance(commit, str):
        raise common.CommandError(
            common.EXIT_USAGE,
            "the job's image prints a dry-run that names no build: render"
            " it with an image of penumbra's release",
        )
    if (version, commit) != (penumbra.__version__, penumbra.__commit__):
        raise common.CommandError(
            common.EXIT_USAGE,
            f"the job's image holds umbra {version} built from {commit}, and"
            f" this is penumbra {penumbra.__version__} built from"
            f" {penumbra.__commit__}: the job's image must hold penumbra's"
            " release",
        )
    return resolved


def tasks_of(
    resolved: dict, step: float, chunk: int
) -> list[tuple[models.TaskSubmission, list[float]]]:
    """Returns a job's tasks, each with its time codes, from its dry run.

    Args:
        resolved: The object of the dry run's line.
        step: The time codes between two frames.
        chunk: The frames of a task.

    Raises:
        common.CommandError: The scene has no animation. It renders one image,
            at what USD calls the default time, and has no frames to split.
    """
    time_codes = resolved["frames"]
    if not time_codes or any(code is None for code in time_codes):
        raise common.CommandError(
            common.EXIT_USAGE,
            "the stage renders its default time alone, which is no frames to"
            " split into tasks: render it with umbra render",
        )
    tasks = []
    for task_time_codes in frames_module.chunks(
        [float(c) for c in time_codes], chunk
    ):
        name = frames_module.frames_name(
            task_time_codes[0], task_time_codes[-1], step
        )
        task = models.TaskSubmission(
            name=name,
            first=task_time_codes[0],
            last=task_time_codes[-1],
            step=step,
            directory=str(pathlib.PurePosixPath(resolved["directory"]) / name),
        )
        tasks.append((task, task_time_codes))
    return tasks


def classify(
    tasks: list[tuple[models.TaskSubmission, list[float]]],
) -> tuple[list[models.TaskSubmission], int, int]:
    """Reads each task's run directory, and sorts out the tasks to queue.

    Args:
        tasks: The tasks of the job, each with its time codes.

    Returns:
        The tasks to queue, how many of them resume, and how many tasks
        completed already.

    Raises:
        common.CommandError: A run directory refuses its task. The
            message names each such directory.
    """
    queued, resumes, completed, refused = [], 0, 0, []
    for task, task_time_codes in tasks:
        start = run_directory.classify(
            pathlib.Path(task.directory), task_time_codes
        )
        if start == run_directory.TaskStart.REFUSED:
            refused.append(task.directory)
        elif start == run_directory.TaskStart.COMPLETED:
            completed += 1
        else:
            queued.append(task)
            resumes += start == run_directory.TaskStart.RESUMES
    if refused:
        raise common.CommandError(
            common.EXIT_USAGE,
            "the job is refused: "
            + "; ".join(
                f"the run directory '{directory}' holds files and no"
                f" checkpoint, nor a stats file for each of its frames:"
                f" remove '{directory}' to render the task again"
                for directory in refused
            ),
        )
    return queued, resumes, completed


def check_kind(
    tasks: list[tuple[models.TaskSubmission, list[float]]],
    checkpoints: dict[str, str | None],
    kind: models.DeviceKind,
) -> None:
    """Refuses a job whose run directories hold work of the other kind.

    A checkpoint whose kind umbra could not read does not refuse the job. umbra
    says what is wrong with it when the task runs.

    Args:
        tasks: The tasks of the job, each with its time codes.
        checkpoints: The kind of each checkpoint, by the name of its run
            directory, from the dry run.
        kind: The kind of the job.

    Raises:
        common.CommandError: Some run directory holds such work. The message
            names each one, its kind, and how to go on.
    """
    other = next(one for one in models.DeviceKind if one != kind)
    refused = [
        task.directory
        for task, _ in tasks
        if checkpoints.get(task.name) == other
        or other in run_directory.frame_kinds(pathlib.Path(task.directory))
    ]
    if refused:
        raise common.CommandError(
            common.EXIT_USAGE,
            f"the job is refused, since it renders on {kind.upper()} devices: "
            + "; ".join(
                f"the run directory '{directory}' holds work of"
                f" {other.upper()} devices"
                for directory in refused
            )
            + f". Go on with --devices=all,{other}, or render into another"
            " --root",
        )


def render(arguments: argparse.Namespace) -> int:
    """Checks and queues a job. With --wait, waits for it too."""
    engine = common.client(arguments)
    podman = getattr(arguments, "podman", None) or LocalPodman()
    farm = engine.farm()
    scene = os.path.abspath(arguments.scene)
    root = os.path.abspath(arguments.root or "output")
    check_mounts(scene, root, farm.mounts)
    image = podman.resolve(arguments.image or farm.image)
    checked = podman.dry_run(
        image, dry_run_arguments(arguments, scene, root), farm.mounts
    )
    if checked.returncode != 0:
        raise common.CommandError(
            common.EXIT_USAGE,
            "umbra refuses the job: " + checked.stderr.strip(),
        )
    resolved = read_dry_run(checked.stdout)
    step = float(arguments.step) if arguments.step else 1.0
    tasks = tasks_of(resolved, step, arguments.chunk)
    queued, resumes, completed = classify(tasks)
    check_kind(tasks, resolved["checkpoints"], arguments.devices)
    if not queued:
        print(f"every task completed already ({completed}): nothing to render")
        return common.EXIT_SUCCESS
    job = engine.submit(
        models.JobSubmission(
            name=arguments.name
            or f"{resolved["scene"]}/{resolved["settings"]}",
            user=os.environ.get("USER") or getpass.getuser(),
            scene=scene,
            settings=arguments.render_settings,
            root=root,
            image=image,
            device_kind=arguments.devices,
            tasks=queued,
        )
    )
    print(
        f"job {job.id} queued: {len(queued)} tasks"
        + (f", {resumes} resuming" if resumes else "")
        + (f", {completed} completed already" if completed else "")
    )
    if not arguments.wait:
        return common.EXIT_SUCCESS
    return wait(engine, job.id, getattr(arguments, "poll", POLL))


def wait(engine, job: int, poll: float) -> int:
    """Waits for a job to finish, and returns the exit status for it.

    Args:
        engine: The engine's client.
        job: The job's id.
        poll: How often to ask the engine, in seconds.
    """
    while True:
        state = engine.job(job).state
        if state == models.JobState.COMPLETED:
            return common.EXIT_SUCCESS
        if state == models.JobState.STOPPED:
            return exit_status.SUSPENDED
        if state == models.JobState.FAILED:
            return common.EXIT_FAILURE
        time.sleep(poll)
