# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""``penumbra render`` checks a job, then queues it, or resumes it.

The command line is ``penumbra render <scene> [--frames] [--step]
[--render-settings] [--root] [--chunk=N] [--image=<ref>] [--name] [--wait]``. It
takes the options of ``umbra render`` that choose a render's frames and
where they go. The command then takes these steps:

1. It refuses a scene or a root outside the farm's mounts. The hosts would
   not see them at the same paths.
2. It resolves the farm's current image, or --image, to its digest, and
   pulls it. Every invocation of the job runs that digest, its resumes
   included (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
3. It runs ``umbra render --dry-run`` in the image, with the farm's mounts.
   The dry-run checks the render as umbra would. Its line gives the scene,
   the settings, the parent of the run directories and the time codes.
   When umbra refuses the render, the command fails with umbra's message.
   It refuses a line of another build than penumbra's, whose fields may
   mean something else.
4. It splits the time codes into tasks of --chunk consecutive frames. Each
   task is named as umbra names its run directory: ``<a>-<b>`` or
   ``<a>-<b>x<step>``.
5. It reads each task's run directory (penumbra.commands.run_directory).
   Completed tasks are not queued. A run directory that refuses its task
   refuses the job, and the error names each such directory.
6. It submits the job to the engine. The engine refuses the job when its
   run directories belong to a job still in the queue.

With --wait, the command waits for the job and exits as ``umbra render``
would:

- 0 when every task completed;
- 75 when the job was stopped;
- 1 when a task failed;
- 2 when the job was refused.

Rendering a job again with the same options and chunk resumes it wherever
it stopped (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).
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
        """Runs podman."""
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
            The image as <repository>@sha256:<digest>. The method prefers a
            digest of the image's own repository.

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
        """Runs umbra in the image with arguments.

        The farm's mounts are at the same paths in the container.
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
    for option, attribute in (
        ("frames", "frames"),
        ("step", "step"),
        ("render-settings", "render_settings"),
    ):
        value = getattr(arguments, attribute)
        if value is not None:
            command.append(f"--{option}={value}")
    return [*command, f"--root={root}", scene]


def read_dry_run(stdout: str) -> dict:
    """Returns the line umbra render --dry-run printed, as an object.

    The line is read from penumbra's own release alone
    (apps/umbra/README.md, "Checking a render without rendering it"). It
    carries umbra's version and commit, which must be penumbra's.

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
    """Returns a job's tasks, each with its time codes, from its dry-run.

    Raises:
        common.CommandError: The stage renders its default time alone.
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
    """Reads each task's run directory.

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
    queued, resumes, completed = classify(
        tasks_of(resolved, step, arguments.chunk)
    )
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
    """Waits for a job to end, and returns umbra's exit status for it."""
    while True:
        state = engine.job(job).state
        if state == models.JobState.COMPLETED:
            return common.EXIT_SUCCESS
        if state == models.JobState.STOPPED:
            return exit_status.SUSPENDED
        if state == models.JobState.FAILED:
            return common.EXIT_FAILURE
        time.sleep(poll)
