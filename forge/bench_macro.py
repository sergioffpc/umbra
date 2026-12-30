# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs the macro benchmarks: whole renders of umbra on scenes.

umbra's own report gives the figures of each render.

A macro case is one phase of a render, such as the load of the scene, timed
as a user meets it. The command runs ``umbra render <scene>``, from the
process's start to its end. It adds no timer of its own. It reads the stats
report that every render writes: one stats.<frame>.json per frame in the run
directory (docs/adr/0023-phases-are-timed-and-reported.md). So a macro case
measures what a user's render reports. That includes the cost of starting
the process, of OpenUSD's plugins and of the devices.

The scenes are of two kinds:

- the scenes that forge/bench_scenes.py generates. Each renders its
  ``/Render/bench`` settings;
- the production scenes that a user names in the environment variable
  UMBRA_BENCH_SCENES. Each renders its own settings and frames.

UMBRA_BENCH_SCENES holds paths separated by ``:``. Each path is a USD file,
or a directory whose USD files are each a scene. forge never fetches nor
commits such scenes. They are the user's, and their numbers stay on the
user's machine.

Warm and cold. The first render of a scene is slower than the next ones. It
is cold: it reads the files from the disk, while later renders find them in
the page cache, the memory where Linux keeps the files it read lately. Users
render a scene many times, so the warm renders count. Each scene therefore
renders once first, and the figures of that run are dropped:

  render 1        render 2   render 3   render 4
  cold, dropped   └── warm, kept (the quick suite) ──┘

The quick suite keeps 3 runs and the full suite 7. The smoke suite renders
once and keeps that run. Each run renders into a run directory of its own
under build/bench/tmp, deleted after the run.

Where a scene renders. It renders on the CPU devices, also on a machine with
GPUs. ``animated`` also renders on a cluster: render nodes on this machine,
each on its own CPUs (forge/bench_cluster.py). Its devices are named
``cluster``.

The names. The cases of a scene are named
``macro/<scene>/<devices>/<phase>``. Those of a production scene are named
``macro/external/<scene>/<devices>/<phase>``.

The phases. A case holds the seconds of the phase in each run, summed over
the run's frames. The load happens once per run. A frame waits for its
slowest render node, so for the load, the sync and the commit, the case takes
the slowest:

- ``load``: opening the scene, with the layers' bytes, the prims, the time
  blocked on IO, the major faults and the bytes read. A layer is a file of
  the scene, and a prim is one of its objects. A major fault is a wait for
  memory that Linux must read from the disk;
- ``sync``: reading what changed for the frame, with its triangles and their
  rate, in millions per second;
- ``commit``: giving it to the devices, with the sync's triangles committed
  per second, in millions. It also gives the bytes that the devices of every
  render node hold after the last commit;
- ``render``: from a frame's first pass handed out to its last pass added to
  the image. A pass is one sample of every pixel;
- ``denoise``: removing the grain of the image, on the coordinator node, only
  when a product denoises;
- ``write``: writing the image, with the bytes written, the time blocked on
  IO and the major faults;
- ``frame``: the frames' whole time, with the frames and the peak RSS, the
  most memory that umbra held;
- ``steady``: for a scene of several frames, the seconds a frame takes
  after the first, with the devices' occupancy (see ``steady``).

The denoise has cases of its own, on the Cornell box and the forest. Their
``/Render/denoise`` settings render frames 1 to 5 of a 1920 × 1080 image,
or 1536 × 1536 for the box. Then ``umbra denoise`` denoises the color of
those frames on the CPU, and writes the time of each frame into
``stats.denoise.json``: the read of the frame's file, its denoise and the
write of its layer. Here too the first time is cold: a new process has to
set the denoiser up. The two cases:

- ``macro/<scene>/<devices>/denoise/cold``: the first frame's denoise, with
  that cost;
- ``.../denoise/warm``: the mean of the later frames' denoises, the cost
  that each further frame of a shot pays.

