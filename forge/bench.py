# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs the benchmarks of the release build and files their results.

A benchmark measures how long a piece of umbra takes. A case is one such
piece, with its size and its settings. This command runs the cases, and
files their times, so that the times of two commits can be compared
(forge/bench_compare.py).

Two tiers of cases run:

- The micro tier times small pieces of code, such as one kernel. Its cases
  are C++, written with the library Google Benchmark, and are built into the
  benchmark executables of build/release/bin.
- The macro tier renders whole scenes with umbra, and reads the times that
  umbra's own report gives (forge/bench_macro.py).

forge/bench_scenes.py first generates the scenes. The macro tier renders
them, and some micro cases open them too.

Why a case repeats. The same code never takes the same time twice, because
the machine does other work meanwhile. So each case runs several times, its
repetitions. The command files all their times, and three numbers that sum
them up: the median, which is the middle one, and the quartiles, which bound
the middle half of them (benchmarks/micro.h).

The results file. Every case of both tiers goes into one JSON file,
build/bench/results/<date>-<commit>-<machine>.json. Its name holds:

- the date and time when the run started, UTC, ``YYYYMMDDTHHMMSSZ``;
- the first 12 digits of the commit that the benchmarks were built from,
  with ``-dirty`` when the tree had uncommitted changes;
- the machine key.

The machine key. A time means something only beside another of the same
machine. The key is a hash, a short code computed from what makes a machine
fast or slow: the CPU's model, its cores, the GPUs, and the architecture that
the build targets. Machines that differ in one of these get different keys.
So nobody compares their times by mistake, nor those of x86-64 and arm64.

The file holds these fields:

- ``schema``: 1, the version of this layout;
- ``date``, as ``YYYY-MM-DDTHH:MM:SSZ``, and ``commit``, in full;
- ``suite``, ``label`` and ``machine``, the machine key;
- ``context``: what the run measured on, such as the CPU, the build and the
  file system (benchmarks/main.cc);
- ``cases``: the cases.

Each case holds these fields:

- ``name``, ``tier`` (``micro`` or ``macro``) and ``executable``;
- ``seconds``: the time of an iteration in each repetition, or of a phase
  in each run for a macro case. An iteration is one pass of the code that
  the case times. A repetition makes many and gives their mean time;
- ``median``, ``q1`` and ``q3`` of those times. When a quartile falls
  between two times, it is interpolated: taken in proportion between them.
  The rule is Hyndman and Fan's definition 7, as in benchmarks/micro.cc;
- ``counters``: the median of each counter over the repetitions. A counter
  is another number that a case reports, such as the rays per second.

A run of the macro tier alone has no benchmark executable to give the
context. It asks one with ``--umbra_context``, which runs no case.

The suites say how much to run:

- ``quick``: the micro defaults, 5 repetitions after a 0.5 s warm-up, and
  3 renders of each scene after one dropped;
- ``full``: 10 repetitions, the cases' larger sizes, and 7 renders;
- ``smoke``: every case once, without warm-up, to catch a case that
  crashes; its numbers mean nothing.

The cases also get the suite in the environment variable UMBRA_BENCH_SUITE
(benchmarks/micro.h).

What the command refuses. Only the numbers of a Release build count, since
that is the build that users run. The command refuses a run of another build
type. It also warns when the processor may slow down. The frequency governor
is the part of Linux that sets the processor's clock. Every governor other
than ``performance`` lets the clock drop between repetitions, and the times
then vary for no reason of the code's.

A case that fails, or an executable that crashes, fails the command. A
slower number never does.

Source:

- Rob J. Hyndman and Yanan Fan, "Sample Quantiles in Statistical Packages",
  The American Statistician 50(4), 1996, doi:10.1080/00031305.1996.10473566;
  definition 7.

Usage: python3 -m forge bench [--suite quick|full|smoke] [--label gpu]
    [--tier micro|macro] [--filter REGEX]
