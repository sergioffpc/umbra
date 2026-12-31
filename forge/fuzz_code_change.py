# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Fuzzes the targets that ClusterFuzzLite built, with few API requests.

This file owns the fuzzing corpus: the kept inputs that led a program down
new ways.

Fuzzing. umbra reads bytes that others wrote, from files and from the
network. Bytes that nobody thought of may crash it. Fuzzing looks for them by
trying: it runs one function of umbra on input after input, very fast, and
watches for a crash. The program that does this for one function is a fuzz
target. umbra's targets are in fuzz/, and use libFuzzer.

The corpus. Bytes at random are almost always refused at the first check, so
they never get deep into the code. libFuzzer does better. The target tells it
which parts of the code each input reaches. An input that reaches a part that
none reached before is worth keeping. The kept inputs are the corpus. A new
input is a kept one with a small change:

       ┌──────── keep it, if it reaches new code ◀───────┐
       ▼                                                 │
    corpus ──▶ pick an input ──▶ change it a little ──▶ run the target
                                                         │
                                                         ▼
                                                 a crash is a bug found

Each kept input is a step deeper. A corpus takes long to grow, so a run
starts from the one that earlier runs kept. The seed corpus is the small set
of inputs of the repository, in fuzz/corpus/, for a target to begin with.

Sanitizers. Many errors crash nothing by themselves, such as reading one byte
past the end of a buffer. A sanitizer is a check that the compiler builds
into the program. It stops the program at such an error. ASan finds wrong
uses of memory, and UBSan finds operations that C++ leaves undefined.

What runs this command. ClusterFuzzLite is the tool that fuzzes umbra in CI.
Its build_fuzzers builds the targets, and its run_fuzzers runs them. In the
fuzz workflow's code-change jobs, this command replaces run_fuzzers. The
jobs are fuzz-release, which a nightly run and a release call, and
fuzz-daily-undefined, the daily run under UBSan. build_fuzzers first puts the
targets in GITHUB_WORKSPACE/build-out, each with its seed corpus beside it.
Then this command:

1. downloads each target's kept corpus to build/fuzz/corpus/<target>. That
   corpus is the newest artifact named ``cifuzz-corpus-<target>``, which the
   batch and pruning runs upload. An artifact is a file that a run of CI
   leaves on GitHub. A target without one starts from its seed corpus alone.
2. runs each target in turn, from both corpora, for its share of the time.
   The target runs under the sanitizer it was built with.
3. stops at the first crash that reproduces, that is, that happens again
   with the same input. It copies the input and the target's log to
   build/fuzz/crashes/<target>/<sanitizer>/, and fails. The workflow keeps
   that directory as an artifact of the run.

Why not run_fuzzers. GitHub allows a repository a number of API requests per
hour, its rate limit, which every workflow shares. When a crash reproduces,
run_fuzzers asks whether it is new: whether an earlier build has it too. It
lists the repository's artifacts to find that build. The listing ends only
once it counts the total that the first page announces. When the list comes
up short, it requests empty pages until the limit is spent. The other
workflows then fail.

This command does not ask. A crash fails the job, as one does in run_fuzzers
when it finds no earlier build. The command makes at most two requests for
each target, whatever the targets find: one finds the target's corpus by its
name, and one downloads it. It prints their count at the end.

The command keeps the rest of run_fuzzers' code-change mode:

- the time: the targets share it, and a target that stops early leaves
  its time to the next ones;
- libFuzzer's options: a fixed seed, so that its random choices repeat, no
  length control, so that long inputs come from the start, and at most 25
  seconds and 2560 MB for an input;
- a part of the sanitizers' options that ClusterFuzz sets, with the
  symbolizer that the build puts beside the targets. A symbolizer turns the
  addresses of a crash into functions and lines;
- what fails: a crash, a leak or an input out of memory, once it
  reproduces in one of 10 runs of 100 executions each. An input that times
  out, or does not reproduce, is a warning and fails nothing.

A target that exits with an error and writes no input also fails the job,
with its log. Such a target cannot start, or its run cannot be judged.

The command needs the GitHub Actions variables GITHUB_REPOSITORY and
GITHUB_WORKSPACE. It needs gh, authenticated by GH_TOKEN with
``actions: read``.

