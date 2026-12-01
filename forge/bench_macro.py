# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs the macro benchmarks: whole renders of umbra on scenes, measured by
the figures of its own report.

A macro case is a phase of a render of one scene as a user runs it,
``umbra render <scene> --stats``, from the process's start to its end: it
adds no timer of its own and reads only the report that --stats writes,
stats.jsonl (docs/adr/0023-phases-are-timed-and-reported.md). So what it
measures is what a user's render reports, the cost of starting the
process, of OpenUSD's plugins and of the devices included.

The scenes are the generated ones of forge/bench_scenes.py, and the
production scenes a user names in the environment variable
UMBRA_BENCH_SCENES: paths separated by ``:``, each a USD file or a
directory whose USD files are each a scene. Such scenes are never fetched
nor committed: they are the user's, and their numbers stay on the user's
machine. A generated scene renders its ``/Render/bench`` settings; a
production one, its stage's settings and frames.

Each scene renders once to warm the page cache, the GPU's driver and the
file system, a run whose figures are dropped, then 3 times (quick) or 7
(full); smoke renders it once and keeps it. Each run renders into a run
directory of its own under build/bench/tmp, deleted after it. Without a
label the scene renders on the CPU devices, and with --label gpu on the
GPUs.

The cases of a scene are named ``macro/<scene>/<devices>/<phase>``, a
production scene's ``macro/external/<scene>/<devices>/<phase>``, and hold
the seconds of the phase in each run, summed over its frames (the load is
once per run):

- ``load``: with the layers' bytes, the prims, and the time blocked on IO,
  the major faults and the bytes read;
- ``sync``: with its triangles and their rate, in millions a second;
- ``commit``: with the sync's triangles committed a second, in millions,
  and the bytes the devices hold after the last commit;
- ``render``, ``merge``, ``denoise`` (only when a product denoises);
- ``write``: with the bytes written, the time blocked on IO and the major
  faults;
- ``frame``: the frames' whole time, with the frames and the peak RSS.

The denoise has cases of its own, on the Cornell box and the forest:
their ``/Render/denoise`` settings render frames 1 to 5 of a 1920 x 1080
image (1536 x 1536 for the box) whose color is denoised, on the CPU
without a label and on the GPU with --label gpu, as a render denoises on a
GPU when it has one. ``macro/<scene>/<devices>/denoise/cold`` holds the
first frame's denoise, which pays for setting the denoiser up in a new
process; ``.../denoise/warm``, the mean of the later frames', the cost
each further frame of a shot pays. Both hold the frames and the pixels
denoised a second, in millions.
"""

from collections.abc import Iterator, Mapping, Sequence
import json
import os
import pathlib
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import tempfile
from typing import Any

from checks import git
from forge import bench
from forge import bench_scenes

UMBRA = git.REPO_ROOT / "build" / "release" / "bin" / "umbra"
TMP_DIR = git.REPO_ROOT / "build" / "bench" / "tmp"
# The variable that names the user's production scenes.
SCENES_VARIABLE = "UMBRA_BENCH_SCENES"
# The extensions of a USD file.
USD_SUFFIXES = (".usd", ".usda", ".usdc", ".usdz")
# The runs of each suite kept, after the one dropped; smoke drops none.
RUNS = {"quick": 3, "full": 7, "smoke": 1}
# The phases, in the order of a frame.
PHASES = (
    "load",
    "sync",
    "commit",
    "render",
    "merge",
    "denoise",
    "write",
    "frame",
)
# The generated scenes whose denoise is measured, and the frames each run
# renders of them: the first cold, the others warm.
DENOISE_SCENES = ("cornell_box", "forest")
DENOISE_FRAMES = 5
# Triangles or pixels in a million.
MILLION = 1e6

# A report's lines of one run, one per frame.
Run = Sequence[Mapping[str, Any]]


class MacroError(Exception):
    """A render failed, or its report cannot be read."""


def products(run: Run) -> Iterator[Mapping[str, Any]]:
    """Returns the products of every frame of a run."""
    for frame in run:
        yield from frame.get("products", [])


def total(values: Iterator[float | None]) -> float | None:
    """Returns the sum of `values`; None when one of them is."""
    summed = 0.0
    for value in values:
        if value is None:
            return None
        summed += value
    return summed


def rate(count: float, seconds: float) -> float | None:
    """Returns millions of triangles or pixels a second; None for no
    time."""
    return count / seconds / MILLION if seconds > 0 else None


# A phase's seconds in a run and its counters, None for a counter not
# measured; or None when no frame of the run has the phase.
Figures = tuple[float, dict[str, Any]] | None


def load_figures(run: Run) -> Figures:
    """Returns the load's figures: once per run, on every line."""
    load = run[0]["load"]
    counters = ("layer_bytes", "prims", "blocked_seconds", "major_faults")
    return load["seconds"], {
        name: load.get(name) for name in (*counters, "read_bytes")
    }


