# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A task's run directory decides whether the task is queued
(docs/adr/0056-a-tasks-run-directory-decides-its-state.md).

umbra decides what a run does by what its run directory holds
(docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md). A
missing or empty run directory starts the run. A checkpoint resumes it.
Anything else refuses it. umbra's directory::ClassifyRunDirectory owns this
rule. penumbra reads the directory the same way, in Python.

A task tells more, since its frames are known. umbra writes each frame's
``stats.<frame>.json`` once every product of the frame is written whole. A
run directory with no checkpoint and a stats file for every frame of the
task holds a completed task.

Each content of the run directory decides the task:

- no checkpoint, and a stats file for every frame: completed, not queued;
- a checkpoint: queued, and resumes;
- nothing, or no run directory at all: queued, and starts;
- anything else: refused, with the job.
"""

from collections.abc import Sequence
import enum
import pathlib

from penumbra import frames as frames_module

# The file of a run's checkpoint, as umbra names it.
CHECKPOINT = "checkpoint"


class TaskStart(enum.StrEnum):
    """What a task's run directory decides for the task."""

    COMPLETED = "completed"
    RESUMES = "resumes"
    STARTS = "starts"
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
    if (directory / CHECKPOINT).is_file():
        return TaskStart.RESUMES
    if not any(directory.iterdir()):
        return TaskStart.STARTS
    if all(
        (directory / frames_module.stats_file(time_code)).is_file()
        for time_code in time_codes
    ):
        return TaskStart.COMPLETED
    return TaskStart.REFUSED