Usage: python3 -m forge fuzz --code-change address --total-seconds 120
"""

import argparse
from collections.abc import Mapping, Sequence
import dataclasses
import enum
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from typing import Any
import zipfile

from checks import git
from forge import commands
from forge import github

# Where build_fuzzers puts the targets, under GITHUB_WORKSPACE.
BUILD_OUT = "build-out"
# The name of a target's kept corpus is this prefix and the target's. The
# artifact holds one tar file of the corpus, named after the artifact.
CORPUS_PREFIX = "cifuzz-corpus-"
# Where the command works, in the repository. corpus/ is where the fuzz
# command's default flavor keeps a target's corpus too.
WORK = git.REPO_ROOT / "build" / "fuzz"
# The options of libFuzzer that run_fuzzers' code-change mode gives, for a
# fuzzing run and for a run of one input.
INPUT_OPTIONS = ("-timeout=25", "-rss_limit_mb=2560")
FUZZ_OPTIONS = ("-len_control=0", "-seed=1337", *INPUT_OPTIONS)
# How long a fuzzing run may last past its own time before it is stopped.
STOP_MARGIN_SECONDS = 120
# How many times, and for how long each, an input runs to reproduce. Each
# run executes the input REPRODUCE_RUNS times, as ClusterFuzz does.
REPRODUCE_ATTEMPTS = 10
REPRODUCE_SECONDS = 30
REPRODUCE_RUNS = 100
# The prefixes libFuzzer names an input with: of what fails the job, and of
# an input that times out.
FAILING = ("crash-", "leak-", "oom-")
TIMEOUT = "timeout-"
# The sanitizers' options, of those that ClusterFuzz sets. UBSan halts on
# the first error. It is silent on unsigned overflow: OSS-Fuzz's flags check
# it, but C++ defines it.
ASAN_OPTIONS = (
    "alloc_dealloc_mismatch=0",
    "allocator_may_return_null=1",
    "detect_leaks=1",
    "detect_odr_violation=0",
    "detect_stack_use_after_return=1",
    "handle_abort=1",
    "handle_segv=1",
    "handle_sigbus=1",
    "handle_sigfpe=1",
    "handle_sigill=1",
)
UBSAN_OPTIONS = (
    "halt_on_error=1",
    "print_stacktrace=1",
    "silence_unsigned_overflow=1",
)
COMMON_OPTIONS = ("dedup_token_length=3", "print_summary=1", "symbolize=1")


class Outcome(enum.Enum):
    """How a target's run ends."""

    # It found nothing that fails the job.
    PASSED = "passed"
    # It found a crash that reproduces.
    CRASHED = "crashed"
    # It exited with an error, and wrote no input.
    BROKEN = "broken"


@dataclasses.dataclass
class Api:
    """The GitHub API, through gh, with a count of the requests made.

    Attributes:
        repository: The repository, ``<owner>/<name>``.
        requests: How many requests the command made.
    """

    repository: str
    requests: int = 0

    def newest_artifact(self, name: str) -> dict[str, Any] | None:
        """Returns the newest artifact of the repository with a name.

        The API lists the artifacts of one name newest first, so one page
        of one item holds it.

        Returns:
            The artifact, or None when there is none or it expired.

        Raises:
            github.StepError: The request fails.
        """
        self.requests += 1
        output = github.gh(
            "api",
            "--method",
            "GET",
            f"repos/{self.repository}/actions/artifacts",
            "-f",
            f"name={name}",
            "-F",
            "per_page=1",
        )
        artifacts = json.loads(output)["artifacts"]
        if not artifacts or artifacts[0]["expired"]:
            return None
        return artifacts[0]

    def download(self, artifact: Mapping[str, Any], path: pathlib.Path) -> None:
        """Downloads an artifact's zip archive to a file.

        Raises:
            github.StepError: The request fails.
        """
        self.requests += 1
        identifier = artifact["id"]
        github.gh_download(
            path,
            "api",
            f"repos/{self.repository}/actions/artifacts/{identifier}/zip",
        )