def sync_figures(run: Run) -> Figures:
    """Returns the sync's figures: its triangles and their rate."""
    seconds = sum(frame["sync"]["seconds"] for frame in run)
    triangles = sum(frame["sync"]["triangles"] for frame in run)
    return seconds, {
        "triangles": triangles,
        "mtris_per_second": rate(triangles, seconds),
    }


def commit_figures(run: Run) -> Figures:
    """Returns the commit's figures: the sync's triangles committed a
    second, and the bytes every device holds after the last commit."""
    seconds = sum(frame["commit"]["seconds"] for frame in run)
    triangles = sum(frame["sync"]["triangles"] for frame in run)
    devices = run[-1]["commit"]["devices"]
    return seconds, {
        "mtris_per_second": rate(triangles, seconds),
        "held_bytes": sum(device["held_bytes"] for device in devices),
    }


def frame_figures(run: Run) -> Figures:
    """Returns the frames' figures: their count and the peak RSS."""
    return sum(frame["seconds"] for frame in run), {
        "frames": len(run),
        "peak_rss_bytes": max(frame["peak_rss_bytes"] for frame in run),
    }


def product_figures(phase: str, run: Run) -> Figures:
    """Returns the figures of a phase of the products: render, merge,
    denoise or write, with the bytes and the IO of the writes."""
    parts = [product[phase] for product in products(run) if phase in product]
    if not parts:
        return None
    seconds = sum(part["seconds"] for part in parts)
    if phase != "write":
        return seconds, {}
    return seconds, {
        "bytes": sum(part["bytes"] for part in parts),
        "blocked_seconds": total(part.get("blocked_seconds") for part in parts),
        "major_faults": sum(part["major_faults"] for part in parts),
    }


# The figures of the phases that are not a product's.
FRAME_PHASES = {
    "load": load_figures,
    "sync": sync_figures,
    "commit": commit_figures,
    "frame": frame_figures,
}


def phase_figures(phase: str, run: Run) -> Figures:
    """Returns the figures of `phase` in a run."""
    if phase in FRAME_PHASES:
        return FRAME_PHASES[phase](run)
    return product_figures(phase, run)


def macro_case(
    name: str, seconds: Sequence[float], counters: Mapping[str, list[float]]
) -> dict[str, Any]:
    """Returns a case of the results file: the seconds of each run, and the
    median of each counter's values over the runs."""
    return {
        "name": name,
        "tier": "macro",
        "executable": UMBRA.name,
        **bench.summary(list(seconds)),
        "counters": {
            counter: statistics.median(values)
            for counter, values in counters.items()
            if values
        },
    }


