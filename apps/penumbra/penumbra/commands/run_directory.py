# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""What a task's run directory says of the task
(docs/adr/0056-a-tasks-run-directory-decides-its-state.md).

umbra decides what a run does by what its run directory holds
(resume::ClassifyRunDirectory, which penumbra, in Python, reads the same way
rather than calls): missing or
empty, it starts; holding a checkpoint, it resumes; holding anything else,
it is refused
(docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md). A task
can tell more, since its frames are known, and umbra writes each
frame's ``stats.<frame>.json`` once all its products are written, whole: a
run directory with no checkpoint and a stats file for every frame of the
task holds a task that completed.

| The run directory holds | The task |
| --- | --- |
| no checkpoint, and a stats file for every frame | completed: not queued |
| a checkpoint | queued, and resumes |
| nothing, or does not exist | queued, and starts |
| anything else | refused, with the job |
"""

from collections.abc import Sequence
import enum
import pathlib

from penumbra import frames as frames_module

# The file of a run's checkpoint, as umbra names it.
CHECKPOINT = "checkpoint"


class TaskStart(enum.StrEnum):
    """What a task's run directory decides."""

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