def download_corpus(api: Api, target: str, corpus: pathlib.Path) -> None:
    """Downloads a target's kept corpus into a directory.

    A corpus that cannot be found or read is a warning. The target then
    starts from its seed corpus alone, as in run_fuzzers.
    """
    name = CORPUS_PREFIX + target
    corpus.mkdir(parents=True, exist_ok=True)
    try:
        artifact = api.newest_artifact(name)
        if artifact is None:
            github.warning(f"{target} has no kept corpus, {name}")
            return
        with tempfile.TemporaryDirectory() as temp:
            archive = pathlib.Path(temp) / "corpus.zip"
            api.download(artifact, archive)
            with zipfile.ZipFile(archive) as outer:
                with outer.open(f"{name}.tar") as inner:
                    with tarfile.open(fileobj=inner) as tar:
                        tar.extractall(corpus, filter="data")
    except (
        github.StepError,
        KeyError,
        OSError,
        tarfile.TarError,
        zipfile.BadZipFile,
    ) as error:
        github.warning(f"{target}: the kept corpus cannot be read: {error}")
        return
    count = sum(1 for path in corpus.iterdir() if path.is_file())
    print(f"{target}: {count} inputs in the kept corpus", flush=True)


def unpack_seeds(out: pathlib.Path, target: str, seeds: pathlib.Path) -> None:
    """Unpacks the seed corpus that the build zipped beside a target."""
    seeds.mkdir(parents=True, exist_ok=True)
    archive = out / f"{target}_seed_corpus.zip"
    if not archive.is_file():
        github.warning(f"{target} has no seed corpus, {archive}")
        return
    with zipfile.ZipFile(archive) as zipped:
        zipped.extractall(seeds)


def sanitizer_environment(out: pathlib.Path) -> dict[str, str]:
    """Returns the variables of the sanitizers' options.

    The symbolizer is the one build_fuzzers copies beside the targets, if
    it is there, or else the one on PATH.
    """
    common = list(COMMON_OPTIONS)
    symbolizer = out / "llvm-symbolizer"
    if symbolizer.is_file():
        common.append(f"external_symbolizer_path={symbolizer}")
    return {
        "ASAN_OPTIONS": ":".join([*ASAN_OPTIONS, *common]),
        "UBSAN_OPTIONS": ":".join([*UBSAN_OPTIONS, *common]),
    }


def reproduces(
    binary: pathlib.Path, testcase: pathlib.Path, env: Mapping[str, str]
) -> bool:
    """Returns whether an input fails the target in one of a few runs.

    A run that does not end in time ends the attempts: the input does not
    reproduce.
    """
    for _ in range(REPRODUCE_ATTEMPTS):
        try:
            result = subprocess.run(
                [
                    str(binary),
                    *INPUT_OPTIONS,
                    f"-runs={REPRODUCE_RUNS}",
                    str(testcase),
                ],
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=REPRODUCE_SECONDS,
                check=False,
            )
        except subprocess.TimeoutExpired:
            return False
        if result.returncode:
            return True
    return False


def log_of(target: str) -> pathlib.Path:
    """Returns the file of a target's fuzzing log."""
    return WORK / "logs" / f"{target}.log"


def keep_crash(
    target: str, sanitizer: str, testcase: pathlib.Path, log: pathlib.Path
) -> pathlib.Path:
    """Copies a crash's input, and the log of its run, for the artifact.

    Returns:
        The input's copy, build/fuzz/crashes/<target>/<sanitizer>/<input>.
        The log is beside it, as <input>.log.
    """
    kept = WORK / "crashes" / target / sanitizer
    kept.mkdir(parents=True, exist_ok=True)
    copy = kept / testcase.name
    shutil.copyfile(testcase, copy)
    shutil.copyfile(log, kept / f"{testcase.name}.log")
    return copy


@dataclasses.dataclass(frozen=True)
class Run:
    """What the fuzzing run of every target shares.

    Attributes:
        out: The directory of the targets, build_fuzzers' output.
        sanitizer: The sanitizer the targets were built with.
        env: The environment of the targets.
    """

    out: pathlib.Path
    sanitizer: str
    env: Mapping[str, str]


def fuzz(run: Run, target: str, seconds: int) -> Outcome:
    """Fuzzes one target for a time, and judges what it found.

    libFuzzer adds the inputs it finds to the target's corpus, and writes an
    input that fails the target to build/fuzz/inputs/<target>/. The run's
    output goes to build/fuzz/logs/<target>.log, then to standard output.
    """
    binary = run.out / target
    inputs = WORK / "inputs" / target
    shutil.rmtree(inputs, ignore_errors=True)
    inputs.mkdir(parents=True)
    log = log_of(target)
    log.parent.mkdir(parents=True, exist_ok=True)
    command = [
        str(binary),
        *FUZZ_OPTIONS,
        f"-max_total_time={seconds}",
        f"-artifact_prefix={inputs}/",
        str(WORK / "corpus" / target),
        str(WORK / "seeds" / target),
    ]
    print(
        f"{target}: fuzzing for {seconds} s under {run.sanitizer}", flush=True
    )
    status: int | None
    with open(log, "wb") as output:
        try:
            status = subprocess.run(
                command,
                env=run.env,
                stdout=output,
                stderr=subprocess.STDOUT,
                timeout=seconds + STOP_MARGIN_SECONDS,
                check=False,
            ).returncode
        except subprocess.TimeoutExpired:
            status = None
    sys.stdout.write(log.read_text(encoding="utf-8", errors="replace"))
    sys.stdout.flush()
    return judge(run, target, status, sorted(inputs.iterdir()))


