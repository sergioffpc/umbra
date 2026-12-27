# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""How a task's run directory decides whether the task is queued. This file owns
that rule (docs/adr/0056-a-tasks-run-directory-decides-its-state.md).

The problem. A job of 240 frames stopped halfway: some tasks are done, one
was suspended, and the others never started. The user renders the job again,
to finish it. penumbra has to leave out what is done, and lose nothing. The
engine may have forgotten the job by now, or files may have been deleted
since. So the engine's memory cannot answer. What is on the disk can.

What umbra leaves there. Each task is a run of umbra with a run directory of
its own (include/umbra/coordinator/directory/run_directory.h). The run writes
into it:

- the images of each frame, and after them the frame's
  ``stats.<frame>.json``. So a stats file says that its frame is complete;
- a checkpoint of each frame that is not finished, from which umbra can go on:
  ``checkpoint.<frame>``, numbered as the stats files are, or ``checkpoint``
  for the scene's default time. umbra deletes it once the frame is finished.

The rule. The first line that holds decides:

    the run directory                        the task
    ──────────────────────────────────────   ───────────────────────────────
    does not exist                           starts
    has a checkpoint of any frame            resumes
    is empty                                 starts
    has a stats file for every frame         is completed, and is not queued
    has anything else, or is a plain file    is refused, and the job with it

umbra has the same rule, but for the fourth line. It refuses a directory with
files and no checkpoint, since it cannot tell whether the run in it
completed. penumbra can: it knows the frames of the task, and looks for the
stats file of each.

Why a refusal. The last line holds, for example, for a run that was killed
before its first checkpoint, or for files that a user put there. To render
over them could destroy someone's work. So penumbra names the directory, and
the user decides whether to remove it.

The kind of device. A job renders on CPUs or on GPUs. A run directory with
work of the other kind refuses the job too, also when its task is completed.
The two kinds do not render quite alike, so an animation of both could flicker
(docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md). Two files tell the
kind of what is there:

- a stats file names the devices that rendered its frame, each with its kind
  (apps/umbra/diagnostics.md), and frame_kinds reads it;
- a checkpoint holds the kind of its run. Only umbra reads a checkpoint, so its
  dry run gives the kind (penumbra.commands.render).
"""

from collections.abc import Sequence
import enum
import json
import pathlib
import re

from penumbra import frames as frames_module
from penumbra import models

# The file of the checkpoint of a frame, as umbra names it: "checkpoint" at the
# default time, or else "checkpoint.0012" and "checkpoint.12.5". umbra writes a
# checkpoint as "checkpoint.0012.tmp" until it is whole, which does not count.
CHECKPOINT = re.compile(r"checkpoint(\.-?\d+(\.\d+)?)?")


class TaskStart(enum.StrEnum):
    """What a task's run directory decides for the task."""

    # Every frame is there. The task is not queued.
    COMPLETED = "completed"
    # The task is queued, and goes on from its checkpoints.
    RESUMES = "resumes"
    # The task is queued, and renders from its first frame.
    STARTS = "starts"
    # The task is not queued, nor is the rest of its job.
    REFUSED = "refused"


def classify(directory: pathlib.Path, time_codes: Sequence[float]) -> TaskStart:
    """Returns what a task's run directory decides.

    Args:
        directory: The task's run directory.
        time_codes: The time codes of the task's frames.
    """
    if not directory.exists():
        return TaskStart.STARTS
    if not directory.is_dir():
        return TaskStart.REFUSED
    if any(
        CHECKPOINT.fullmatch(entry.name) and entry.is_file()
        for entry in directory.iterdir()
    ):
        return TaskStart.RESUMES
    if not any(directory.iterdir()):
        return TaskStart.STARTS
    if all(
        (directory / frames_module.stats_file(time_code)).is_file()
        for time_code in time_codes
    ):
        return TaskStart.COMPLETED
    return TaskStart.REFUSED


def frame_kinds(directory: pathlib.Path) -> set[models.DeviceKind]:
    """Returns the kinds of device that rendered the frames of a run directory.

    A stats file that cannot be read, or that names no kind, gives none.

    Args:
        directory: The run directory, which may be missing.
    """
    kinds: set[models.DeviceKind] = set()
    for path in directory.glob("stats*.json"):
        try:
            stats = json.loads(path.read_text(encoding="utf-8"))
            kinds |= {
                models.DeviceKind(device["kind"])
                for node in stats["render_nodes"]
                for device in node["devices"]
            }
        except (OSError, ValueError, KeyError, TypeError):
            continue
    return kinds