"""

import argparse
from collections.abc import Mapping, Sequence
import datetime
import hashlib
import json
import os
import pathlib
import shlex
import statistics
import subprocess
import sys
import tempfile
from typing import Any

from checks import git
from forge import bench_macro
from forge import bench_scenes
from forge import github

RESULTS_DIR = git.REPO_ROOT / "build" / "bench" / "results"
BIN_DIR = git.REPO_ROOT / "build" / "release" / "bin"
# The version of the results file's layout.
SCHEMA = 1
SUITES = ("quick", "full", "smoke")
TIERS = ("micro", "macro")
LABELS = ("gpu",)
# The executable of the cases that need a GPU. --label gpu runs only this
# executable. A run without a label leaves it out.
GPU_EXECUTABLE = "umbra_device_gpu_benchmarks"
# The flags of each suite, on top of the defaults of benchmarks/main.cc.
SUITE_FLAGS = {
    "quick": (),
    "full": ("--benchmark_repetitions=10",),
    "smoke": (
        "--benchmark_repetitions=1",
        "--benchmark_min_warmup_time=0",
        "--benchmark_min_time=1x",
        "--benchmark_enable_random_interleaving=false",
    ),
}
# The context fields that the machine key hashes: what makes one machine's
# numbers incomparable with another's.
MACHINE_FIELDS = ("cpu_model", "cpu_cores", "gpu", "umbra_arch")
# The governor that holds the CPU clock high.
STEADY_GOVERNOR = "performance"
# Seconds per unit of Google Benchmark's time_unit.
TIME_UNITS = {"ns": 1e-9, "us": 1e-6, "ms": 1e-3, "s": 1.0}
# The fields of an iteration run that are not counters.
RUN_FIELDS = frozenset(
    (
        "name",
        "family_index",
        "per_family_instance_index",
        "run_name",
        "run_type",
        "repetitions",
        "repetition_index",
        "threads",
        "iterations",
        "real_time",
        "cpu_time",
        "time_unit",
        "aggregate_name",
        "aggregate_unit",
        "error_occurred",
        "error_message",
        "label",
    )
)


def machine_key(context: Mapping[str, str]) -> str:
    """Returns the key of the machine that a run's context describes.

    Args:
        context: The run's context: MACHINE_FIELDS are read, "unknown" when
            missing.

    Returns:
        12 hexadecimal digits of the SHA-256 of the fields. The fields are
        hashed as JSON, which marks where each one ends. Without the marks,
        the fields "a" and "bc" would hash as "ab" and "c" do.
    """
    fields = [context.get(name, "unknown") for name in MACHINE_FIELDS]
    digest = hashlib.sha256(json.dumps(fields).encode())
    return digest.hexdigest()[:12]


def quartiles(values: Sequence[float]) -> tuple[float, float, float]:
    """Returns the first quartile, the median and the third of `values`.

    One quarter of the sorted values lies up to the first quartile, one half
    up to the median, and three quarters up to the third. When a quartile
    falls between two values, it lies in proportion between them (Hyndman and
    Fan's definition 7). For example, the quartiles of 1, 2, 3 and 4 are
    1.75, 2.5 and 3.25. A single value is all three.
    """
    if len(values) == 1:
        return values[0], values[0], values[0]
    q1, median, q3 = statistics.quantiles(values, n=4, method="inclusive")
    return q1, median, q3


def summary(seconds: Sequence[float]) -> dict[str, Any]:
    """Returns the times of a case's repetitions with their quartiles."""
    q1, median, q3 = quartiles(seconds)
    return {"seconds": list(seconds), "median": median, "q1": q1, "q3": q3}


class RunError(Exception):
    """A case failed, or an executable's output cannot be read."""


def cases(output: Mapping[str, Any], executable: str) -> list[dict[str, Any]]:
    """Returns the cases of an executable's JSON output, in the results'
    layout.

    The cases that were skipped are left out.

    Args:
        output: The JSON that Google Benchmark wrote.
        executable: The executable's name.

    Raises:
        RunError: A case reported an error.
    """
    runs: dict[str, list[Mapping[str, Any]]] = {}
    for run in output.get("benchmarks", []):
        if run.get("error_occurred"):
            name = run.get("name")
            message = run.get("error_message")
            raise RunError(f"{executable}: {name}: {message}")
        # A case skipped with a message (SkipWithMessage) does not run. Its
        # time is 0, and it has nothing to file.
        if run.get("run_type", "iteration") != "iteration" or run.get(
            "skipped"
        ):
            continue
        runs.setdefault(run["run_name"], []).append(run)
    found = []
    for name, repetitions in runs.items():
        seconds = [
            run["real_time"] * TIME_UNITS[run["time_unit"]]
            for run in repetitions
        ]
        counters: dict[str, list[float]] = {}
        for run in repetitions:
            for counter, value in run.items():
                if counter not in RUN_FIELDS and isinstance(
                    value, (int, float)
                ):
                    counters.setdefault(counter, []).append(value)
        found.append(
            {
                "name": name,
                "tier": "micro",
                "executable": executable,
                **summary(seconds),
                "counters": {
                    counter: statistics.median(values)
                    for counter, values in counters.items()
                },
            }
        )
    return found


def executables(label: str | None) -> list[pathlib.Path]:
    """Returns the benchmark executables that a run with `label` runs.

    Raises:
        RunError: The build has no benchmark executable, or the label is
            gpu and the build has no GPU benchmarks. The macro tier needs an
            executable too: the check of the build type and the warning
            about the governor read its context.
    """
    every = sorted(BIN_DIR.glob("umbra_*_benchmarks"))
    if label == "gpu":
        gpu = [path for path in every if path.name == GPU_EXECUTABLE]
        if not gpu:
            raise RunError(
                f"{GPU_EXECUTABLE} was not built: the build has no GPU module"
            )
        return gpu
    chosen = [path for path in every if path.name != GPU_EXECUTABLE]
    if not chosen:
        raise RunError(
            f"no benchmark executable in {BIN_DIR}: build the release preset"
        )
    return chosen


def run_executable(
    path: pathlib.Path, suite: str, pattern: str | None
) -> dict[str, Any] | None:
    """Runs a benchmark executable, its console output shown as it runs.

    Returns:
        Its JSON output; None when it ran no case.

    Raises:
        RunError: It failed, or its output cannot be read.
    """
    with tempfile.TemporaryDirectory() as scratch:
        out = pathlib.Path(scratch) / "out.json"
        args = [
            str(path.relative_to(git.REPO_ROOT)),
            f"--benchmark_out={out}",
            "--benchmark_out_format=json",
            *SUITE_FLAGS[suite],
            *([f"--benchmark_filter={pattern}"] if pattern else []),
        ]
        command = shlex.join(args)
        print(f"+ UMBRA_BENCH_SUITE={suite} {command}", file=sys.stderr)
        sys.stdout.flush()
        status = subprocess.run(
            args,
            cwd=git.REPO_ROOT,
            env={**os.environ, "UMBRA_BENCH_SUITE": suite},
            check=False,
        ).returncode
        if status:
            raise RunError(f"{path.name} exited with status {status}")
        if not out.is_file() or out.stat().st_size == 0:
            return None
        try:
            return json.loads(out.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as error:
            raise RunError(
                f"{path.name}: unreadable output: {error}"
            ) from error


def machine_context(path: pathlib.Path) -> dict[str, str]:
    """Returns the context that the benchmark executable `path` records.

    The executable runs no case. A run of the macro tier alone uses this
    context.

    Raises:
        RunError: It failed, or its output cannot be read.
    """
    printed = subprocess.run(
        [str(path), "--umbra_context"],
        capture_output=True,
        text=True,
        check=False,
    )
    if printed.returncode:
        raise RunError(f"{path.name} exited with status {printed.returncode}")
    try:
        return dict(json.loads(printed.stdout).get("context", {}))
    except json.JSONDecodeError as error:
        raise RunError(f"{path.name}: unreadable context: {error}") from error


def check_build_type(context: Mapping[str, str]) -> None:
    """Refuses the numbers of a build other than Release.

    Raises:
        RunError: The build type is not Release.
    """
    build_type = context.get("umbra_build_type", "unknown")
    if build_type != "Release":
        raise RunError(
            f"the benchmarks were built as {build_type}: numbers count only"
            " from the release preset"
        )


def warn_of_governor(context: Mapping[str, str]) -> None:
    """Warns when the CPU frequency governor lets the clock drop."""
    governor = context.get("cpu_governor", "unknown")
    if governor != STEADY_GOVERNOR:
        github.warning(
            f"the CPU frequency governor is {governor}, not"
            f" {STEADY_GOVERNOR}: the clock may drop between repetitions"
        )


def results_path(when: datetime.datetime, commit: str, machine: str) -> str:
    """Returns the name of the results file of a run."""
    short = commit.removesuffix("-dirty")[:12]
    if commit.endswith("-dirty"):
        short += "-dirty"
    return f"{when:%Y%m%dT%H%M%SZ}-{short}-{machine}.json"


def parse_args(argv: Sequence[str] | None) -> argparse.Namespace:
    """Parses the command line of a run."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--suite", choices=SUITES, default="quick")
    parser.add_argument("--label", choices=LABELS)
    parser.add_argument("--tier", choices=TIERS)
    parser.add_argument("--filter", dest="pattern", metavar="REGEX")
    args = parser.parse_args(argv)
    if args.tier == "macro" and args.label == "gpu":
        parser.error("the macro tier renders on CPU devices alone")
    return args


def main(argv: Sequence[str] | None = None) -> int:
    """Runs the benchmarks the command line selects and files the results.

    Args:
        argv: The arguments without the program name: --suite, --label,
            --tier and --filter.

    Returns:
        The process exit status: 0 when every case ran, 1 otherwise.
    """
    args = parse_args(argv)
    when = datetime.datetime.now(datetime.timezone.utc)
    context: dict[str, str] = {}
    found: list[dict[str, Any]] = []
    try:
        # The micro tier's session cases open the generated scenes too.
        for name in bench_scenes.SCENES:
            bench_scenes.generate(name)
        paths = executables(args.label)
        for path in paths if args.tier in (None, "micro") else []:
            output = run_executable(path, args.suite, args.pattern)
            if output is None:
                continue
            if not context:
                context = dict(output.get("context", {}))
                warn_of_governor(context)
            check_build_type(output.get("context", {}))
            found.extend(cases(output, path.name))
        if args.tier in (None, "macro") and args.label is None:
            if not context:
                context = machine_context(paths[0])
                warn_of_governor(context)
                check_build_type(context)
            found.extend(bench_macro.measure(args.suite, args.pattern))
    except (RunError, bench_macro.MacroError, bench_scenes.SceneError) as error:
        github.error(str(error))
        return 1
    if not found:
        print("No case ran: nothing to file.")
        return 0
    commit = context.get("umbra_commit", "unknown")
    machine = machine_key(context)
    results = {
        "schema": SCHEMA,
        "date": f"{when:%Y-%m-%dT%H:%M:%SZ}",
        "commit": commit,
        "suite": args.suite,
        "label": args.label,
        "machine": machine,
        "context": context,
        "cases": found,
    }
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    path = RESULTS_DIR / results_path(when, commit, machine)
    path.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(
        f"Results filed in {path.relative_to(git.REPO_ROOT)}: {len(found)}"
        " case(s)."
    )
    return 0