def judge(
    run: Run, target: str, status: int | None, found: list[pathlib.Path]
) -> Outcome:
    """Returns what a target's run found, and keeps a crash that reproduces.

    Args:
        run: What the runs share.
        target: The target.
        status: The run's exit status; None when it was stopped.
        found: The inputs that libFuzzer wrote, by name.
    """
    if status is None:
        github.warning(f"{target} did not stop in time, and was stopped")
        return Outcome.PASSED
    failing = [path for path in found if path.name.startswith(FAILING)]
    if failing:
        testcase = failing[0]
        if not reproduces(run.out / target, testcase, run.env):
            github.warning(f"{target}: {testcase.name} does not reproduce")
            return Outcome.PASSED
        copy = keep_crash(target, run.sanitizer, testcase, log_of(target))
        github.error(
            f"{target} fails under {run.sanitizer}, on the input {copy}."
            " The input and the run's log are an artifact of the run.",
            title="fuzz",
        )
        return Outcome.CRASHED
    if any(path.name.startswith(TIMEOUT) for path in found):
        github.warning(f"{target}: an input times out")
        return Outcome.PASSED
    if status:
        github.error(
            f"{target} exited with status {status}, and kept no input",
            title="fuzz",
        )
        return Outcome.BROKEN
    return Outcome.PASSED


def fuzz_all(run: Run, targets: Sequence[str], total_seconds: int) -> bool:
    """Fuzzes the targets in turn, until the first crash that reproduces.

    Each target has at least an equal share of the time. A target that
    stops early leaves the rest of its share to the next ones. For example,
    three targets share 600 s, and the first stops after 100 s. The other
    two then have (600 − 100) / 2 = 250 s each, not 200 s.

    Returns:
        Whether every target ran and passed.
    """
    remaining = float(total_seconds)
    floor = total_seconds // len(targets)
    passed = True
    for index, target in enumerate(targets):
        seconds = max(int(remaining) // (len(targets) - index), floor)
        start = time.monotonic()
        outcome = fuzz(run, target, seconds)
        remaining -= time.monotonic() - start
        if outcome is Outcome.CRASHED:
            return False
        passed = passed and outcome is Outcome.PASSED
    return passed


def main(argv: Sequence[str] | None = None) -> int:
    """Fuzzes the targets that build_fuzzers built.

    Args:
        argv: The arguments without the program name: --sanitizer and
            --total-seconds.

    Returns:
        The process exit status: 0 when no target fails, 1 otherwise.

    Raises:
        github.StepError: A GitHub Actions variable is unset.
    """
    parser = argparse.ArgumentParser(prog="forge.fuzz_code_change")
    parser.add_argument(
        "--sanitizer", choices=commands.FUZZ_SANITIZERS, required=True
    )
    parser.add_argument("--total-seconds", type=int, required=True)
    args = parser.parse_args(argv)
    api = Api(github.variable("GITHUB_REPOSITORY"))
    out = pathlib.Path(github.variable("GITHUB_WORKSPACE")) / BUILD_OUT
    targets = commands.FUZZ_TARGETS
    missing = [target for target in targets if not (out / target).is_file()]
    if missing:
        names = ", ".join(missing)
        raise github.StepError(
            f"{out} lacks the targets {names}: build_fuzzers builds them first"
        )
    for target in targets:
        download_corpus(api, target, WORK / "corpus" / target)
        unpack_seeds(out, target, WORK / "seeds" / target)
    run = Run(
        out,
        args.sanitizer,
        {**os.environ, **sanitizer_environment(out)},
    )
    passed = fuzz_all(run, targets, args.total_seconds)
    github.notice(f"{api.requests} requests to the GitHub API", title="fuzz")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