Both hold the frames, and the pixels denoised per second, in millions.
"""

from collections.abc import Iterator, Mapping, Sequence
import itertools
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
# The variable that umbra requires to be 1. With it, OpenUSD gives the same
# names to the same prototypes in every process (Determinism in
# docs/architecture.md). Every umbra that a benchmark runs has it set, the
# cluster's render nodes included.
DETERMINISTIC_PROTOTYPES = "USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY"
# The variable that names the user's production scenes.
SCENES_VARIABLE = "UMBRA_BENCH_SCENES"
# The extensions of a USD file.
USD_SUFFIXES = (".usd", ".usda", ".usdc", ".usdz")
# The runs of each suite that are kept, after the one dropped. Smoke drops
# none.
RUNS = {"quick": 3, "full": 7, "smoke": 1}
# The phases, in the order of a frame.
PHASES = (
    "load",
    "sync",
    "commit",
    "render",
    "denoise",
    "write",
    "frame",
)
# The generated scenes whose denoise is measured, and the frames that each
# run renders of them. The first frame is cold, the others warm.
DENOISE_SCENES = ("cornell_box", "forest")
DENOISE_FRAMES = 5
# The file of figures that `umbra denoise` writes in the settings' directory
# (include/umbra/denoise/denoise_stats.h).
DENOISE_STATS = "stats.denoise.json"
# Triangles or pixels in a million.
MILLION = 1e6
# The case of the frames after the first.
STEADY = "steady"
# The devices of the renders on a cluster of render nodes on this machine,
# and the scenes rendered on it.
CLUSTER = "cluster"
CLUSTER_SCENES = ("animated",)
# The other devices, and how their names start.
CPU = "cpu"

# A report's frames of one run, in their order.
Run = Sequence[Mapping[str, Any]]


class MacroError(Exception):
    """A render failed, or its report cannot be read."""


def products(run: Run) -> Iterator[Mapping[str, Any]]:
    """Returns the products of every frame of a run."""
    for frame in run:
        yield from frame.get("products", [])


def nodes(frame: Mapping[str, Any]) -> list[Mapping[str, Any]]:
    """Returns the render nodes that sent their figures of a frame.

    Those render nodes have a sync. A lost render node has none.
    """
    return [node for node in frame.get("render_nodes", []) if "sync" in node]


def slowest(frame: Mapping[str, Any], seconds: Any) -> Mapping[str, Any]:
    """Returns the render node whose `seconds` of a frame are the most.

    The frame waited for that render node.

    Raises:
        MacroError: No render node sent its figures of the frame.
    """
    sent = nodes(frame)
    if not sent:
        number = frame["frame"]
        raise MacroError(f"no render node's figures of frame {number}")
    return max(sent, key=seconds)


def total(values: Iterator[float | None]) -> float | None:
    """Returns the sum of `values`; None when one of them is."""
    summed = 0.0
    for value in values:
        if value is None:
            return None
        summed += value
    return summed


def rate(count: float, seconds: float) -> float | None:
    """Returns millions of triangles or pixels per second; None for no time."""
    return count / seconds / MILLION if seconds > 0 else None


# A phase's seconds in a run, and its counters by name. A counter that umbra
# could not measure is None. The figures are None when no frame of the run
# has the phase.
Figures = tuple[float, dict[str, Any]] | None


def load_figures(run: Run) -> Figures:
    """Returns the load's figures: the slowest load of the first frame.

    Each render node loads once, with the first frame it renders.
    """
    loaded = [node["load"] for node in nodes(run[0]) if "load" in node]
    if not loaded:
        return None
    load = max(loaded, key=lambda load: load["seconds"])
    counters = ("layer_bytes", "prims", "blocked_seconds", "major_faults")
    return load["seconds"], {
        name: load.get(name) for name in (*counters, "read_bytes")
    }


def sync_figures(run: Run) -> Figures:
    """Returns the sync's figures: its triangles and their rate.

    The figures are each frame's slowest render node's.
    """
    syncs = [
        slowest(frame, lambda node: node["sync"]["seconds"])["sync"]
        for frame in run
    ]
    seconds = sum(sync["seconds"] for sync in syncs)
    triangles = sum(sync["triangles"] for sync in syncs)
    return seconds, {
        "triangles": triangles,
        "mtris_per_second": rate(triangles, seconds),
    }


def commit_figures(run: Run) -> Figures:
    """Returns the commit's figures.

    The seconds, and the sync's triangles committed per second, are each
    frame's slowest render node's. The figures also hold the bytes that
    every device holds after the last commit.
    """
    commits = [
        slowest(frame, lambda node: node["commit_seconds"]) for frame in run
    ]
    seconds = sum(node["commit_seconds"] for node in commits)
    triangles = sum(node["sync"]["triangles"] for node in commits)
    held = sum(
        device["commit"]["held_bytes"]
        for node in nodes(run[-1])
        for device in node["devices"]
    )
    return seconds, {
        "mtris_per_second": rate(triangles, seconds),
        "held_bytes": held,
    }


def render_figures(run: Run) -> Figures:
    """Returns the render's figures.

    A frame's render runs from its first pass handed out to its last pass
    folded.
    """
    return sum(frame["render_seconds"] for frame in run), {}


def frame_figures(run: Run) -> Figures:
    """Returns the frames' figures: their count and the peak RSS."""
    return sum(frame["seconds"] for frame in run), {
        "frames": len(run),
        "peak_rss_bytes": max(frame["peak_rss_bytes"] for frame in run),
    }