def fold(prefix: str, runs: Sequence[Run]) -> list[dict[str, Any]]:
    """Returns the cases of a scene's runs, one per phase, in the results'
    layout.

    Args:
        prefix: The cases' name before the phase: "macro/cloud/cpu".
        runs: The report's lines of each run kept.
    """
    cases = []
    for phase in PHASES:
        figures = [phase_figures(phase, run) for run in runs]
        measured = [figure for figure in figures if figure is not None]
        if not measured:
            continue
        counters: dict[str, list[float]] = {}
        for _, run_counters in measured:
            for name, value in run_counters.items():
                if value is not None:
                    counters.setdefault(name, []).append(value)
        cases.append(
            macro_case(
                f"{prefix}/{phase}",
                [seconds for seconds, _ in measured],
                counters,
            )
        )
    return cases


def denoise_figures(frames: Run) -> tuple[float, float | None]:
    """Returns the mean time a frame of `frames` took to denoise its
    products, and the pixels it denoised a second, in millions.

    Raises:
        MacroError: A product of these frames did not denoise.
    """
    seconds = 0.0
    pixels = 0
    for product in products(frames):
        if "denoise" not in product:
            file = product.get("file", "a product")
            raise MacroError(f"{file} did not denoise")
        seconds += product["denoise"]["seconds"]
        pixels += product["pixels"]
    return seconds / len(frames), rate(pixels, seconds)


def fold_denoise(prefix: str, runs: Sequence[Run]) -> list[dict[str, Any]]:
    """Returns the denoise's cases of a scene's runs of several frames:
    ``cold``, the first frame's, and ``warm``, the mean of the later ones'.

    The first denoise of a process pays for what the denoiser makes once
    and keeps: its device, its filters, the weights of its network and, on
    a GPU, the kernels its driver compiles and tunes. A later frame reuses
    them, so it shows the denoise's own cost, what each frame of a shot
    pays.

    Args:
        prefix: The cases' name before cold or warm:
            "macro/forest/gpu/denoise".
        runs: The report's lines of each run kept, a frame each.

    Raises:
        MacroError: A frame's product did not denoise.
    """
    cases = []
    for name, part in (("cold", slice(0, 1)), ("warm", slice(1, None))):
        frames = [run[part] for run in runs if run[part]]
        if not frames:
            continue
        figures = [denoise_figures(run_frames) for run_frames in frames]
        cases.append(
            macro_case(
                f"{prefix}/{name}",
                [seconds for seconds, _ in figures],
                {
                    "frames": [len(run_frames) for run_frames in frames],
                    "mpixels_per_second": [
                        mpixels for _, mpixels in figures if mpixels is not None
                    ],
                },
            )
        )
    return cases


def scenes() -> list[tuple[str, pathlib.Path, list[str]]]:
    """Returns the scenes to render: each one's name in the cases, its file
    and the options it renders with.

    Raises:
        MacroError: A path of UMBRA_BENCH_SCENES does not exist.
    """
    found = [
        (
            name,
            bench_scenes.generate(name),
            [f"--settings={bench_scenes.BENCH_SETTINGS}"],
        )
        for name in bench_scenes.SCENES
    ]
    for entry in os.environ.get(SCENES_VARIABLE, "").split(os.pathsep):
        if not entry:
            continue
        path = pathlib.Path(entry)
        if path.is_dir():
            files = sorted(
                child
                for child in path.iterdir()
                if child.is_file() and child.suffix in USD_SUFFIXES
            )
        elif path.is_file():
            files = [path]
        else:
            raise MacroError(f"{SCENES_VARIABLE}: {entry} does not exist")
        found += [(f"external/{file.stem}", file, []) for file in files]
    return found


def chosen_devices(label: str | None) -> tuple[str, str]:
    """Returns the kind of devices a run renders on, "cpu" or "gpu", and
    their names, as --devices takes them.

    Raises:
        MacroError: umbra lists none of that kind.
    """
    kind = "gpu" if label == "gpu" else "cpu"
    listing = subprocess.run(
        [str(UMBRA), "devices"],
        capture_output=True,
        text=True,
        check=False,
    )
    if listing.returncode:
        raise MacroError(
            f"umbra devices exited with status {listing.returncode}"
        )
    names = [
        line.split()[0]
        for line in listing.stdout.splitlines()
        if line and not line[0].isspace() and line.startswith(kind)
    ]
    if not names:
        raise MacroError(f"umbra lists no {kind} device")
    return kind, ",".join(names)


