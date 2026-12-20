# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Time codes as umbra writes them, and the command line of a task's run.

umbra names a run directory after its frames: ``<first>-<last>``, then
``x<step>`` when the step is not 1
(include/umbra/coordinator/directory/run_directory.h). Each time code is in
fixed notation, the shortest decimal that reads back to the same double:
``1``, ``2.5``, ``-5``. penumbra names its tasks, and so their run
directories, the same way. A task's run directory is then the one
``umbra render`` writes into.

umbra's frame files carry the frame's number
(include/umbra/contract/product/outputs.h). The number is the whole part
padded to four digits, then the fraction as the shortest text gives it:
``0001``, ``0012.5``. The stats files, ``stats.<frame>.json``, carry it too.
A stats file says that its frame was written in full
(docs/adr/0056-a-tasks-run-directory-decides-its-state.md).
"""

from collections.abc import Sequence
import decimal
import math


def time_code_text(time_code: float) -> str:
    """Returns a time code as umbra writes it in a run directory's name.

    Args:
        time_code: The time code.

    Returns:
        The time code's shortest round-trip decimal in fixed notation:
        ``1``, ``2.5``, ``0.1``. Negative zero gives ``0``.
    """
    if time_code == 0:
        return "0"
    if float(time_code).is_integer():
        return str(int(time_code))
    return format(decimal.Decimal(repr(float(time_code))), "f")


def frames_name(first: float, last: float, step: float) -> str:
    """Returns the name umbra gives the run directory of a run of frames.

    Args:
        first: The first time code.
        last: The last time code.
        step: The time codes between two frames.

    Returns:
        ``<first>-<last>``, then ``x<step>`` when step is not 1.
    """
    name = f"{time_code_text(first)}-{time_code_text(last)}"
    if step != 1:
        name += f"x{time_code_text(step)}"
    return name


def frame_number(time_code: float) -> str:
    """Returns a frame's number as umbra's file names hold it.

    Args:
        time_code: The frame's time code.

    Returns:
        The whole part, padded to 4 digits, then the fraction as the
        shortest text gives it: ``0001``, ``0012.5``, ``-005``.
    """
    text = time_code_text(time_code)
    point = text.find(".")
    fraction = "" if point < 0 else text[point:]
    return f"{math.trunc(time_code):04d}{fraction}"


def stats_file(time_code: float | None) -> str:
    """Returns the name of the stats file umbra writes for a frame.

    Args:
        time_code: The frame's time code; None for the default time.
    """
    if time_code is None:
        return "stats.json"
    return f"stats.{frame_number(time_code)}.json"


def render_arguments(
    scene: str,
    root: str,
    settings: str | None,
    first: float,
    last: float,
    step: float,
) -> list[str]:
    """Returns the arguments of ``umbra`` that render a task.

    Args:
        scene: The path of the scene's USD file.
        root: The root of the run directories.
        settings: The name of the RenderSettings prim of --render-settings,
            if any.
        first: The task's first time code.
        last: The task's last time code.
        step: The time codes between two frames.

    Returns:
        ``render --frames=<first>..<last> [--step=<step>]
        [--render-settings=...]
        --root=<root> <scene>``.
    """
    arguments: list[str] = [
        "render",
        f"--frames={time_code_text(first)}..{time_code_text(last)}",
    ]
    if step != 1:
        arguments.append(f"--step={time_code_text(step)}")
    if settings:
        arguments.append(f"--render-settings={settings}")
    arguments += [f"--root={root}", scene]
    return arguments


def chunks(time_codes: Sequence[float], size: int) -> list[list[float]]:
    """Splits frames, in their order, into chunks of consecutive frames.

    Args:
        time_codes: The time codes of a job.
        size: The frames of a chunk, above 0. The last chunk may hold
            fewer.

    Returns:
        The chunks, each a list of time codes.
    """
    return [
        list(time_codes[i : i + size]) for i in range(0, len(time_codes), size)
    ]