def product_figures(phase: str, run: Run) -> Figures:
    """Returns the figures of a phase of the products: denoise or write.

    The write's figures hold the bytes and the IO of the writes.
    """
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
    "render": render_figures,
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
    """Returns a case of the results file.

    The case holds the seconds of each run, and the median of each
    counter's values over the runs.
    """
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
    """Returns the cases of a scene's runs, in the results' layout.

    Each phase has one case.

    Args:
        prefix: The cases' name before the phase: "macro/cloud/cpu".
        runs: The report's frames of each run kept.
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
    """Returns how fast `umbra denoise` denoised the frames of `frames`.

    Each frame holds, under ``denoised``, the entries of stats.denoise.json
    of its time code (see `denoise`).

    Returns:
        The mean seconds a frame took to denoise its products, and the
        pixels denoised per second, in millions.

    Raises:
        MacroError: A product of a frame was not denoised.
    """
    seconds = 0.0
    pixels = 0
    for frame in frames:
        # Every product of the frame is denoised, so that the pixels count
        # those that the time is of.
        if len(frame["denoised"]) != len(frame.get("products", [])):
            time_code = frame.get("frame")
            raise MacroError(f"frame {time_code} was not denoised whole")
        seconds += sum(entry["seconds"] for entry in frame["denoised"])
        pixels += sum(product["pixels"] for product in products([frame]))
    return seconds / len(frames), rate(pixels, seconds)


def fold_denoise(prefix: str, runs: Sequence[Run]) -> list[dict[str, Any]]:
    """Returns the denoise's cases of a scene's runs of several frames.

    Each run is denoised by `umbra denoise` after its render, in one process.

    The two cases:

    - ``cold``: the first frame's denoise;
    - ``warm``: the mean of the later frames' denoises.

    The denoiser is a neural network. The first denoise of a process also
    pays for what the denoiser makes once and keeps:

    - its device and its filters;
    - the weights, the numbers that its network has learned;
    - on a GPU, the programs that the driver compiles and tunes.

    A later frame reuses them. So a later frame shows the denoise's own
    cost, which each frame of a shot pays.

    Args:
        prefix: The cases' name before cold or warm:
            "macro/forest/cpu/denoise".
        runs: The report's frames of each run kept, each with its entries
            of stats.denoise.json (see `denoise`).

    Raises:
        MacroError: A frame was not denoised.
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


def device_seconds(frame: Mapping[str, Any]) -> tuple[int, float] | None:
    """Returns how many devices rendered a frame, and for how long.

    Returns:
        The devices of every render node, and the seconds they spent
        rendering the frame, summed over its products. None when a render
        node of the frame sent no figures of it.
    """
    if any("sync" not in node for node in frame.get("render_nodes", [])):
        return None
    devices = 0
    seconds = 0.0
    for node in nodes(frame):
        for device in node["devices"]:
            devices += 1
            seconds += sum(product["seconds"] for product in device["products"])
    return devices, seconds


def frame_ends(run: Run) -> list[float]:
    """Returns when each frame of a run ended, from the start of its load.

    When a report gives no ends, its umbra renders one frame after the
    other. The frames' times then add up to the ends, the load left out.
    """
    if all("end_seconds" in frame for frame in run):
        return [frame["end_seconds"] for frame in run]
    return list(itertools.accumulate(frame["seconds"] for frame in run))


