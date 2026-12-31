# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The names of umbra's run directories and files, and a task's command.

A task's command. A task of a render job runs ``umbra render`` on its frames,
and the task of a denoise job runs ``umbra denoise`` on the frames of its job's
scene, settings and root (penumbra.models). A render and a denoise take the
job's kind of device, so that they run on every device of that kind on their
host. The task of an encode job runs ``umbra encode`` on the same frames, and
takes no device, since umbra encodes on the CPU.

The problem. penumbra has to find the files that umbra writes, without
asking umbra. It names a task before umbra renders it, and it looks for the
stats files of a run that ended. So this file writes the same names as umbra
does, letter by letter.

A run directory is named after the run's first and last frames, and after
the step when that is not 1 (umbra::coordinator::directory,
include/umbra/coordinator/directory/run_directory.h):

    frames 1 to 24                      1-24
    every second frame from 1 to 23     1-23x2
    frames 1 to 2.5, every half frame   1-2.5x0.5

A frame's time code is written with as few digits as still give the same
number back: 1, 2.5, -5. It is never written with an exponent, as in 1e20.

A stats file holds the figures of one frame, and is named after it:
``stats.0001.json`` for frame 1. The whole part of the number has at least 4
characters. So the files of frames 0 to 9999, sorted by name, are also in the
order of the frames (include/umbra/shared/product/outputs.h). umbra writes
the file once every image of the frame is written. So the file says that its
frame is complete (docs/adr/0056-a-tasks-run-directory-decides-its-state.md).
"""

from collections.abc import Sequence
import decimal


def time_code_text(time_code: float) -> str:
    """Returns a time code as umbra writes it in a run directory's name.

    Args:
        time_code: The time code.

    Returns:
        The shortest decimal that gives the same number back, without an
        exponent: ``1``, ``2.5``, ``0.1``. Negative zero gives ``0``.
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
        The whole part, filled with zeros to 4 characters, the sign among
        them, then the fraction: ``0001``, ``0012.5``, ``-005``. The sign
        stays when the whole part is 0: ``-000.5``.
    """
    whole, point, fraction = time_code_text(time_code).partition(".")
    return f"{whole.zfill(4)}{point}{fraction}"


def stats_file(time_code: float | None) -> str:
    """Returns the name of the stats file umbra writes for a frame.

    Args:
        time_code: The frame's time code. None is the default time, that of
            a scene without animation.
    """
    if time_code is None:
        return "stats.json"
    return f"stats.{frame_number(time_code)}.json"


def render_arguments(
    scene: str,
    root: str,
    settings: str | None,
    device_kind: str,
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
        device_kind: The kind of the job's devices, ``cpu`` or ``gpu``. umbra
            renders on all of the host's devices of that kind.
        first: The task's first time code.
        last: The task's last time code.
        step: The time codes between two frames.

    Returns:
        ``render --frames=<first>..<last> [--step=<step>]
        [--render-settings=...] --devices=all,<device_kind>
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
    arguments += [f"--devices=all,{device_kind}", f"--root={root}", scene]
    return arguments


def denoise_arguments(
    scene: str,
    root: str,
    settings: str | None,
    device_kind: str,
    frames: str | None,
    overwrite: bool,
) -> list[str]:
    """Returns the arguments of ``umbra`` that denoise a job's frames.

    Args:
        scene: The path of the scene's USD file.
        root: The root of the run directories.
        settings: The name of the RenderSettings prim of --render-settings,
            if any.
        device_kind: The kind of the job's devices, ``cpu`` or ``gpu``.
        frames: The --frames of the job, as its user wrote them, if any.
            Without it, umbra denoises every frame on disk.
        overwrite: Whether umbra denoises again the frames that have the
            layer umbraDenoise.

    Returns:
        ``denoise [--frames=...] [--render-settings=...]
        --devices=all,<device_kind> [--overwrite] --root=<root> <scene>``.
    """
    arguments = ["denoise"]
    if frames:
        arguments.append(f"--frames={frames}")
    if settings:
        arguments.append(f"--render-settings={settings}")
    arguments.append(f"--devices=all,{device_kind}")
    if overwrite:
        arguments.append("--overwrite")
    return [*arguments, f"--root={root}", scene]


def encode_arguments(
    scene: str,
    root: str,
    settings: str | None,
    layer: str | None,
    overwrite: bool,
) -> list[str]:
    """Returns the arguments of ``umbra`` that encode a job's movies.

    Args:
        scene: The path of the scene's USD file.
        root: The root of the run directories.
        settings: The name of the RenderSettings prim of --render-settings,
            if any.
        layer: The --layer of the job, the layer that the movies show, if
            any. Without it, umbra chooses the layer.
        overwrite: Whether umbra replaces the movies that exist.

    Returns:
        ``encode [--render-settings=...] [--layer=...] [--overwrite]
        --root=<root> <scene>``.
    """
    arguments = ["encode"]
    if settings:
        arguments.append(f"--render-settings={settings}")
    if layer:
        arguments.append(f"--layer={layer}")
    if overwrite:
        arguments.append("--overwrite")
    return [*arguments, f"--root={root}", scene]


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