def shown(path: pathlib.Path) -> str:
    """Returns `path` relative to the repository when it is inside it."""
    return (
        str(path.relative_to(git.REPO_ROOT))
        if path.is_relative_to(git.REPO_ROOT)
        else str(path)
    )


def render(
    scene: pathlib.Path, options: Sequence[str], devices: str
) -> list[dict[str, Any]]:
    """Renders `scene` once with --stats into a run directory of its own,
    and returns its report's lines.

    Raises:
        MacroError: umbra failed, or wrote no report.
    """
    TMP_DIR.mkdir(parents=True, exist_ok=True)
    root = pathlib.Path(tempfile.mkdtemp(prefix="macro-", dir=TMP_DIR))
    try:
        args = [
            str(UMBRA.relative_to(git.REPO_ROOT)),
            "-q",
            "render",
            shown(scene),
            f"--devices={devices}",
            "--stats",
            f"--root={shown(root)}",
            *options,
        ]
        print(f"+ {shlex.join(args)}", file=sys.stderr)
        sys.stdout.flush()
        status = subprocess.run(args, cwd=git.REPO_ROOT, check=False).returncode
        if status:
            raise MacroError(
                f"umbra render {scene.name} exited with status {status}"
            )
        reports = list(root.glob("*/*/stats.jsonl"))
        if len(reports) != 1:
            raise MacroError(f"umbra render {scene.name} wrote no stats.jsonl")
        return read_report(reports[0])
    finally:
        shutil.rmtree(root, ignore_errors=True)


def read_report(path: pathlib.Path) -> list[dict[str, Any]]:
    """Returns the lines of a --stats report.

    Raises:
        MacroError: It holds no line, or a line that is not JSON.
    """
    try:
        lines = [
            json.loads(text)
            for text in path.read_text(encoding="utf-8").splitlines()
            if text.strip()
        ]
    except (OSError, json.JSONDecodeError) as error:
        raise MacroError(f"{path}: unreadable report: {error}") from error
    if not lines:
        raise MacroError(f"{path}: the report holds no frame")
    return lines


def measure(
    suite: str, label: str | None, pattern: str | None
) -> list[dict[str, Any]]:
    """Renders every scene whose cases `pattern` matches and returns its
    cases, those `pattern` matches.

    Raises:
        MacroError: A render failed, or a scene cannot be generated.
    """
    regex = re.compile(pattern) if pattern else None

    def matches(name: str) -> bool:
        return regex is None or regex.search(name) is not None

    try:
        found_scenes = scenes()
    except bench_scenes.SceneError as error:
        raise MacroError(str(error)) from error
    kind, devices = chosen_devices(label)

    def kept_runs(path: pathlib.Path, options: Sequence[str]) -> list[Run]:
        if suite != "smoke":
            render(path, options, devices)
        return [render(path, options, devices) for _ in range(RUNS[suite])]

    cases: list[dict[str, Any]] = []
    for name, path, options in found_scenes:
        prefix = f"macro/{name}/{kind}"
        if not any(matches(f"{prefix}/{phase}") for phase in PHASES):
            continue
        runs = kept_runs(path, options)
        cases += [
            found for found in fold(prefix, runs) if matches(found["name"])
        ]
    for name in DENOISE_SCENES:
        prefix = f"macro/{name}/{kind}/denoise"
        if not any(matches(f"{prefix}/{when}") for when in ("cold", "warm")):
            continue
        try:
            path = bench_scenes.generate(name)
        except bench_scenes.SceneError as error:
            raise MacroError(str(error)) from error
        options = [
            f"--settings={bench_scenes.DENOISE_SETTINGS}",
            f"--frames=1..{DENOISE_FRAMES}",
        ]
        runs = kept_runs(path, options)
        cases += [
            found
            for found in fold_denoise(prefix, runs)
            if matches(found["name"])
        ]
    return cases