def steady(prefix: str, runs: Sequence[Run]) -> list[dict[str, Any]]:
    """Returns the case of the steady state of a scene's runs.

    The steady state is a run's frames after the first. They change little
    and start warm, as most of a shot's frames do. A scene of one frame has
    no such case.

    The seconds per frame. Two frames may overlap: umbra prepares one while
    it renders the one before. Adding up the frames' own times would count
    the overlap twice. So the function takes the time from the first frame's
    end to the last one's, and divides it by the frames after the first:

      frame 1 ends    2 ends    3 ends    4 ends
         12 s          20 s      29 s      36 s
          └─────────────── 24 s ────────────┘

    Here three frames take 36 − 12 = 24 s, so 8 s per frame.

    The occupancy says how well the devices were used. It is a share: the
    seconds that the devices rendered, over the seconds that they could have
    rendered. A device could render from the end of one frame to the end of
    the next. For example, a frame of 10 s on two devices:

      device 1  █████████░  rendered 9 s of 10
      device 2  ███████░░░  rendered 7 s of 10

    The occupancy is (9 + 7) / (2 × 10) = 0.8. An occupancy of 1 is a render
    whose devices never wait. They wait while a frame syncs, commits or is
    written, and in its tail, when no passes are left for some of them
    (include/umbra/contract/pass/batch_size.h).

    Args:
        prefix: The case's name before ``steady``: "macro/animated/cpu".
        runs: The report's frames of each run kept.

    Returns:
        The case, in the results' layout, or an empty list.
    """
    if not runs or any(len(run) < 2 for run in runs):
        return []
    seconds = []
    occupancies = []
    for run in runs:
        ends = frame_ends(run)
        seconds.append((ends[-1] - ends[0]) / (len(run) - 1))
        busy = 0.0
        capacity = 0.0
        for frame, start, end in zip(run[1:], ends, ends[1:]):
            timed = device_seconds(frame)
            if timed is None:
                break
            busy += timed[1]
            capacity += timed[0] * (end - start)
        else:
            if capacity > 0:
                occupancies.append(busy / capacity)
    counters: dict[str, float] = {"frames": len(runs[0]) - 1}
    if occupancies:
        counters["occupancy"] = statistics.median(occupancies)
    return [
        {
            "name": f"{prefix}/{STEADY}",
            "tier": "macro",
            "executable": UMBRA.name,
            **bench.summary(seconds),
            "counters": counters,
        }
    ]


def scenes() -> list[tuple[str, pathlib.Path, list[str]]]:
    """Returns the scenes to render.

    Each scene comes with its name in the cases, its file, and the options
    it renders with.

    Raises:
        MacroError: A path of UMBRA_BENCH_SCENES does not exist.
    """
    found = [
        (
            name,
            bench_scenes.generate(name),
            [
                "--render-settings="
                + bench_scenes.settings_name(bench_scenes.BENCH_SETTINGS)
            ],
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


def umbra_environment() -> dict[str, str]:
    """Returns this process's environment with what umbra requires."""
    return {**os.environ, DETERMINISTIC_PROTOTYPES: "1"}


def cpu_devices() -> str:
    """Returns the names of the CPU devices, as --devices takes them.

    Raises:
        MacroError: umbra lists none.
    """
    listing = subprocess.run(
        [str(UMBRA), "devices"],
        env=umbra_environment(),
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
        if line and not line[0].isspace() and line.startswith(CPU)
    ]
    if not names:
        raise MacroError("umbra lists no CPU device")
    return ",".join(names)


def shown(path: pathlib.Path) -> str:
    """Returns `path` relative to the repository when it is inside it."""
    return (
        str(path.relative_to(git.REPO_ROOT))
        if path.is_relative_to(git.REPO_ROOT)
        else str(path)
    )


def denoise(
    root: pathlib.Path,
    scene: pathlib.Path,
    options: Sequence[str],
    frames: Sequence[dict[str, Any]],
) -> None:
    """Runs `umbra denoise` on the frames that a render wrote under `root`.

    `options` are the render's: --render-settings and --frames. Each of
    `frames`, the frames of the render's report, gains ``denoised``: the
    entries of stats.denoise.json of its time code, one per product.

    Raises:
        MacroError: umbra failed, or wrote no stats.denoise.json.
    """
    args = [
        str(UMBRA.relative_to(git.REPO_ROOT)),
        "-q",
        "denoise",
        shown(scene),
        f"--root={shown(root)}",
        *options,
    ]
    print(f"+ {shlex.join(args)}", file=sys.stderr)
    sys.stdout.flush()
    status = subprocess.run(
        args, cwd=git.REPO_ROOT, env=umbra_environment(), check=False
    ).returncode
    if status:
        raise MacroError(
            f"umbra denoise {scene.name} exited with status {status}"
        )
    # <root>/<scene>/<settings>/stats.denoise.json: the settings' directory.
    files = list(root.glob(f"*/*/{DENOISE_STATS}"))
    if len(files) != 1:
        raise MacroError(f"umbra denoise {scene.name} wrote no {DENOISE_STATS}")
    try:
        entries = json.loads(files[0].read_text(encoding="utf-8"))["frames"]
    except (OSError, json.JSONDecodeError, KeyError) as error:
        raise MacroError(f"{files[0]}: unreadable figures: {error}") from error
    for frame in frames:
        frame["denoised"] = [
            entry for entry in entries if entry["frame"] == frame.get("frame")
        ]


def render(
    scene: pathlib.Path,
    options: Sequence[str],
    devices: str | None,
    then_denoise: bool = False,
) -> list[dict[str, Any]]:
    """Renders `scene` once, into a run directory of its own.

    The scene renders on `devices`. For None, it renders on a cluster of
    render nodes on this machine (forge/bench_cluster.py). With
    `then_denoise`, `umbra denoise` denoises the frames after the render
    (see `denoise`).

    Returns:
        The frames of the render's report, in their order.

    Raises:
        MacroError: umbra failed, or wrote no report.
    """
    TMP_DIR.mkdir(parents=True, exist_ok=True)
    root = pathlib.Path(tempfile.mkdtemp(prefix="macro-", dir=TMP_DIR))
    try:
        if devices is None:
            args = [
                sys.executable,
                "-m",
                "forge.bench_cluster",
                shown(root),
                shown(scene),
                *options,
            ]
        else:
            args = [
                str(UMBRA.relative_to(git.REPO_ROOT)),
                "-q",
                "render",
                shown(scene),
                f"--devices={devices}",
                f"--root={shown(root)}",
                *options,
            ]
            print(f"+ {shlex.join(args)}", file=sys.stderr)
        sys.stdout.flush()
        status = subprocess.run(
            args, cwd=git.REPO_ROOT, env=umbra_environment(), check=False
        ).returncode
        if status:
            raise MacroError(
                f"umbra render {scene.name} exited with status {status}"
            )
        # <root>/<scene>/<settings>/<frames>/: one run directory.
        runs = list(root.glob("*/*/*/"))
        if len(runs) != 1:
            raise MacroError(
                f"umbra render {scene.name} wrote no run directory"
            )
        frames = read_report(runs[0])
        if then_denoise:
            denoise(root, scene, options, frames)
        return frames
    finally:
        shutil.rmtree(root, ignore_errors=True)


def read_report(run: pathlib.Path) -> list[dict[str, Any]]:
    """Returns the frames of the stats report in the run directory `run`.

    Each stats.<frame>.json is one frame, a JSON object. The frames come in
    the order of their time codes. A frame of the default time, whose time
    code is null, comes first.

    Raises:
        MacroError: The run directory holds no frame's file, or one that is
            not JSON.
    """
    frames = []
    for path in run.glob("stats*.json"):
        try:
            frames.append(json.loads(path.read_text(encoding="utf-8")))
        except (OSError, json.JSONDecodeError) as error:
            raise MacroError(f"{path}: unreadable report: {error}") from error
    if not frames:
        raise MacroError(f"{run}: the run wrote no stats.<frame>.json")
    return sorted(frames, key=lambda frame: frame.get("frame") or 0)


def measure(suite: str, pattern: str | None) -> list[dict[str, Any]]:
    """Renders every scene whose cases `pattern` matches.

    Returns:
        The cases of those scenes that `pattern` matches.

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
    devices = cpu_devices()

    def kept_runs(
        path: pathlib.Path,
        options: Sequence[str],
        on: str | None,
        then_denoise: bool = False,
    ) -> list[Run]:
        if suite != "smoke":
            render(path, options, on, then_denoise)
        return [
            render(path, options, on, then_denoise) for _ in range(RUNS[suite])
        ]

    renders: list[tuple[str, pathlib.Path, list[str], str | None]] = [
        (f"macro/{name}/{CPU}", path, options, devices)
        for name, path, options in found_scenes
    ]
    renders += [
        (f"macro/{name}/{CLUSTER}", path, options, None)
        for name, path, options in found_scenes
        if name in CLUSTER_SCENES
    ]
    cases: list[dict[str, Any]] = []
    for prefix, path, options, on in renders:
        if not any(matches(f"{prefix}/{phase}") for phase in (*PHASES, STEADY)):
            continue
        runs = kept_runs(path, options, on)
        cases += [
            found
            for found in fold(prefix, runs) + steady(prefix, runs)
            if matches(found["name"])
        ]
    for name in DENOISE_SCENES:
        prefix = f"macro/{name}/{CPU}/denoise"
        if not any(matches(f"{prefix}/{when}") for when in ("cold", "warm")):
            continue
        try:
            path = bench_scenes.generate(name)
        except bench_scenes.SceneError as error:
            raise MacroError(str(error)) from error
        options = [
            "--render-settings="
            + bench_scenes.settings_name(bench_scenes.DENOISE_SETTINGS),
            f"--frames=1..{DENOISE_FRAMES}",
        ]
        runs = kept_runs(path, options, devices, then_denoise=True)
        cases += [
            found
            for found in fold_denoise(prefix, runs)
            if matches(found["name"])
        ]
    return cases
