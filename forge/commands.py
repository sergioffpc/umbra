# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The table of forge's commands, the steps of each, and how they run.

Commands and flavors. forge has one command per domain: build, check, bench,
image and so on. Each way to run a command is one of its flavors. The default
flavor runs with no flag, and the others each have a flag. So ``check`` tests
one preset, and ``check --all`` runs everything to run before a pull request.
A preset is a named set of build options, from CMakePresets.json.

The table. COMMANDS holds each command (Command) with its flavors (Flavor).
A flavor has its options (Arg), its help, an example and a function that
writes its steps. forge.cli writes the command line and its help from the
table, and forge.completion writes the shell completion.

Steps. A step is one program to run, or one module to call. The function of a
flavor runs nothing: it takes the options of the command line (Options), and
returns a list of steps. For example, ``check --preset asan`` gives three:

  + cmake --preset asan                          write the build files
  + ... cmake --build --preset asan              compile
  + ctest --preset asan --parallel 16            run the tests

forge then runs the steps in order, and stops at the first that fails. It
prints each one to stderr before it runs, after the prefix ``+ ``, so a
developer can copy the line and run it alone. A step is one of three kinds:

- a Program: a program that runs as a subprocess from the repository root,
  such as cmake, ctest or a script. It shows as its command line, after the
  environment variables it sets.
- a Call: a module of ``checks`` or ``forge`` that forge imports and calls
  with an explicit argv. It shows as its module and arguments.
- a Findings: steps whose failures also go to a file as JSON records (see
  ``checks.report``). ``lint --json FILE`` uses it. Only the steps inside it
  show.

The options select the steps too:

- ``check --preset asan --label gpu`` runs the labeled tests under
  compute-sanitizer, NVIDIA's checker of GPU code;
- ``check --since BASE`` runs only the tests a change needs (see check).
"""

from collections.abc import Callable, Mapping, Sequence
import dataclasses
import enum
import importlib
import os
import pathlib
import shlex
import subprocess
import sys

from checks import git
from checks import report as failures
from forge import bench as bench_module
from forge import github
from forge import layer_image as layer_image_module
from forge import release_assets as release_assets_module

BUILD_DIR = git.REPO_ROOT / "build"
# The exit status of a program that cannot start.
NOT_FOUND_STATUS = 127
# ccache's variable that names the file where it logs the result of each
# compile (see Compile).
CCACHE_STATSLOG = "CCACHE_STATSLOG"


class Preset(enum.StrEnum):
    """The CMake presets that the commands run."""

    DEBUG = "debug"
    RELEASE = "release"
    ASAN = "asan"
    TSAN = "tsan"
    RTSAN = "rtsan"
    COVERAGE = "coverage"
    # A build preset only: it writes the coverage report.
    COVERAGE_REPORT = "coverage-report"
    FUZZ = "fuzz"


# The presets that build accepts: debug, or release (LTO).
BUILD_PRESETS = (Preset.DEBUG, Preset.RELEASE)
# The presets that check tests, in the order check --all runs them, and the
# build trees that audit accepts. The last three each build umbra with
# sanitizers: checks that the compiler adds to the program, which stop it at a
# mistake while the tests run (cmake/UmbraSanitizers.cmake).
# - asan: reads and writes outside the memory that the code owns, memory never
#   freed, and undefined behavior.
# - tsan: two threads that touch the same data at once with no lock.
# - rtsan: a function declared nonblocking that allocates memory, takes a lock
#   or waits.
CHECK_PRESETS = (
    Preset.DEBUG,
    Preset.RELEASE,
    Preset.ASAN,
    Preset.TSAN,
    Preset.RTSAN,
)
# The build trees that have the GPU module, on amd64 and arm64 alike: the
# sanitizer presets leave it out.
GPU_PRESETS = (Preset.DEBUG, Preset.RELEASE)
# The checks of the ELF files of a build tree, shared with the deps workflow.
# An ELF file is a program or a library in the format of Linux.
ELF_CHECKS = ("forge.no_gcc_runtime", "forge.no_libcuda")

# The fuzz targets of umbra's own parsers (fuzz/). To fuzz a parser is to give
# it a great many inputs made by chance, and see whether one crashes it. A
# target is the program that does so for one parser. It makes its inputs by
# changing those of its seed corpus, the files of fuzz/corpus/<target>/.
FUZZ_TARGETS = (
    "mdns_records_fuzzer",
    "cluster_connection_fuzzer",
    "remote_protocol_fuzzer",
    "ies_profile_fuzzer",
    "ies_tilt_fuzzer",
    "checkpoint_fuzzer",
)
# How long fuzz runs each target by default, in seconds.
FUZZ_SECONDS = 60
# The sanitizers that ClusterFuzzLite builds the targets with for the fuzz
# workflow.
FUZZ_SANITIZERS = ("address", "undefined")
# The variables that ClusterFuzzLite's compile sets for fuzz --oss-fuzz:
# - the compiler and its sanitizer and coverage flags, which CMake takes from
#   the environment;
# - the flags that link libFuzzer;
# - where the sources are (SRC);
# - where to build (WORK);
# - where to put the targets (OUT).
OSS_FUZZ_VARIABLES = (
    "CXX",
    "CXXFLAGS",
    "LIB_FUZZING_ENGINE",
    "SRC",
    "WORK",
    "OUT",
)
# The dependencies of the fuzz targets that fuzz --oss-fuzz builds, with the
# options of each configure. fuzz --oss-fuzz builds each dependency from
# SRC/deps/<name>, where .clusterfuzzlite/Dockerfile copies its submodule.
# mdns asks for a CMake older than 3.5, and CMake 4 has no compatibility with
# it. OpenQMC installs its headers only, with its scalar code: the fuzz build
# sets no -march.
OSS_FUZZ_DEPENDENCIES = {
    "Imath": (
        "-DBUILD_SHARED_LIBS=OFF",
        "-DBUILD_TESTING=OFF",
        "-DIMATH_INSTALL_PKG_CONFIG=OFF",
    ),
    "mdns": ("-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DMDNS_BUILD_EXAMPLE=OFF"),
    "openqmc": (
        "-DOPENQMC_BUILD_TOOLS=OFF",
        "-DOPENQMC_BUILD_TESTING=OFF",
        "-DOPENQMC_ENABLE_BINARY=OFF",
        "-DOPENQMC_ARCH_TYPE=Scalar",
    ),
}

# The program that rewrites the reference images of tests/references/. It
# lives in the build tree of the release preset, the one preset that renders
# them. UMBRA_ENV is the environment that umbra requires, and the program
# passes it on to umbra.
WRITE_REFERENCES = "umbra_write_references"
REFERENCES_PROGRAM = (
    BUILD_DIR / Preset.RELEASE / "tests" / "references" / WRITE_REFERENCES
)
UMBRA_ENV = {"USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY": "1"}

# The CTest labels of the tests that the test presets leave out: those that
# need a GPU. CTest is CMake's runner of tests, and a label is a word that a
# test carries, by which CTest selects it.
CTEST_LABELS = ("gpu",)

# The issuer of the OIDC tokens of GitHub Actions jobs. Such a token is a
# short-lived proof that GitHub gives a job of which workflow it runs. cosign
# signs an image under that identity (see sign).
OIDC_ISSUER = "https://token.actions.githubusercontent.com"


@dataclasses.dataclass(frozen=True)
class Options:
    """The options of a command line, each named after its option.

    An option that the command line does not give keeps its default here.

    Attributes:
        preset: The preset that build, check and audit configure, build, test
            or check.
        label: A regular expression. When given, check runs only the tests
            with a matching CTest label, from the build tree. Otherwise
            check runs the test preset, which leaves out the tests of
            CTEST_LABELS.
        test_filter: A regular expression. When given, check runs only the
            tests whose CTest name matches.
        verbose: Whether the tools print as much as they can. The
            configure prints its messages down to TRACE, the build prints
            every command it runs, and ctest prints every test's output.
        since: The commit that lint compares HEAD with. lint then lints only
            what changed since; None lints every file. For check, the commit
            whose changes since select the tests to run; None runs every
            test.
        only: The one check of lint that runs: descriptions, modules, tense,
            visibility or comment-only; None for every check.
        json: The file that lint also writes its failures to as JSON
            records, ``-`` for standard output; None for none.
        junit: The file that check has ctest write its JUnit report to;
            None for none.
        summary: The JSON records that lint --summary, or the JUnit report
            that check --summary, writes to the job's summary.
        check: Whether format only checks, failing when it would change a
            file.
        fuzz_target: The fuzz target to run; None for every one.
        fuzz_seconds: How long fuzz runs each target, in seconds.
        code_change: The sanitizer that fuzz --code-change runs the targets
            of ClusterFuzzLite's build under; None for the other flavors.
        total_seconds: How long fuzz --code-change fuzzes, in seconds,
            shared by the targets.
        suite: The suite of bench: quick, full or smoke.
        bench_label: The label of the bench cases to run, gpu; None for the
            cases that need no GPU.
        tier: The tier of the bench cases to run; None for both.
        bench_filter: A regular expression the names of the bench cases to
            run match; None for every case.
        compare: The two runs that bench compares, BASE and NEW, each a
            results file or a commit.
        markdown: The file that bench --compare also appends its table to.
        no_gcc_runtime: The files and directories whose ELF files audit
            checks for a GCC runtime.
        no_libcuda: The files and directories whose ELF files audit checks
            for the CUDA driver.
        no_sve: The files and directories whose arm64 ELF files audit
            checks for SVE instructions.
        pin: The deps image that the current inputs hash to, whose pin in
            the devcontainer deps --pin checks.
        pin_devcontainer: The deps image that deps --pin-devcontainer pins.
        pin_tag: Its tag.
        pin_published: Whether the run that pins the image published it, so
            that deps --pin-devcontainer dispatches the branch's workflows
            whatever the pin.
        branch: The branch that deps --pin-devcontainer pins the image on.
            For ci --dispatch, the branch that the ci workflow runs on. For
            release --branch, the release or hotfix branch to check; None
            checks that of the GitHub Actions run.
        base: The base branch of the pull requests of deps
            --bump-submodules.
        pr_label: Their label.
        issue_label: The label of the report issue that deps
            --check-downloads keeps; empty to only print the report.
        checkout_submodules: The image layer whose submodules deps
            --checkout-submodules checks out.
        touch: Whether deps --checkout-submodules gives the files of each
            submodule its commit time.
        vulnerability_ignores: Whether deps --vulnerability-ignores checks
            the vulnerabilities the scanners ignore.
        release_sbom: The file that deps --release-sbom writes the latest
            release's SBOM to.
        release_sbom_penumbra: Whether deps --release-sbom writes the SBOM of
            the penumbra image, rather than umbra's.
        layer: The image layer whose reference image --layer computes.
        arch: The architecture whose platform image image --layer also
            names. For release --assets, the architecture of the platform
            image that the assets describe; None for the image index.
        manifest_list: The layer image whose manifest list image
            --manifest-list pushes.
        published: The image that image --published looks up.
        buildkit_cache: load or save, for image --buildkit-cache.
        builder: The buildx builder of the cache mount.
        cache_id: The id of the cache mount.
        cache_target: Where the Dockerfile mounts it.
        from_dir: The directory that the cache mount loads, if any.
        from_package: The package whose image the cache mount loads, if any.
        to_dir: The directory that the cache mount saves to, if any.
        to_package: The package whose image the cache mount saves to, if
            any.
        tag_image: The pushed image, IMAGE@DIGEST, that image --tag tags,
            and its references, comma-separated.
        sign: The pushed image, IMAGE@DIGEST, that image --sign signs.
        bundle: The file that image --sign writes the Sigstore bundle of the
            signature to, if any.
        verify: The references, comma-separated, whose signatures image
            --verify verifies.
        sbom: The release image whose SBOM image --sbom writes.
        output: The file that image --sbom writes.
        release_tag: The release tag that release --tag checks; None for
            that of the GitHub Actions run.
        release_image: The release image, in docker or in its registry,
            whose contract release --image checks.
        assets: The directory of the GitHub Release's assets and notes that
            release --assets writes.
        provenance: The bundle of the image's build provenance attestation,
            for release --assets; None in a dry run.
        signature: The bundle of the image's signature, for release
            --assets; None in a dry run.
        assets_sbom: The SBOM of the platform image, for release --assets.
        index: The release image's repository and the directory of its
            assets, for release --index.
        github: The directory of the assets and notes that release --github
            publishes.
        penumbra_assets: Whether release --assets writes those of the
            penumbra image.
        wheel: The directory that release --wheel writes penumbra's wheel
            into.
        penumbra_image: The penumbra image, in docker or in its registry,
            whose contract release --penumbra-image checks.
        penumbra_sbom: The penumbra image and the file of its SBOM, for
            release --penumbra-sbom.
        shell: The shell whose completion script completion prints.
    """

    preset: Preset = Preset.DEBUG
    label: str | None = None
    test_filter: str | None = None
    verbose: bool = False
    since: str | None = None
    only: str | None = None
    json: str | None = None
    junit: str | None = None
    summary: str = ""
    check: bool = False
    fuzz_target: str | None = None
    fuzz_seconds: int = FUZZ_SECONDS
    code_change: str | None = None
    total_seconds: int = 0
    suite: str = "quick"
    bench_label: str | None = None
    tier: str | None = None
    bench_filter: str | None = None
    compare: tuple[str, ...] = ()
    markdown: str | None = None
    no_gcc_runtime: tuple[str, ...] = ()
    no_libcuda: tuple[str, ...] = ()
    no_sve: tuple[str, ...] = ()
    pin: str = ""
    pin_devcontainer: str = ""
    pin_tag: str = ""
    pin_published: bool = False
    branch: str | None = None
    base: str = ""
    pr_label: str = ""
    issue_label: str = ""
    checkout_submodules: str = ""
    touch: bool = False
    vulnerability_ignores: bool = False
    release_sbom: str = ""
    release_sbom_penumbra: bool = False
    layer: str = ""
    arch: str | None = None
    manifest_list: str = ""
    published: str = ""
    buildkit_cache: str = ""
    builder: str = ""
    cache_id: str = ""
    cache_target: str = ""
    from_dir: str | None = None
    from_package: str | None = None
    to_dir: str | None = None
    to_package: str | None = None
    tag_image: tuple[str, ...] = ()
    sign: str = ""
    bundle: str | None = None
    verify: str = ""
    sbom: str = ""
    output: str = ""
    release_tag: str | None = None
    release_image: str = ""
    assets: str = ""
    provenance: str | None = None
    signature: str | None = None
    assets_sbom: str | None = None
    index: tuple[str, ...] = ()
    github: str = ""
    penumbra_assets: bool = False
    wheel: str = ""
    penumbra_image: str = ""
    penumbra_sbom: tuple[str, ...] = ()
    shell: str = ""

    def with_preset(self, preset: Preset) -> "Options":
        """Returns these options with another preset."""
        return dataclasses.replace(self, preset=preset)

    def configure_flags(self) -> list[str]:
        """Returns the flags of the configure."""
        return ["--log-level=TRACE"] if self.verbose else []

    def build_flags(self) -> list[str]:
        """Returns the flags of a build."""
        return ["--verbose"] if self.verbose else []

    def test_flags(self) -> list[str]:
        """Returns the flags of ctest."""
        return ["--extra-verbose"] if self.verbose else []


@dataclasses.dataclass(frozen=True)
class Program:
    """A program run as a subprocess from the repository root.

    Attributes:
        args: The program and its arguments.
        env: Environment variables set on top of the inherited environment.
    """

    args: Sequence[str]
    env: Mapping[str, str] = dataclasses.field(default_factory=dict)

    def __str__(self) -> str:
        assignments = [
            f"{name}={shlex.quote(value)}" for name, value in self.env.items()
        ]
        return " ".join([*assignments, shlex.join(self.args)])

    def run(self) -> int:
        """Runs the program.

        Returns:
            Its exit status; 128 plus the signal number when a signal
            killed it, and 127 when it cannot start.
        """
        sys.stdout.flush()
        env = {**os.environ, **self.env} if self.env else None
        try:
            status = subprocess.run(
                self.args, cwd=git.REPO_ROOT, env=env, check=False
            ).returncode
        except OSError as error:
            print(f"forge: {self.args[0]}: {error.strerror}", file=sys.stderr)
            return NOT_FOUND_STATUS
        return 128 - status if status < 0 else status


def report_compiles(log: pathlib.Path) -> None:
    """Prints ccache's counts of the compiles that ``log`` holds.

    The counts are the hits, the misses and the hit rate. A build that
    compiles nothing, or compiles without ccache, writes no log, and the
    function says so instead.
    """
    if not log.is_file():
        print("ccache: no compile to report", flush=True)
        return
    try:
        subprocess.run(
            ["ccache", "--show-log-stats"],
            cwd=git.REPO_ROOT,
            env={**os.environ, CCACHE_STATSLOG: str(log)},
            check=False,
        )
    except OSError as error:
        print(f"forge: ccache: {error.strerror}", file=sys.stderr)


@dataclasses.dataclass(frozen=True)
class Compile(Program):
    """A program that compiles, followed by ccache's report of its compiles.

    ccache keeps the result of each compile. When the same source comes again
    with the same flags and compiler, it gives back the kept result, a hit,
    and the compiler does not run. The report says how many compiles were
    hits.

    ccache's own counters cannot tell. They lie in the cache directory, which
    every worktree shares, so they also count the builds of the others. So
    ccache logs this program's compiles in a file of the program's own, the
    one that ``CCACHE_STATSLOG`` of ``env`` names. The report counts that
    file alone. It is printed whether the program passes or fails.
    """

    def run(self) -> int:
        """Runs the program, then prints the report.

        Returns:
            The program's exit status.
        """
        log = pathlib.Path(self.env[CCACHE_STATSLOG])
        log.unlink(missing_ok=True)
        status = super().run()
        report_compiles(log)
        return status


@dataclasses.dataclass(frozen=True)
class Call:
    """A module of ``checks`` or ``forge`` called in this process.

    Attributes:
        module: The module's name; its ``main(argv)`` returns an exit status.
        argv: The command-line arguments passed to ``main``.
    """

    module: str
    argv: Sequence[str] = ()

    def __str__(self) -> str:
        return shlex.join([self.module, *self.argv])

    def run(self) -> int:
        """Calls the module's ``main`` and returns its exit status.

        A step that cannot run (``github.StepError``) is reported as an
        error, with exit status 1.
        """
        try:
            status = importlib.import_module(self.module).main(list(self.argv))
        except github.StepError as error:
            github.error(str(error))
            status = 1
        sys.stdout.flush()
        return status


def run_steps(steps: Sequence["Step"]) -> tuple[int, "Step | None"]:
    """Runs the steps in order, echoing each, until the first that fails.

    A Findings is not echoed: its steps are.

    Returns:
        The exit status of the step that failed and that step, or 0 and None
        when every step passed.
    """
    for step in steps:
        if not isinstance(step, Findings):
            print(f"+ {step}", file=sys.stderr, flush=True)
        status = step.run()
        if status:
            return status, step
    return 0, None


@dataclasses.dataclass(frozen=True)
class Findings:
    """Steps whose failures are also written as JSON records.

    The steps record their failures through ``checks.report``. A step can
    fail without recording any, such as a program that reports in its own
    words. Findings then records one failure about no file, whose rule is
    the step.

    Attributes:
        file: The file that the records go to, ``-`` for standard output.
        steps: The steps.
    """

    file: str
    steps: Sequence["Step"]

    def __str__(self) -> str:
        return f"write the failures of the steps to {self.file}"

    def run(self) -> int:
        """Runs the steps, then writes the failures they recorded.

        Returns:
            The exit status of the step that failed, or 0.
        """
        with failures.json_records(self.file):
            before = len(failures.recorded())
            status, failed = run_steps(self.steps)
            if failed is not None and len(failures.recorded()) == before:
                failures.record(
                    [
                        failures.Failure(
                            step_rule(failed),
                            f"{failed} exited with status {status}",
                        )
                    ]
                )
        return status


Step = Program | Call | Findings


def step_rule(step: Step) -> str:
    """Returns the rule of a step that failed without recording why.

    The rule is the module that the step calls or runs with
    ``python3 -m``, or else its program's name.
    """
    if isinstance(step, Call):
        return step.module
    if isinstance(step, Program):
        args = list(step.args)
        if args[1:2] == ["-m"] and len(args) > 2:
            return args[2]
        return pathlib.PurePath(args[0]).name
    return "forge"


def execute(steps: Sequence[Step]) -> int:
    """Runs the steps in order, echoing each, until the first that fails.

    Args:
        steps: The steps of a command.

    Returns:
        The exit status of the step that failed, or 0 when every step passed.
    """
    return run_steps(steps)[0]


@dataclasses.dataclass(frozen=True)
class SanitizerRun:
    """A run of the selected tests under NVIDIA's compute-sanitizer.

    Attributes:
        tool: The options of compute-sanitizer that select the tool.
        env: Environment variables that the tests need under the tool.
    """

    tool: Sequence[str]
    env: Mapping[str, str] = dataclasses.field(default_factory=dict)


# compute-sanitizer fails the run when it finds an error, and follows the
# test processes that ctest starts.
GPU_SANITIZER = (
    "compute-sanitizer",
    "--error-exitcode",
    "1",
    "--target-processes",
    "all",
)
# AddressSanitizer keeps a part of the program's addresses, the shadow gap,
# closed to everyone. The CUDA driver needs addresses there for the memory of
# the GPU. Without them, cudaMalloc fails with out of memory.
# protect_shadow_gap=0 leaves the gap open.
ASAN_GPU_ENV = {"ASAN_OPTIONS": "protect_shadow_gap=0"}
# The compute-sanitizer runs of the labeled tests of each sanitizer preset.
# The sanitizers of a preset see only the code that runs on the CPU. The tests
# also launch kernels, functions that run on the GPU, and compute-sanitizer
# checks those. Each of its tools looks for one kind of mistake, so the tests
# run once per tool.
# - asan: memcheck finds accesses outside the GPU's allocated memory,
#   misaligned accesses, and GPU memory never freed. initcheck finds reads of
#   GPU memory that nothing has written.
# - tsan: racecheck finds threads of the GPU that touch the same shared memory
#   at once. synccheck finds misused barriers, the points where threads wait
#   for one another.
GPU_SANITIZER_RUNS = {
    Preset.ASAN: (
        SanitizerRun(
            ("--tool", "memcheck", "--leak-check", "full"), ASAN_GPU_ENV
        ),
        SanitizerRun(("--tool", "initcheck"), ASAN_GPU_ENV),
    ),
    Preset.TSAN: (
        SanitizerRun(("--tool", "racecheck")),
        SanitizerRun(("--tool", "synccheck")),
    ),
}


# A label regex that matches no label: it asks for an "a" before the start of
# the text. The test preset excludes the tests with a label of CTEST_LABELS. A
# run that --label selects has to undo that. ctest cannot drop an exclusion, but
# another one on the command line replaces it. So such a run excludes the tests
# whose label matches this, which are none.
MATCHES_NO_LABEL = "a^"


def processors() -> int:
    """Returns how many CPUs the process may run on.

    A container or taskset may limit them below the machine's. ctest runs
    this many tests at once. A test preset cannot give the count, which
    differs from machine to machine: its execution.jobs is a fixed number.
    """
    return len(os.sched_getaffinity(0))


def ctest_args(
    options: Options, tests: pathlib.Path | None = None
) -> list[str]:
    """Returns the ctest command line that runs the tests of a preset.

    The test preset gives the timeout and the output on failure. ctest runs
    one test at once for each CPU that the process may use. The other
    options narrow the tests:

    - a label runs the labeled tests instead of the preset's selection;
    - a filter runs only the tests whose name matches;
    - a file of tests runs only the tests it names.

    With a JUnit file, ctest writes its report there. The report holds one
    result per test with the test's output, even for a test that timed out
    or crashed.

    Args:
        options: The preset, the label and the filter that select the tests,
            the JUnit file and the verbosity.
        tests: The file of the names of the tests to run, one per line.
    """
    labels = (
        []
        if options.label is None
        else ["-L", options.label, "-LE", MATCHES_NO_LABEL]
    )
    names = [] if options.test_filter is None else ["-R", options.test_filter]
    listed = [] if tests is None else ["--tests-from-file", str(tests)]
    junit = [] if options.junit is None else ["--output-junit", options.junit]
    return [
        "ctest",
        "--preset",
        options.preset,
        "--parallel",
        str(processors()),
        *labels,
        *names,
        *listed,
        *junit,
        *options.test_flags(),
    ]


def configure(options: Options) -> Program:
    """Returns the step that configures a preset."""
    return Program(
        ["cmake", "--preset", options.preset, *options.configure_flags()]
    )


def build(options: Options) -> list[Step]:
    """Returns the steps that configure and build a preset.

    The build ends with ccache's report of its own compiles.
    """
    log = BUILD_DIR / options.preset / "ccache-stats.log"
    return [
        configure(options),
        Compile(
            [
                "cmake",
                "--build",
                "--preset",
                options.preset,
                *options.build_flags(),
            ],
            {CCACHE_STATSLOG: str(log)},
        ),
    ]


def target_graph(preset: Preset) -> pathlib.Path:
    """Returns the file of the target graph.

    A target is a library or a program of the build. The graph says which
    targets each one needs. The configure of a narrowed check writes it, in
    the text format of the program Graphviz.
    """
    return BUILD_DIR / preset / "graph" / "umbra.dot"


def selected_tests(preset: Preset) -> pathlib.Path:
    """Returns the file of the names of the tests that a narrowed check runs.

    forge.test_selection writes the file, one name per line.
    """
    return BUILD_DIR / preset / "selected-tests.txt"


def narrowed_build(options: Options) -> list[Step]:
    """Returns the steps that build only what a narrowed check runs.

    1. The configure writes the preset's target graph (target_graph).
    2. forge.test_selection builds only the test executables that the check
       needs, and lists the tests to run (selected_tests).
    """
    flags = {
        "--preset": options.preset,
        "--label": options.label,
        "--filter": options.test_filter,
        "--since": options.since,
    }
    return [
        Program(
            [
                "cmake",
                "--preset",
                options.preset,
                f"--graphviz={relative(target_graph(options.preset))}",
                *options.configure_flags(),
            ]
        ),
        Call(
            "forge.test_selection",
            [
                *(
                    part
                    for flag, value in flags.items()
                    if value is not None
                    for part in (flag, value)
                ),
                *(["--verbose"] if options.verbose else []),
            ],
        ),
    ]


def check(options: Options = Options()) -> list[Step]:
    """Returns the steps that build a preset and run its tests.

    ctest runs the tests. The label is a regular expression that ctest matches
    against each test's labels. What runs follows from the preset and the
    label:

    - A label with a sanitizer preset of GPU_SANITIZER_RUNS runs the labeled
      tests under each compute-sanitizer run of the preset.
    - A label with any other preset runs the labeled tests under ctest.
    - With no label, ctest runs the test preset.

    To build and run every test takes long. While writing, a developer needs
    only a few of them. So a filter or a commit to compare with narrows the
    run. check then builds only the test executables that the run needs, and
    ctest runs only the tests that forge.test_selection lists.
    """
    if options.test_filter is None and options.since is None:
        steps = build(options)
        tests = ctest_args(options)
    else:
        steps = narrowed_build(options)
        tests = ctest_args(options, selected_tests(options.preset))
    gpu_runs = GPU_SANITIZER_RUNS.get(options.preset, ())
    if options.label is None or not gpu_runs:
        return [*steps, Program(tests)]
    return [
        *steps,
        *(
            Program([*GPU_SANITIZER, *run.tool, *tests], run.env)
            for run in gpu_runs
        ),
    ]


def check_summary(options: Options) -> list[Step]:
    """Returns the step that writes a JUnit report's failed tests to the
    job's summary."""
    return [Call("forge.test_summary", [options.summary])]


def check_penumbra(options: Options) -> list[Step]:
    """Returns the step that runs penumbra's tests (forge.penumbra)."""
    return [Call("forge.penumbra", ["--verbose"] if options.verbose else [])]


def check_references(options: Options) -> list[Step]:
    """Returns the steps that rewrite the reference images.

    1. CMake configures the release preset.
    2. CMake builds umbra_write_references and umbra.
    3. umbra_write_references renders every scene of tests/references/ on
       the CPU device, and writes each image as the scene's reference
       (tests/references/write_references.cc).
    """
    release = options.with_preset(Preset.RELEASE)
    return [
        configure(release),
        Program(
            [
                "cmake",
                "--build",
                "--preset",
                release.preset,
                "--target",
                WRITE_REFERENCES,
                *release.build_flags(),
            ]
        ),
        Program([str(REFERENCES_PROGRAM)], UMBRA_ENV),
    ]


def check_all(options: Options) -> list[Step]:
    """Returns the steps of everything to run before a pull request.

    The steps run lint, the description check, check with each preset of
    CHECK_PRESETS, and penumbra's tests.
    """
    return [
        *lint(Options(verbose=options.verbose)),
        *descriptions(options),
        *(
            step
            for preset in CHECK_PRESETS
            for step in check(Options(preset=preset, verbose=options.verbose))
        ),
        *check_penumbra(options),
    ]


def lint(options: Options) -> list[Step]:
    """Returns the steps that check without changing any file.

    The steps run, in order:

    1. The validators shared with the git hooks. They check every tracked
       file, CLAUDE.md against what it copies, the current branch name, and
       the commit messages since develop.
    2. The formatting check.
    3. clang-tidy with umbra's rules, pylint, actionlint and the Python
       embedded in the workflows (checks/lint.py). They lint every file, or
       with --since the files changed since that commit and what they
       affect.

    With --only, lint runs that one check instead. With --json, the steps
    run inside a Findings.
    """
    steps = lint_steps(options)
    return steps if options.json is None else [Findings(options.json, steps)]


def lint_cpp(options: Options) -> list[Step]:
    """Returns the steps that lint the C++ sources and what builds them.

    The steps run, in order:

    1. The file validators, on every tracked file of the kind cpp (see
       checks.sources.kind_of).
    2. clang-format's check.
    3. clang-tidy with umbra's rules, on every translation unit, or with
       --since on those that the files changed since that commit affect.
    4. The check that every C++ file opens with a description block.

    With --json, the steps run inside a Findings.
    """
    steps = [
        Call("checks.conventions", ["--kind", "cpp"]),
        Call("checks.formatting", ["--check", "--kind", "cpp"]),
        Call("checks.lint", ["--kind", "cpp", *since_arguments(options)]),
        *descriptions(options),
    ]
    return steps if options.json is None else [Findings(options.json, steps)]


def lint_python(options: Options) -> list[Step]:
    """Returns the steps that lint the Python sources.

    The file validators on every tracked Python file, pyink's and isort's
    checks, then pylint on every Python file. With --json, the steps run
    inside a Findings.
    """
    steps = [
        Call("checks.conventions", ["--kind", "python"]),
        Call("checks.formatting", ["--check", "--kind", "python"]),
        Call("checks.lint", ["--kind", "python"]),
    ]
    return steps if options.json is None else [Findings(options.json, steps)]


def lint_workflows(options: Options) -> list[Step]:
    """Returns the steps that lint the workflows.

    The file validators on every workflow, then actionlint and the checks
    of the Python embedded in the workflows. With --json, the steps run
    inside a Findings.
    """
    steps = [
        Call("checks.conventions", ["--kind", "workflows"]),
        Call("checks.lint", ["--kind", "workflows"]),
    ]
    return steps if options.json is None else [Findings(options.json, steps)]


def lint_docs(options: Options) -> list[Step]:
    """Returns the steps that check the prose: the documents and comments.

    The file validators on every tracked file, which read the comments of
    the code and the documents, then CLAUDE.md against what it copies. They
    need only Python 3. With --json, the steps run inside a Findings.
    """
    steps = [Call("checks.conventions"), Call("checks.claude_md")]
    return steps if options.json is None else [Findings(options.json, steps)]


def lint_summary(options: Options) -> list[Step]:
    """Returns the step that writes a lint's JSON records to the job's
    summary."""
    return [Call("forge.lint_summary", [options.summary])]


def lint_steps(options: Options) -> list[Step]:
    """Returns the steps of lint, before any Findings wraps them."""
    if options.only is not None:
        return ONLY[options.only](options)
    since = since_arguments(options)
    return [
        Call("checks.conventions"),
        Call("checks.claude_md"),
        Call("checks.branch_name", ["--current"]),
        Call("checks.commit_message", ["--since", "develop"]),
        Call("checks.formatting", ["--check"]),
        Call("checks.lint", since),
    ]


def descriptions(options: Options) -> list[Step]:
    """Returns the step that checks every C++ file opens with a description."""
    del options  # Unused: the check takes no options.
    return [Call("checks.file_description")]


def modules(options: Options) -> list[Step]:
    """Returns the step that checks the target graph and the includes."""
    del options  # Unused: the check takes no options.
    return [Call("forge.modules")]


def tense(options: Options) -> list[Step]:
    """Returns the step that checks the prose is in the present tense."""
    del options  # Unused: the check takes no options.
    return [Call("checks.tense")]


def visibility(options: Options) -> list[Step]:
    """Returns the step that checks which files keep the default
    visibility."""
    del options  # Unused: the check takes no options.
    return [Call("checks.default_visibility")]


def comment_only(options: Options) -> list[Step]:
    """Returns the step that checks a change touches no code.

    The change is the one since --since, origin/develop by default. It may
    change only comments, docstrings and Markdown.
    """
    return [Call("checks.comment_only", since_arguments(options))]


def since_arguments(options: Options) -> list[str]:
    """Returns the --since argument of a check, if the command line gives
    one."""
    return [] if options.since is None else ["--since", options.since]


# The step of each check that lint --only runs, by its name.
ONLY: dict[str, Callable[[Options], list[Step]]] = {
    "descriptions": descriptions,
    "modules": modules,
    "tense": tense,
    "visibility": visibility,
    "comment-only": comment_only,
}


def coverage(options: Options) -> list[Step]:
    """Returns the steps of the coverage build, tests and report.

    The report goes to build/coverage/report.
    """
    report = options.with_preset(Preset.COVERAGE_REPORT)
    return [
        *check(options.with_preset(Preset.COVERAGE)),
        Program(
            [
                "cmake",
                "--build",
                "--preset",
                report.preset,
                *report.build_flags(),
            ]
        ),
    ]


def coverage_summary(options: Options) -> list[Step]:
    """Returns the step that writes the coverage of each module."""
    del options  # Unused: --summary takes no options.
    return [Call("forge.coverage_summary")]


def fuzz(options: Options) -> list[Step]:
    """Returns the steps that build the fuzz targets and run each in turn.

    libFuzzer, the engine in each target, makes new inputs by changing those
    it has. It starts from the seed corpus and from
    build/fuzz/corpus/<target>. When an input makes the parser run code that
    no other input reached, libFuzzer keeps it in the second, where later runs
    start from it (forge/fuzz_code_change.py). It writes the input of a crash
    to build/fuzz/<target>-crash-*.
    """
    targets = (
        FUZZ_TARGETS if options.fuzz_target is None else (options.fuzz_target,)
    )
    steps: list[Step] = list(build(options.with_preset(Preset.FUZZ)))
    for target in targets:
        steps.append(
            Program(
                [
                    f"build/fuzz/fuzz/{target}",
                    f"-max_total_time={options.fuzz_seconds}",
                    "-create_missing_dirs=1",
                    f"-artifact_prefix=build/fuzz/{target}-",
                    f"build/fuzz/corpus/{target}",
                    f"fuzz/corpus/{target}",
                ]
            )
        )
    return steps


def oss_fuzz_variable(name: str) -> str:
    """Returns a variable of OSS_FUZZ_VARIABLES.

    Raises:
        StepError: The variable is unset or empty.
    """
    found = os.environ.get(name)
    if not found:
        raise github.StepError(
            f"{name} is not set: fuzz --oss-fuzz runs in ClusterFuzzLite's"
            " compile, which sets " + ", ".join(OSS_FUZZ_VARIABLES)
        )
    return found


def fuzz_oss_fuzz(options: Options) -> list[Step]:
    """Returns the steps that build the fuzz targets for ClusterFuzzLite.

    1. CMake builds each dependency of OSS_FUZZ_DEPENDENCIES in WORK/<name>
       and installs it in WORK/prefix.
    2. CMake configures umbra from its checkout in SRC/umbra, in WORK/umbra,
       with UMBRA_FUZZ. That option builds the targets alone, against the
       engine of LIB_FUZZING_ENGINE. The targets take the IES parser from
       the OpenUSD sources in SRC/deps/OpenUSD.
    3. CMake builds the fuzz targets.
    4. Each target goes to OUT, with its seed corpus zipped beside it as
       <target>_seed_corpus.zip. ClusterFuzzLite finds the corpus there.

    The builds run one job for each processor the process may use.

    Raises:
        StepError: A variable of OSS_FUZZ_VARIABLES is unset or empty.
    """
    del options  # Unused: --oss-fuzz takes no options.
    variables = {name: oss_fuzz_variable(name) for name in OSS_FUZZ_VARIABLES}
    src, work, out = variables["SRC"], variables["WORK"], variables["OUT"]
    engine = variables["LIB_FUZZING_ENGINE"]
    umbra = f"{src}/umbra"
    prefix = f"{work}/prefix"
    jobs = ["--parallel", str(processors())]
    steps: list[Step] = []
    for name, flags in OSS_FUZZ_DEPENDENCIES.items():
        tree = f"{work}/{name}"
        steps += [
            Program(
                [
                    "cmake",
                    "-S",
                    f"{src}/deps/{name}",
                    "-B",
                    tree,
                    "-DCMAKE_BUILD_TYPE=Release",
                    f"-DCMAKE_INSTALL_PREFIX={prefix}",
                    *flags,
                ]
            ),
            Program(["cmake", "--build", tree, *jobs]),
            Program(["cmake", "--install", tree]),
        ]
    tree = f"{work}/umbra"
    steps += [
        Program(
            [
                "cmake",
                "-S",
                umbra,
                "-B",
                tree,
                "-DCMAKE_BUILD_TYPE=Debug",
                f"-DCMAKE_PREFIX_PATH={prefix}",
                "-DUMBRA_FUZZ=ON",
                f"-DUMBRA_FUZZ_ENGINE={engine}",
                f"-DUMBRA_OPENUSD_SOURCE_DIR={src}/deps/OpenUSD",
            ]
        ),
        Program(["cmake", "--build", tree, *jobs, "--target", *FUZZ_TARGETS]),
    ]
    for target in FUZZ_TARGETS:
        steps += [
            Program(["cp", f"{tree}/fuzz/{target}", f"{out}/{target}"]),
            Program(
                [
                    "zip",
                    "-q",
                    "-j",
                    "-r",
                    f"{out}/{target}_seed_corpus.zip",
                    f"{umbra}/fuzz/corpus/{target}",
                ]
            ),
        ]
    return steps


def fuzz_code_change(options: Options) -> list[Step]:
    """Returns the step that fuzzes the targets of ClusterFuzzLite's build."""
    assert options.code_change is not None  # The flavor's flag gives it.
    return [
        Call(
            "forge.fuzz_code_change",
            [
                "--sanitizer",
                options.code_change,
                "--total-seconds",
                str(options.total_seconds),
            ],
        )
    ]


def format_sources(options: Options) -> list[Step]:
    """Returns the step that formats, or with --check checks, the sources."""
    return [Call("checks.formatting", ["--check"] if options.check else [])]


def bench_run(options: Options) -> list[Step]:
    """Returns the steps that build the release preset and run its
    benchmarks.

    forge.bench files the results in build/bench/results.
    """
    flags = {
        "--suite": options.suite,
        "--label": options.bench_label,
        "--tier": options.tier,
        "--filter": options.bench_filter,
    }
    return [
        *build(options.with_preset(Preset.RELEASE)),
        Call(
            "forge.bench",
            [
                part
                for flag, value in flags.items()
                if value is not None
                for part in (flag, value)
            ],
        ),
    ]


def bench_compare(options: Options) -> list[Step]:
    """Returns the step that compares two benchmark runs."""
    markdown = (
        [] if options.markdown is None else ["--markdown", options.markdown]
    )
    return [Call("forge.bench_compare", [*options.compare, *markdown])]


def bench_baseline(options: Options) -> list[Step]:
    """Returns the step that fetches the results of develop's last
    successful run."""
    del options  # Unused: --baseline takes no options.
    return [Call("forge.bench_baseline")]


def relative(path: pathlib.Path) -> str:
    """Returns a path relative to the repository root, as a POSIX string."""
    return path.relative_to(git.REPO_ROOT).as_posix()


def clean(options: Options) -> list[Step]:
    """Returns the steps that remove what the builds built.

    CMake cleans each configured build tree and keeps its configuration. A
    tree with no configuration has nothing to clean. The benchmark results
    in build/bench/results are no build tree, and clean keeps them.
    """
    if not BUILD_DIR.is_dir():
        return []
    trees = sorted(
        tree
        for tree in BUILD_DIR.iterdir()
        if (tree / "CMakeCache.txt").is_file()
    )
    return [
        Program(
            [
                "cmake",
                "--build",
                relative(tree),
                "--target",
                "clean",
                *options.build_flags(),
            ]
        )
        for tree in trees
    ]


def clean_all(options: Options) -> list[Step]:
    """Returns the step that removes the build trees and their configuration."""
    del options  # Unused: --all takes no options.
    return [Program(["rm", "-rf", relative(BUILD_DIR)])]


def audit(options: Options) -> list[Step]:
    """Returns the steps that check the build tree of a preset.

    A build can pass and still give files that do not start on a user's
    machine, for want of a library. The steps look for that:

    - The debug and release trees must have the GPU module, the library that
      renders on GPUs.
    - No ELF file of the tree may need a GCC runtime, since umbra ships the
      LLVM ones (forge/no_gcc_runtime.py).
    - No ELF file of the tree may need the CUDA driver, which a machine
      without an NVIDIA GPU lacks. A module that umbra loads at run time may
      (forge/no_libcuda.py).
    """
    tree = f"build/{options.preset}"
    gpu_module = [Call("forge.gpu_module", [tree])]
    return [
        *(gpu_module if options.preset in GPU_PRESETS else []),
        *(Call(module, [tree]) for module in ELF_CHECKS),
    ]


# The build trees of audit --repeatable, each at its own path, and the
# targets that the release image builds and installs (docker/umbra.Dockerfile).
REPEATABLE_DIR = BUILD_DIR / "repeatable"
REPEATABLE_TREES = ("first", "second")
REPEATABLE_TARGETS = ("umbra", "umbra_device_gpu_backend")


def repeatable(options: Options) -> list[Step]:
    """Returns the steps that build the release preset twice and compare.

    The two builds have to give the same bytes (forge/repeatable.py). For
    each:

    1. CMake configures a new tree, without ccache. ccache would hand the
       second build the objects of the first, and the two would be equal
       whatever the compiler does.
    2. CMake builds REPEATABLE_TARGETS.
    3. CMake installs them into a tree of their own. The install takes an
       absolute prefix: the install scripts run some commands from other
       directories.

    forge.repeatable then compares the two installed trees.
    """
    root = relative(REPEATABLE_DIR)
    steps: list[Step] = [Program(["rm", "-rf", root])]
    for tree in REPEATABLE_TREES:
        steps += [
            Program(
                [
                    "cmake",
                    "--preset",
                    Preset.RELEASE,
                    "-B",
                    f"{root}/{tree}",
                    "-DCMAKE_CXX_COMPILER_LAUNCHER=",
                    "-DCMAKE_CUDA_COMPILER_LAUNCHER=",
                    *options.configure_flags(),
                ]
            ),
            Program(
                [
                    "cmake",
                    "--build",
                    f"{root}/{tree}",
                    "--target",
                    *REPEATABLE_TARGETS,
                    *options.build_flags(),
                ]
            ),
            Program(
                [
                    "cmake",
                    "--install",
                    f"{root}/{tree}",
                    "--prefix",
                    str(REPEATABLE_DIR / f"{tree}-install"),
                ]
            ),
        ]
    installs = [f"{root}/{tree}-install" for tree in REPEATABLE_TREES]
    return [*steps, Call("forge.repeatable", installs)]


def no_gcc_runtime(options: Options) -> list[Step]:
    """Returns the step that checks ELF files for a GCC runtime."""
    return [Call("forge.no_gcc_runtime", options.no_gcc_runtime)]


def no_libcuda(options: Options) -> list[Step]:
    """Returns the step that checks ELF files for the CUDA driver."""
    return [Call("forge.no_libcuda", options.no_libcuda)]


def no_sve(options: Options) -> list[Step]:
    """Returns the step that checks arm64 ELF files for SVE."""
    return [Call("forge.no_sve", options.no_sve)]


# The directories that stats leaves out, beside what .gitignore ignores: the
# version control's, the dependencies' sources and the worktrees of agents.
STATS_EXCLUDED = (".git", "third_party", ".claude")


def stats(options: Options) -> list[Step]:
    """Returns the step that counts the lines of umbra's own files."""
    del options  # Unused: stats takes no options.
    return [Program(["scc", "--exclude-dir", ",".join(STATS_EXCLUDED), "."])]


def branch_and_commits(options: Options) -> list[Step]:
    """Returns the step that checks the run's branch name and commits."""
    del options  # Unused: --branch-and-commits takes no options.
    return [Call("forge.pull_request", ["--branch-and-commits"])]


def title_and_description(options: Options) -> list[Step]:
    """Returns the step that checks the run's title and description."""
    del options  # Unused: --title-and-description takes no options.
    return [Call("forge.pull_request", ["--title-and-description"])]


def dispatch_ci(options: Options) -> list[Step]:
    """Returns the step that dispatches the ci workflow on a branch."""
    return [Call("forge.dispatch", ["--branch", options.branch or ""])]


def changes(options: Options) -> list[Step]:
    """Returns the step that tells which checks the run needs."""
    del options  # Unused: --changes takes no options.
    return [Call("forge.changes")]


def gate(options: Options) -> list[Step]:
    """Returns the step that checks the jobs the run needed passed."""
    del options  # Unused: --gate takes no options.
    return [Call("forge.gate")]


def nightly_start(options: Options) -> list[Step]:
    """Returns the step that decides whether the nightly run starts."""
    del options  # Unused: --nightly-start takes no options.
    return [Call("forge.nightly", ["--start"])]


def nightly_report(options: Options) -> list[Step]:
    """Returns the step that keeps the issue of the failed nights."""
    del options  # Unused: --nightly-report takes no options.
    return [Call("forge.nightly", ["--report"])]


def trim_ccache(options: Options) -> list[Step]:
    """Returns the step that evicts what the build did not use from ccache."""
    del options  # Unused: --trim-ccache takes no options.
    return [Call("forge.ci_caches", ["--trim"])]


def prune_caches(options: Options) -> list[Step]:
    """Returns the step that deletes the ccaches the run's own supersede."""
    del options  # Unused: --prune-caches takes no options.
    return [Call("forge.ci_caches", ["--prune"])]


def drop_caches(options: Options) -> list[Step]:
    """Returns the step that deletes a closed pull request's caches."""
    del options  # Unused: --drop-caches takes no options.
    return [Call("forge.ci_caches", ["--drop"])]


def third_party(options: Options) -> list[Step]:
    """Returns the step that checks the third-party versions manifest."""
    del options  # Unused: --third-party takes no options.
    return [Call("forge.third_party")]


def pin(options: Options) -> list[Step]:
    """Returns the step that checks the devcontainer's deps image pin."""
    return [Call("forge.pin", ["--ref", options.pin])]


def pin_devcontainer(options: Options) -> list[Step]:
    """Returns the step that pins the deps image on a branch."""
    return [
        Call(
            "forge.pin_devcontainer",
            [
                "--ref",
                options.pin_devcontainer,
                "--tag",
                options.pin_tag,
                "--branch",
                options.branch or "",
                *(["--published"] if options.pin_published else []),
            ],
        )
    ]


def bump_submodules(options: Options) -> list[Step]:
    """Returns the step that opens the submodule bump pull requests."""
    return [
        Call(
            "forge.bump_submodules",
            ["--base", options.base, "--label", options.pr_label],
        )
    ]


def vulnerability_ignores(options: Options) -> list[Step]:
    """Returns the step that checks the vulnerabilities the scans ignore."""
    del options  # Unused: --vulnerability-ignores takes no options.
    return [Call("forge.vulnerability_ignores")]


def release_sbom(options: Options) -> list[Step]:
    """Returns the step that writes the latest release's image SBOM."""
    image = (
        ["--penumbra"]
        if options.release_sbom_penumbra
        else ["--arch", options.arch or ""]
    )
    return [
        Call("forge.release_sbom", ["--output", options.release_sbom, *image])
    ]


def check_downloads(options: Options) -> list[Step]:
    """Returns the step that reports the pinned downloads behind upstream."""
    issue = (
        ["--issue-label", options.issue_label] if options.issue_label else []
    )
    return [Call("forge.check_downloads", issue)]


def checkout_submodules(options: Options) -> list[Step]:
    """Returns the step that checks out the submodules of a layer image."""
    touch = ["--touch"] if options.touch else []
    return [
        Call(
            "forge.checkout_submodules",
            ["--layer", options.checkout_submodules, *touch],
        )
    ]


def resolve_image(options: Options) -> list[Step]:
    """Returns the step that resolves the pinned deps image."""
    del options  # Unused: --resolve takes no options.
    return [Call("forge.image")]


def layer_image(options: Options) -> list[Step]:
    """Returns the step that computes the reference of a layer image."""
    arch = ["--arch", options.arch] if options.arch else []
    return [Call("forge.layer_image", [options.layer, *arch])]


def manifest_list(options: Options) -> list[Step]:
    """Returns the step that joins the platform images of a layer image."""
    return [Call("forge.manifest_list", [options.manifest_list])]


def published(options: Options) -> list[Step]:
    """Returns the step that tells whether an image is published."""
    return [Call("forge.published", [options.published])]


def missing_layers(options: Options) -> list[Step]:
    """Returns the step that tells which layers miss a published image."""
    del options  # Unused: --missing takes no options.
    return [Call("forge.published", ["--missing"])]


def buildkit_cache(options: Options) -> list[Step]:
    """Returns the step that loads or saves a BuildKit cache mount."""
    places = {
        "--from-dir": options.from_dir,
        "--from-package": options.from_package,
        "--to-dir": options.to_dir,
        "--to-package": options.to_package,
    }
    return [
        Call(
            "forge.buildkit_cache",
            [
                options.buildkit_cache,
                "--builder",
                options.builder,
                "--id",
                options.cache_id,
                "--target",
                options.cache_target,
                *(
                    argument
                    for flag, value in places.items()
                    if value is not None
                    for argument in (flag, value)
                ),
            ],
        )
    ]


def verify_toolchain(options: Options) -> list[Step]:
    """Returns the step that verifies the toolchain image it runs in."""
    del options  # Unused: --verify-toolchain takes no options.
    return [Call("forge.verify_toolchain")]


def tag_image(options: Options) -> list[Step]:
    """Returns the step that tags a pushed image in its registry.

    A registry finds an image by its digest, a code computed from its bytes. A
    tag is a name, such as 0.6.1, that points to a digest. The image was signed
    by its digest, so each tag has to point to that very digest.

    docker's imagetools would not always do so. It takes an image manifest,
    the file that lists the parts of one image, and wraps it in a new image
    index, a list of images. The index has a digest of its own, which nobody
    signed. With --prefer-index=false, imagetools copies the manifest as it
    is. It copies an image index, such as the release's, as it is either way.
    """
    pushed, references = options.tag_image
    tags = [tag for tag in references.split(",") if tag]
    flags = [flag for tag in tags for flag in ("--tag", tag)]
    return [
        Program(
            [
                "docker",
                "buildx",
                "imagetools",
                "create",
                "--prefer-index=false",
                *flags,
                pushed,
            ]
        )
    ]


def sign(options: Options) -> list[Step]:
    """Returns the step that signs a pushed image with cosign, keyless.

    A signature lets a user check who made an image. It usually needs a secret
    key, which can leak. A keyless signature needs none. The GitHub Actions
    job has a token from GitHub that says which workflow it runs, an OIDC
    token. cosign signs under that identity:

    1. It signs the image, and records the signature in the transparency log
       of Sigstore, a public list of signatures.
    2. It stores the Sigstore bundle next to the image. The bundle holds what
       a user needs to verify the signature.
    3. With --bundle, it also writes the bundle to a file.
    """
    bundle = [] if options.bundle is None else ["--bundle", options.bundle]
    return [Program(["cosign", "sign", "--yes", *bundle, options.sign])]


def verify_image(options: Options) -> list[Step]:
    """Returns the steps that verify the signature of each tag of an image.

    cosign verifies each tag as users verify it, by tag. A tag that names
    anything but the signed manifest then fails. The certificate of the
    signature says who signed. It must carry two things:

    - the identity of the GitHub Actions workflow run at its ref;
    - the issuer of GitHub Actions' OIDC tokens.
    """
    server = os.environ["GITHUB_SERVER_URL"]
    workflow = os.environ["GITHUB_WORKFLOW_REF"]
    identity = f"{server}/{workflow}"
    flags = [
        "--certificate-identity",
        identity,
        "--certificate-oidc-issuer",
        OIDC_ISSUER,
    ]
    tags = [tag for tag in options.verify.split(",") if tag]
    return [Program(["cosign", "verify", *flags, tag]) for tag in tags]


def sbom(options: Options) -> list[Step]:
    """Returns the step that writes the SPDX SBOM of the release image."""
    return [Call("forge.sbom", [options.sbom, "--output", options.output])]


# The README's showcase image: the denoised color of the showcase scene's
# product, rendered by the release preset into its own run directory root and
# denoised by umbra denoise, through OCIO's ACES 2.0 SDR view for an sRGB
# display.
SHOWCASE_SCENE = "examples/showcase.usda"
SHOWCASE_ROOT = BUILD_DIR / "showcase"
SHOWCASE_PRODUCT = "showcase/final/default/showcase.exr"
SHOWCASE_IMAGE = "docs/images/showcase.png"
SHOWCASE_VIEW = ("sRGB - Display", "ACES 2.0 - SDR 100 nits (Rec.709)")


def showcase(options: Options) -> list[Step]:
    """Returns the steps that render the README's showcase image.

    The release preset builds umbra, which renders the showcase scene into
    build/showcase and denoises its frame, as the layer umbraDenoise.
    oiiotool then takes that denoised color, from ACEScg to sRGB, into an
    8-bit PNG.
    """
    umbra = BUILD_DIR / Preset.RELEASE / "bin" / "umbra"
    root = relative(SHOWCASE_ROOT)
    return [
        Program(
            ["cmake", "--preset", Preset.RELEASE, *options.configure_flags()]
        ),
        Program(
            [
                "cmake",
                "--build",
                "--preset",
                Preset.RELEASE,
                "--target",
                "umbra",
                *options.build_flags(),
            ]
        ),
        Program(["rm", "-rf", root]),
        Program(
            [relative(umbra), "render", f"--root={root}", SHOWCASE_SCENE],
            UMBRA_ENV,
        ),
        Program(
            [relative(umbra), "denoise", f"--root={root}", SHOWCASE_SCENE],
            UMBRA_ENV,
        ),
        Program(
            [
                "oiiotool",
                f"{root}/{SHOWCASE_PRODUCT}",
                "--ch",
                "R=umbraDenoise.R,G=umbraDenoise.G,B=umbraDenoise.B",
                "--iscolorspace",
                "ACEScg",
                "--ociodisplay",
                *SHOWCASE_VIEW,
                "-d",
                "uint8",
                "-o",
                SHOWCASE_IMAGE,
            ]
        ),
    ]


def release_branch(options: Options) -> list[Step]:
    """Returns the step that checks a release or hotfix branch."""
    branch = [] if options.branch is None else ["--branch", options.branch]
    return [Call("forge.release", branch)]


def release_tag(options: Options) -> list[Step]:
    """Returns the step that checks a release tag and names the image tags."""
    tag = [] if options.release_tag is None else ["--tag", options.release_tag]
    return [Call("forge.release_tag", tag)]


def release_image(options: Options) -> list[Step]:
    """Returns the step that checks the release image and starts umbra."""
    return [Call("forge.release_image", [options.release_image])]


def release_assets(options: Options) -> list[Step]:
    """Returns the step that writes the GitHub Release's assets and notes."""
    files = ["--arch", options.arch] if options.arch else []
    if options.penumbra_assets:
        files.append("--penumbra")
    for asset in release_assets_module.ASSETS:
        source = getattr(options, ASSET_FIELDS[asset.option])
        if source:
            files += [f"--{asset.option}", source]
    return [Call("forge.release_assets", [options.assets, *files])]


def release_wheel(options: Options) -> list[Step]:
    """Returns the step that builds penumbra's wheel."""
    return [Call("forge.penumbra", ["--wheel", options.wheel])]


def release_penumbra(options: Options) -> list[Step]:
    """Returns the step that checks the penumbra image."""
    return [Call("forge.release_penumbra", [options.penumbra_image])]


def release_penumbra_sbom(options: Options) -> list[Step]:
    """Returns the step that writes the penumbra image's SBOM."""
    return [Call("forge.penumbra_sbom", list(options.penumbra_sbom))]


def release_index(options: Options) -> list[Step]:
    """Returns the step that pushes the release's image index by digest."""
    return [Call("forge.release_index", list(options.index))]


def github_release(options: Options) -> list[Step]:
    """Returns the step that creates the GitHub Release of the run's tag."""
    return [Call("forge.github_release", [options.github])]


def completion(options: Options) -> list[Step]:
    """Returns the step that prints the completion script of a shell."""
    return [Call("forge.completion", [options.shell])]


# The field of Options that holds the source of each kind of release asset.
ASSET_FIELDS = {
    "provenance": "provenance",
    "signature": "signature",
    "sbom": "assets_sbom",
}


@dataclasses.dataclass(frozen=True)
class Arg:
    """An option or positional argument of the command line.

    A positional argument is a value with no flag before it, known by its
    place, such as the ``bash`` of ``completion bash``.

    Attributes:
        flags: Its flags, such as ``("-v", "--verbose")``; none for a
            positional argument.
        dest: The field of Options that holds its value. A flavor's flag
            that takes no value may name no field.
        help: What it does, for the help.
        metavar: The name of its value, or of each of its values.
        choices: The values it accepts; any value when empty.
        nargs: How many values it takes, as argparse counts them: None for
            one, "?" for one or none, "+" for one or more, or a number.
        switch: Whether it is a flag that takes no value.
        required: Whether its flavor needs it.
        completions: The values the shell completion offers, when it accepts
            others too; its choices otherwise.
        parse: Converts its value from the command line.
    """

    flags: tuple[str, ...]
    dest: str
    help: str
    metavar: str | tuple[str, ...] | None = None
    choices: tuple[str, ...] = ()
    nargs: int | str | None = None
    switch: bool = False
    required: bool = False
    completions: tuple[str, ...] = ()
    parse: Callable[[str], object] = str

    @property
    def name(self) -> str:
        """The name that error messages give it.

        The name is its long flag, or else the name of its first value.
        """
        return self.flags[-1] if self.flags else self.value_names()[0]

    @property
    def values(self) -> tuple[str, ...]:
        """The values the shell completion offers."""
        return self.completions or self.choices

    def value_names(self) -> tuple[str, ...]:
        """Returns the name of each of its values."""
        if isinstance(self.metavar, tuple):
            return self.metavar
        if self.metavar:
            return (self.metavar,)
        if self.choices:
            return ("{" + ",".join(self.choices) + "}",)
        return (self.dest.upper(),)

    def usage(self) -> str:
        """Returns how a usage line writes it.

        Examples are ``--label REGEX``, ``--branch [NAME]`` and ``PATH...``.
        """
        names = self.value_names()
        if self.switch:
            values = ""
        elif self.nargs == "?":
            values = f"[{names[0]}]"
        elif self.nargs == "+":
            values = f"{names[0]}..."
        else:
            values = " ".join(names)
        flag = self.flags[-1] if self.flags else ""
        return " ".join(part for part in (flag, values) if part)


@dataclasses.dataclass(frozen=True)
class Flavor:
    """One way to run a command: its default way, or one that a flag selects.

    Attributes:
        summary: What it does, for the help.
        steps: Returns its steps for the options of the command line.
        example: The arguments of an example of it, after the command.
        flag: The flag that selects it; None for the command's default
            flavor, which runs when no flag selects another.
        args: The options and positional arguments it takes.
        details: What its help adds to the summary: what it derives from
            the options, and what it needs.
        ci: Whether only CI runs it. Such a flavor needs the variables of a
            GitHub Actions run, and fails when they are not set.
        one_of: The flags of its args of which exactly one must be given.
    """

    summary: str
    steps: Callable[[Options], list[Step]]
    example: str
    flag: Arg | None = None
    args: tuple[Arg, ...] = ()
    details: str = ""
    ci: bool = False
    one_of: tuple[str, ...] = ()

    @property
    def name(self) -> str:
        """The flag that selects it, or an empty string for the default
        flavor."""
        return self.flag.flags[-1] if self.flag else ""


@dataclasses.dataclass(frozen=True)
class Command:
    """A forge command: one domain, each of its flavors a way to run it.

    Attributes:
        name: The name given on the command line.
        summary: What the command does, for the list of commands.
        flavors: Its flavors, the default one first if it has one. The
            flavors that a flag selects exclude one another.
    """

    name: str
    summary: str
    flavors: tuple[Flavor, ...]

    @property
    def default(self) -> Flavor | None:
        """The flavor that runs when no flag selects one, if any."""
        return next((f for f in self.flavors if f.flag is None), None)

    @property
    def ci(self) -> bool:
        """Whether only CI runs the command."""
        return all(flavor.ci for flavor in self.flavors)

    def args(self) -> tuple[Arg, ...]:
        """Returns every option of the command once, flavors' flags first."""
        args: dict[tuple[str, ...] | str, Arg] = {}
        for flavor in self.flavors:
            if flavor.flag is not None:
                args[flavor.flag.flags] = flavor.flag
        for flavor in self.flavors:
            for arg in flavor.args:
                args.setdefault(arg.flags or arg.dest, arg)
        return tuple(args.values())


VERBOSE = Arg(
    ("-v", "--verbose"),
    "verbose",
    "print as much as each tool can: the configure's messages down to"
    " TRACE, every command the build runs, and the full output of every test",
    switch=True,
)


def preset_arg(presets: Sequence[Preset], help_text: str) -> Arg:
    """Returns the --preset option that accepts some presets."""
    return Arg(
        ("--preset",),
        "preset",
        help_text,
        metavar="PRESET",
        choices=tuple(presets),
    )


def value(
    flag: str, dest: str, help_text: str, metavar: str, required: bool = False
) -> Arg:
    """Returns an option that takes one value."""
    return Arg((flag,), dest, help_text, metavar=metavar, required=required)


def switch(flag: str, dest: str, help_text: str) -> Arg:
    """Returns a flag that takes no value."""
    return Arg((flag,), dest, help_text, switch=True)


def output_file(given: str) -> str:
    """Returns a file to write, given on the command line, as an absolute path.

    The steps run from the repository root, and not from where the user
    stands. A relative path would then name another file. ``-``, standard
    output, stays as it is.
    """
    if given == failures.STDOUT:
        return given
    return str(pathlib.Path(given).resolve())


# The commit that lint compares HEAD with. The default lint analyses the
# files changed since. lint --only comment-only checks the change since.
LINT_SINCE = value(
    "--since",
    "since",
    "analyse only the files changed since the commit BASE, and what they"
    " affect. With --only comment-only, check the change since BASE.",
    "BASE",
)

JSON = Arg(
    ("--json",),
    "json",
    "also write the failures as JSON records to FILE, - for stdout (see"
    " Daily commands in CONTRIBUTING.md)",
    metavar="FILE",
    parse=output_file,
)


BUILD = Command(
    "build",
    "Build a preset.",
    (
        Flavor(
            "Configure and build a preset.",
            build,
            "--preset release",
            args=(
                preset_arg(
                    BUILD_PRESETS,
                    "the CMake preset: debug (the default) or release (LTO)",
                ),
                VERBOSE,
            ),
        ),
    ),
)

CHECK = Command(
    "check",
    "Build a preset and run its tests, except those that need a GPU.",
    (
        Flavor(
            "Build a preset and run its tests; with --label, only the"
            " tests with a matching CTest label; with --filter or --since,"
            " only the tests a change needs.",
            check,
            "--since develop --filter PixelFilter",
            args=(
                preset_arg(
                    CHECK_PRESETS,
                    "the CMake preset: debug (the default), release (LTO),"
                    " asan (ASan + UBSan), tsan (TSan + UBSan integer checks)"
                    " or rtsan (RTSan: the functions declared nonblocking"
                    " neither allocate, lock nor block)",
                ),
                Arg(
                    ("--label",),
                    "label",
                    "run only the tests with a matching CTest label, e.g."
                    " gpu, on a GPU host",
                    metavar="REGEX",
                    completions=CTEST_LABELS,
                ),
                value(
                    "--filter",
                    "test_filter",
                    "run only the tests whose CTest name matches REGEX, e.g."
                    " PixelFilter",
                    "REGEX",
                ),
                value(
                    "--since",
                    "since",
                    "run only the tests that the files changed since the"
                    " commit BASE can affect",
                    "BASE",
                ),
                Arg(
                    ("--junit",),
                    "junit",
                    "write ctest's JUnit report of the tests to FILE",
                    metavar="FILE",
                    parse=output_file,
                ),
                VERBOSE,
            ),
            details=(
                "With --preset asan or tsan, --label runs the labelled tests"
                " under compute-sanitizer: memcheck and initcheck for asan,"
                " racecheck and synccheck for tsan."
                " --filter and --since narrow the run, each further, and build"
                " only the test executables it runs. --since BASE counts the"
                " working tree's changes, committed or not, and selects the"
                " test executables that link or are built after a target"
                " compiling a changed file or one that includes it; every one"
                " when the change reaches them all (the build configuration,"
                " the image, a file no graph places), none when it reaches no"
                " test. A filter that matches no test fails. A narrowed run is"
                " the fast loop while writing, never the gate: the git hooks"
                " and CI run every test."
                " The JUnit report holds one"
                " result per test, with its output when it fails, a test that"
                " timed out or crashed included; under compute-sanitizer, each"
                " run writes it again."
            ),
        ),
        Flavor(
            "Write the failed tests of a JUnit report (check --junit) to the"
            " job's summary.",
            check_summary,
            "--summary build/junit.xml",
            flag=value(
                "--summary",
                "summary",
                "write the failed tests of the JUnit report FILE",
                "FILE",
            ),
            details=(
                "Each failed test with the file and line of its first failure,"
                " read from its output. Outside GitHub Actions the summary is"
                " printed; a missing report, a build that failed before the"
                " tests ran, is said and is not a failure."
            ),
        ),
        Flavor(
            "Run penumbra's tests (apps/penumbra), against its pinned"
            " dependencies.",
            check_penumbra,
            "--penumbra",
            flag=switch("--penumbra", "", "run penumbra's tests"),
            args=(VERBOSE,),
            details=(
                "Installs apps/penumbra/requirements.txt, by hash, into"
                " build/penumbra/site-packages when it changed since the last"
                " install, then runs the unittest modules *_test.py of"
                " apps/penumbra/tests. They run on SQLite;"
                " PENUMBRA_TEST_DATABASE names a test database of PostgreSQL"
                " or MariaDB instead, whose tables they delete."
            ),
        ),
        Flavor(
            "Rewrite the reference images of tests/references/: render each"
            " scene with the release preset's umbra, on the CPU device, and"
            " write it as its reference.",
            check_references,
            "--references",
            flag=switch("--references", "", "rewrite the reference images"),
            args=(VERBOSE,),
            details=(
                "Builds umbra_write_references and umbra with the release"
                " preset, then writes tests/references/<scene>.exr for each"
                " <scene>.usda; the same commit on the same machine writes"
                " the same bytes. Nothing else writes a reference: a pull"
                " request that changes one names it in its description, with"
                " the old image, the new one and their difference."
            ),
        ),
        Flavor(
            "Run everything before a pull request: lint, the description"
            " check, check with each preset: "
            + ", ".join(CHECK_PRESETS)
            + ", and penumbra's tests.",
            check_all,
            "--all",
            flag=switch("--all", "", "run lint, descriptions and every preset"),
            args=(VERBOSE,),
            details="Stops at the first that fails.",
        ),
    ),
)

COVERAGE = Command(
    "coverage",
    "Build the coverage preset, run its tests and write the report.",
    (
        Flavor(
            "Build the coverage preset, run its tests and write the report"
            " to build/coverage/report.",
            coverage,
            "",
            args=(VERBOSE,),
            details=(
                "Clang source-based coverage of every umbra source file, those"
                " no test reaches at 0%; the tests and the bridges to the"
                " dependencies are left out, and the GPU module is reported"
                " apart. It informs and has no minimum: CI runs it in its"
                " nightly run."
            ),
        ),
        Flavor(
            "Write the coverage of each module, from the report, to the"
            " job's summary.",
            coverage_summary,
            "--summary",
            flag=switch("--summary", "", "write the coverage of each module"),
            details=(
                "Outside GitHub Actions the table is printed. It never fails"
                " for a percentage."
            ),
            ci=True,
        ),
    ),
)

FUZZ = Command(
    "fuzz",
    "Fuzz umbra's own parsers.",
    (
        Flavor(
            "Build the fuzz targets of umbra's own parsers and fuzz each"
            " one, or the one given, for a while.",
            fuzz,
            f"{FUZZ_TARGETS[0]} --seconds 300",
            args=(
                Arg(
                    (),
                    "fuzz_target",
                    "the target to fuzz; every one when none is given",
                    metavar="TARGET",
                    choices=FUZZ_TARGETS,
                    nargs="?",
                ),
                Arg(
                    ("--seconds",),
                    "fuzz_seconds",
                    f"how long to fuzz each target (default {FUZZ_SECONDS})",
                    metavar="N",
                    parse=int,
                ),
                VERBOSE,
            ),
            details=(
                "libFuzzer under ASan and UBSan, from each target's seed"
                " corpus (fuzz/corpus/) and the corpus that earlier runs kept"
                " in build/fuzz/corpus/; a crash stops the command and leaves"
                " its input in build/fuzz/."
            ),
        ),
        Flavor(
            "Build the fuzz targets for ClusterFuzzLite, in its builder"
            " image, and put each in OUT with its seed corpus.",
            fuzz_oss_fuzz,
            "--oss-fuzz",
            flag=switch(
                "--oss-fuzz", "", "build the fuzz targets for ClusterFuzzLite"
            ),
            details=(
                "Builds "
                + " and ".join(OSS_FUZZ_DEPENDENCIES)
                + " from SRC/deps into WORK/prefix, then"
                " the targets of SRC/umbra in WORK/umbra with"
                " LIB_FUZZING_ENGINE, the"
                " compiler CXX and its flags CXXFLAGS; each target goes to"
                " OUT with its seed corpus as <target>_seed_corpus.zip."
                " .clusterfuzzlite/build.sh runs it. It needs the variables"
                " that ClusterFuzzLite's compile sets, "
                + ", ".join(OSS_FUZZ_VARIABLES)
                + ", and fails when one is not set."
            ),
        ),
        Flavor(
            "Fuzz the targets that ClusterFuzzLite built, from the corpus"
            " that the batch runs keep, for a time that they share.",
            fuzz_code_change,
            "--code-change address --total-seconds 120",
            flag=Arg(
                ("--code-change",),
                "code_change",
                "fuzz the targets that ClusterFuzzLite built under"
                " SANITIZER, address or undefined",
                metavar="SANITIZER",
                choices=FUZZ_SANITIZERS,
            ),
            args=(
                Arg(
                    ("--total-seconds",),
                    "total_seconds",
                    "how long to fuzz, shared by the targets",
                    metavar="N",
                    required=True,
                    parse=int,
                ),
            ),
            details=(
                "The code-change jobs of the fuzz workflow run it after"
                " ClusterFuzzLite's build_fuzzers, in place of its"
                " run_fuzzers. It makes two requests to the GitHub API for"
                " each target. A crash that reproduces fails it, and its"
                " input goes to build/fuzz/crashes/ (see"
                " forge/fuzz_code_change.py). gh authenticates with"
                " GH_TOKEN, which needs actions: read."
            ),
            ci=True,
        ),
    ),
)

FORMAT = Command(
    "format",
    "Format the C++ and Python sources.",
    (
        Flavor(
            "Format the C++ sources with clang-format and the Python ones"
            " with pyink and isort.",
            format_sources,
            "",
        ),
        Flavor(
            "Change no file: fail when one is not formatted.",
            format_sources,
            "--check",
            flag=switch(
                "--check", "check", "fail when a file is not formatted"
            ),
        ),
    ),
)

LINT = Command(
    "lint",
    "Check without changing any file: validators, formatting, static"
    " analysis.",
    (
        Flavor(
            "Run the validators shared with the git hooks, the formatting"
            " check and the static analysis.",
            lint,
            "--since HEAD^1",
            args=(LINT_SINCE, JSON),
            details=(
                "The validators are the file validators on every tracked file,"
                " CLAUDE.md against what it copies, the current branch name"
                " and the commit messages since develop; the static analysis is"
                " clang-tidy with umbra's rules, pylint, actionlint and the"
                " embedded Python checks."
                " With --since BASE, the static analysis covers only the files"
                " changed since BASE and the translation units they affect, or"
                " every file when the change reaches them all (the build"
                " configuration, the image, the rules). With --json FILE, every"
                " failure of the checks that ran, whichever found it, is also"
                " written to FILE as a record: file, line, rule and message."
            ),
        ),
        Flavor(
            "Run one check: descriptions, that every C++ file in scope opens"
            " with a description block; modules, that the target graph is"
            " acyclic and keeps the layers, and that each module includes"
            " only the modules it depends on; tense, that comments and"
            " documents say what the code is; visibility, that the files"
            " which reach oneTBB keep the default visibility in Release;"
            " comment-only, that a change since --since changes no code.",
            lint,
            "--only descriptions",
            flag=Arg(
                ("--only",),
                "only",
                "run only that check",
                choices=tuple(ONLY),
            ),
            args=(LINT_SINCE, JSON),
            details=(
                "The description block continues the SPDX header's comment"
                " after a bare '//' line, in src/, include/, apps/umbra/,"
                " tests/ and bench/; only its presence is checked, review"
                " judges what it says. The target graph is the one CMake"
                " writes, modules, executables and tests: CMake accepts cycles"
                " between static libraries. A loadable module's edges are the"
                " modules whose headers it sees or whose sources it compiles."
                " tense fails on issue numbers in"
                " code and on phrases about the past or the future. The ADRs,"
                " CHANGELOG.md and ROADMAP.md are exempt, and the default lint"
                " runs it too. visibility fails a C++ source that includes"
                " oneTBB, directly or through umbra's headers or OpenUSD's,"
                " and that its"
                " CMakeLists.txt does not mark with"
                " umbra_keep_default_visibility, and a mark that is not"
                " needed; the default lint runs it too. comment-only reads"
                " --since, origin/develop by default, and compares HEAD with"
                " its merge base. It fails when a C++ file's tokens change, or"
                " a Python file's syntax tree without its docstrings, or a"
                " CMake file's code without its comments. A change to any"
                " other file but Markdown fails it too. The other checks"
                " ignore --since."
            ),
        ),
        Flavor(
            "Lint the C++ code: the file validators on the C++ sources and"
            " what builds them, clang-format, clang-tidy with umbra's rules"
            " and the description blocks.",
            lint_cpp,
            "--cpp --since HEAD^1",
            flag=switch("--cpp", "", "lint the C++ code"),
            args=(LINT_SINCE, JSON),
            details=(
                "With --since BASE, clang-tidy and umbra's rules analyze"
                " only the translation units that the files changed"
                " since BASE affect, or every one when the change reaches them"
                " all. The validators and clang-format check every file of the"
                " kind. CI's lint-cpp job runs it."
            ),
        ),
        Flavor(
            "Lint the Python: the file validators, pyink, isort and pylint, on"
            " every Python file.",
            lint_python,
            "--python",
            flag=switch("--python", "", "lint the Python"),
            args=(JSON,),
            details="CI's lint-python job runs it.",
        ),
        Flavor(
            "Lint the workflows: the file validators, actionlint and the"
            " checks of the Python embedded in them.",
            lint_workflows,
            "--workflows",
            flag=switch("--workflows", "", "lint the workflows"),
            args=(JSON,),
            details="CI's lint-workflows job runs it.",
        ),
        Flavor(
            "Check the prose: the file validators on every tracked file, and"
            " CLAUDE.md against what it copies.",
            lint_docs,
            "--docs",
            flag=switch("--docs", "", "check the documents and comments"),
            args=(JSON,),
            details=(
                "The validators read the documents and the comments of the"
                " code: SPDX, NOLINT, SAFETY, the tense and the size of the"
                " reference images among them. CI's lint-docs job runs it, on"
                " the runner, since it needs only Python 3."
            ),
        ),
        Flavor(
            "Write the failures of a lint's JSON records (lint --json) to the"
            " job's summary.",
            lint_summary,
            "--summary build/lint.json",
            flag=value(
                "--summary",
                "summary",
                "write the failures of the JSON records FILE",
                "FILE",
            ),
            details=(
                "A table of the failures, each with its file and line. Outside"
                " GitHub Actions the table is printed; a missing file, a lint"
                " that stopped before writing it, is said and is not a"
                " failure."
            ),
        ),
    ),
)

BENCH = Command(
    "bench",
    "Run the benchmarks, or compare two runs.",
    (
        Flavor(
            "Build the release preset, run its benchmarks and file the"
            " results in build/bench/results.",
            bench_run,
            "--suite full --tier micro",
            args=(
                Arg(
                    ("--suite",),
                    "suite",
                    "quick (the default): 5 repetitions; full: 10, and the"
                    " larger sizes; smoke: every case once, to catch a crash",
                    choices=bench_module.SUITES,
                ),
                Arg(
                    ("--label",),
                    "bench_label",
                    "run only the cases that need a GPU, which are otherwise"
                    " left out",
                    choices=bench_module.LABELS,
                ),
                Arg(
                    ("--tier",),
                    "tier",
                    "run only the cases of a tier: micro, the Google Benchmark"
                    " cases; macro, whole renders of umbra on scenes, measured"
                    " by their stats report",
                    choices=bench_module.TIERS,
                ),
                value(
                    "--filter",
                    "bench_filter",
                    "run only the cases whose name matches REGEX",
                    "REGEX",
                ),
                VERBOSE,
            ),
            details=(
                "Informative: a failing case or a crash fails the command, a"
                " slower number never does. The results file is named"
                " <date>-<commit>-<machine>.json, the machine a hash of the"
                " CPU, its cores, the GPUs and the architecture. A build type"
                " other than Release is refused, and a CPU frequency governor"
                " other than performance is warned about. The macro tier"
                " renders the scenes generated in build/bench/scenes, and the"
                " production scenes the environment variable"
                " UMBRA_BENCH_SCENES names (paths separated by ':', each a USD"
                " file or a directory of them), with umbra render."
            ),
        ),
        Flavor(
            "Compare two benchmark runs, each a results file or a commit,"
            " case by case: faster, slower or within noise.",
            bench_compare,
            "--compare HEAD~1 HEAD",
            flag=Arg(
                ("--compare",),
                "compare",
                "compare the run BASE with the run NEW",
                metavar=("BASE", "NEW"),
                nargs=2,
            ),
            args=(
                value(
                    "--markdown",
                    "markdown",
                    "also append the table to FILE as Markdown, e.g."
                    " $GITHUB_STEP_SUMMARY",
                    "FILE",
                ),
            ),
            details=(
                "It builds and runs nothing. Cases are matched by name and"
                " machine. A case is within noise when the IQR bands of the"
                " two runs overlap or the medians differ by less than 2 %. A"
                " commit names the newest results file of it in"
                " build/bench/results, smoke runs left out. Exits 0 whatever"
                " the verdicts, 1 when a run cannot be read."
            ),
        ),
        Flavor(
            "Fetch the benchmark results of the last successful nightly run"
            " on develop, the base of the bench job's comparison.",
            bench_baseline,
            "--baseline",
            flag=switch("--baseline", "", "fetch the results of develop"),
            details=(
                "Downloads the bench-results artifacts of the successful"
                " develop runs, newest first, into build/bench/baseline until"
                " one holds results of the machine and suite of the newest run"
                " in build/bench/results, else takes the newest; its path is"
                " the step output results, empty when no run kept any."
            ),
            ci=True,
        ),
    ),
)

CLEAN = Command(
    "clean",
    "Remove what the builds built.",
    (
        Flavor(
            "Remove what the builds built, keeping their configuration and"
            " the benchmark results.",
            clean,
            "",
            args=(VERBOSE,),
        ),
        Flavor(
            "Remove the build trees, with their configuration, and the"
            " benchmark results.",
            clean_all,
            "--all",
            flag=switch("--all", "", "remove the build directory"),
        ),
    ),
)

STATS = Command(
    "stats",
    "Count the lines of umbra's own files, by language.",
    (
        Flavor(
            "Count the files, lines, code, comments, blanks and complexity of"
            " umbra's own files, by language, with scc.",
            stats,
            "",
            details=(
                "Counts every file of the repository that .gitignore does not"
                " ignore, except the dependencies' sources in third_party/ and"
                " the worktrees in .claude/. The complexity counts the"
                " branches and loops of the code. scc also estimates what the"
                " code would cost to write, by the COCOMO model."
            ),
        ),
    ),
)

AUDIT = Command(
    "audit",
    "Check a build tree, or the ELF files under some paths.",
    (
        Flavor(
            "Check a build tree: the GPU module (debug and release), no GCC"
            " runtime and no CUDA driver.",
            audit,
            "--preset asan",
            args=(
                preset_arg(
                    CHECK_PRESETS,
                    "the build tree, build/PRESET: debug (the default),"
                    " release, asan, tsan or rtsan",
                ),
            ),
            details=(
                "The debug and release trees have the GPU module; no ELF"
                " file needs a GCC"
                " runtime; none needs the CUDA driver unless it is a module"
                " loaded at run time."
            ),
        ),
        Flavor(
            "Check that the release build is repeatable: two builds of the"
            " same sources install the same bytes.",
            repeatable,
            "--repeatable",
            flag=switch(
                "--repeatable", "", "build the release preset twice and compare"
            ),
            details=(
                "Builds umbra and the GPU module of the release preset twice,"
                " without ccache, in build/repeatable/first and"
                " build/repeatable/second, installs each next to its tree and"
                " compares the two installed trees path by path. It takes"
                " two cold release builds. CI runs it in its nightly run and"
                " on a release pull request, in its repeatable job."
            ),
        ),
        Flavor(
            "Check that no ELF file under the paths needs a GCC runtime,"
            " directly or through its dependencies; every dependency must"
            " also resolve.",
            no_gcc_runtime,
            "--no-gcc-runtime /usr/local",
            flag=Arg(
                ("--no-gcc-runtime",),
                "no_gcc_runtime",
                "check the ELF files under each PATH, a file or directory",
                metavar="PATH",
                nargs="+",
            ),
        ),
        Flavor(
            "Check that no ELF file under the paths needs the CUDA driver,"
            " except the modules loaded at run time.",
            no_libcuda,
            "--no-libcuda /opt/umbra",
            flag=Arg(
                ("--no-libcuda",),
                "no_libcuda",
                "check the ELF files under each PATH, a file or directory",
                metavar="PATH",
                nargs="+",
            ),
        ),
        Flavor(
            "Check that no arm64 ELF file under the paths needs SVE, except"
            " in the functions selected at run time after detecting it.",
            no_sve,
            "--no-sve /opt/umbra",
            flag=Arg(
                ("--no-sve",),
                "no_sve",
                "check the arm64 ELF files under each PATH, a file or"
                " directory",
                metavar="PATH",
                nargs="+",
            ),
            details=(
                "The arm64 image targets Armv8.2-A, without SVE. A"
                " function named *_sve or *_sve2 may use it: libaom selects"
                " those only after detecting SVE."
            ),
        ),
    ),
)

CI = Command(
    "ci",
    "Check what CI checks of its run: the pull request, the jobs it needs"
    " and their results; dispatch a run; keep its compiler caches; decide"
    " and report the nightly run.",
    (
        Flavor(
            "Check the branch name and the commits of the run's pull"
            " request.",
            branch_and_commits,
            "--branch-and-commits",
            flag=switch(
                "--branch-and-commits",
                "",
                "check the branch name and the commits",
            ),
            ci=True,
        ),
        Flavor(
            "Check the title of the run's pull request, and that its"
            " description names every reference image it changes.",
            title_and_description,
            "--title-and-description",
            flag=switch(
                "--title-and-description",
                "",
                "check the title and the description",
            ),
            ci=True,
        ),
        Flavor(
            "Dispatch the ci workflow on a branch, for a pull request whose"
            " base branch changes.",
            dispatch_ci,
            "--dispatch --branch feature/1-x",
            flag=switch("--dispatch", "", "dispatch the ci workflow"),
            args=(
                value(
                    "--branch",
                    "branch",
                    "the branch to dispatch on",
                    "NAME",
                    required=True,
                ),
            ),
            details=(
                "gh authenticates with GH_TOKEN, which needs actions: write."
            ),
            ci=True,
        ),
        Flavor(
            "Tell which checks the run needs, by the components of the"
            " repository that its pull request changes.",
            changes,
            "--changes",
            flag=switch("--changes", "", "tell which checks the run needs"),
            details=(
                "The answers are the step outputs, one per check, such as"
                " lint_cpp and check_umbra_debug (see forge/changes.py)."
            ),
            ci=True,
        ),
        Flavor(
            "Pass when every job the run needed passed or was skipped.",
            gate,
            "--gate",
            flag=switch("--gate", "", "check the jobs the run needed"),
            ci=True,
        ),
        Flavor(
            "Tell whether a scheduled nightly run starts: not when develop"
            " holds no commit newer than the last nightly run that passed, or"
            " only commits that change documents.",
            nightly_start,
            "--nightly-start",
            flag=switch(
                "--nightly-start", "", "tell whether the nightly run starts"
            ),
            details=(
                "The answer is the step output starts (see forge/nightly.py);"
                " gh authenticates with GH_TOKEN, which needs actions: read"
                " and contents: read."
            ),
            ci=True,
        ),
        Flavor(
            "Open or update the issue of a failed nightly run, with its"
            " failed jobs and the commits since the last one that passed;"
            " close the issue when the run passed.",
            nightly_report,
            "--nightly-report",
            flag=switch(
                "--nightly-report", "", "keep the issue of the failed nights"
            ),
            details=(
                "It reads the run's jobs from the GitHub API; gh"
                " authenticates with GH_TOKEN, which needs actions: read and"
                " issues: write."
            ),
            ci=True,
        ),
        Flavor(
            "Evict from the local ccache every entry the build did not use,"
            " before the cache is saved.",
            trim_ccache,
            "--trim-ccache",
            flag=switch(
                "--trim-ccache", "", "trim the ccache to what the build used"
            ),
            details=(
                "An entry last used before ccache's statistics were zeroed,"
                " just before the build, goes (see forge/ci_caches.py)."
            ),
        ),
        Flavor(
            "Delete the ccaches on the run's ref that its passing build jobs"
            " saved newer ones of.",
            prune_caches,
            "--prune-caches",
            flag=switch("--prune-caches", "", "delete the superseded ccaches"),
            details=(
                "It reads the jobs' results from NEEDS; gh authenticates with"
                " GH_TOKEN, which needs actions: write."
            ),
            ci=True,
        ),
        Flavor(
            "Delete every cache of the closed pull request's merge ref.",
            drop_caches,
            "--drop-caches",
            flag=switch(
                "--drop-caches", "", "delete the pull request's caches"
            ),
            details=(
                "gh authenticates with GH_TOKEN, which needs actions: write."
            ),
            ci=True,
        ),
    ),
)

DEPS = Command(
    "deps",
    "Check and update the dependencies: the third-party submodules, the"
    " pinned downloads and the deps image pin.",
    (
        Flavor(
            "Check the third-party versions manifest against the submodules,"
            " the license allow-list and the upstream tags.",
            third_party,
            "--third-party",
            flag=switch("--third-party", "", "check the versions manifest"),
        ),
        Flavor(
            "Check that the devcontainer pins the deps image of the current"
            " inputs.",
            pin,
            "--pin ghcr.io/o/umbra-deps:0123456789abcdef",
            flag=value(
                "--pin",
                "pin",
                "check the pin against IMAGE, the deps image that the current"
                " inputs hash to",
                "IMAGE",
            ),
        ),
        Flavor(
            "Pin the deps image in the devcontainer configuration of a"
            " branch, then dispatch its workflows when CI has something new"
            " to check.",
            pin_devcontainer,
            "--pin-devcontainer ghcr.io/o/umbra-deps:0123456789abcdef"
            " --tag 0123456789abcdef --branch feature/1-x",
            flag=value(
                "--pin-devcontainer", "pin_devcontainer", "pin IMAGE", "IMAGE"
            ),
            args=(
                value(
                    "--tag", "pin_tag", "the image's tag", "TAG", required=True
                ),
                value(
                    "--branch",
                    "branch",
                    "the branch to pin",
                    "NAME",
                    required=True,
                ),
                switch(
                    "--published",
                    "pin_published",
                    "the run published the image",
                ),
            ),
            details=(
                "It dispatches the ci and pull-request workflows on the branch"
                " when it commits a new pin, when the run published the image"
                " (--published), or when the last ci run of the branch's head"
                " failed for want of the image (see forge/pin_devcontainer.py)."
            ),
            ci=True,
        ),
        Flavor(
            "Open a pull request per submodule with a newer upstream release"
            " tag.",
            bump_submodules,
            "--bump-submodules --base develop --label dependencies",
            flag=switch("--bump-submodules", "", "open the pull requests"),
            args=(
                value(
                    "--base",
                    "base",
                    "the base branch of the pull requests",
                    "BRANCH",
                    required=True,
                ),
                value(
                    "--label",
                    "pr_label",
                    "the label of the pull requests, created when missing",
                    "NAME",
                    required=True,
                ),
            ),
            ci=True,
        ),
        Flavor(
            "Check that every vulnerability the scans ignore says why it does"
            " not affect umbra, and when that was checked.",
            vulnerability_ignores,
            "--vulnerability-ignores",
            flag=switch(
                "--vulnerability-ignores",
                "vulnerability_ignores",
                "check the ignored vulnerabilities",
            ),
            details=(
                "Reads OSV-Scanner's and Grype's configurations in"
                " .github/vulnerabilities/: every entry has its"
                " vulnerability and a reason that starts with the date it"
                " was checked (YYYY-MM-DD: ...), and every OSV-Scanner entry"
                " an ignoreUntil."
            ),
        ),
        Flavor(
            "Write the SBOM of the latest release's image of an architecture,"
            " or of its penumbra image, for the vulnerability scan.",
            release_sbom,
            "--release-sbom sbom.spdx.json --arch amd64",
            flag=value(
                "--release-sbom", "release_sbom", "write it to FILE", "FILE"
            ),
            args=(
                Arg(
                    ("--arch",),
                    "arch",
                    "the architecture of umbra's platform image",
                    choices=tuple(layer_image_module.ARCHES),
                ),
                switch(
                    "--penumbra",
                    "release_sbom_penumbra",
                    "the SBOM of the penumbra image",
                ),
            ),
            details=(
                "Sets the step output found: false, with a notice, until the"
                " first release, whose scan is then skipped. The penumbra"
                " image has one SBOM, of its image index."
            ),
            one_of=("--arch", "--penumbra"),
            ci=True,
        ),
        Flavor(
            "Report the pinned toolchain downloads that have a newer stable"
            " release upstream.",
            check_downloads,
            "--check-downloads",
            flag=switch(
                "--check-downloads", "", "compare the pinned downloads"
            ),
            args=(
                value(
                    "--issue-label",
                    "issue_label",
                    "also open, update or close the report issue, labelled"
                    " NAME, created when missing",
                    "NAME",
                ),
            ),
            details="The downloads are those that docker/toolchain.Dockerfile"
            " pins by version and SHA-256: CUDA, its components, OptiX, the"
            " OptiX Toolkit, ISPC and the toolchain image's prebuilt tools."
            " It only"
            " reports, and exits 0 whether or not one is behind; 1 when an"
            " upstream cannot be read. --issue-label needs"
            " GITHUB_REPOSITORY and gh.",
        ),
        Flavor(
            "Check out the submodules of a layer image.",
            checkout_submodules,
            "--checkout-submodules toolchain --touch",
            flag=Arg(
                ("--checkout-submodules",),
                "checkout_submodules",
                "check out the submodules of LAYER",
                metavar="LAYER",
                choices=layer_image_module.LAYERS,
            ),
            args=(
                switch(
                    "--touch",
                    "touch",
                    "give the files of each submodule its commit time",
                ),
            ),
            details="--touch keeps a cached build tree newer than the sources.",
            ci=True,
        ),
    ),
)

ARCH_CHOICES = tuple(layer_image_module.ARCHES)
IMAGE = Command(
    "image",
    "Build, publish and check the container images.",
    (
        Flavor(
            "Resolve the pinned deps image and check that it is published.",
            resolve_image,
            "--resolve",
            flag=switch("--resolve", "", "resolve the pinned deps image"),
            ci=True,
        ),
        Flavor(
            "Compute the content-addressed reference of a container image"
            " layer.",
            layer_image,
            "--layer deps --arch arm64",
            flag=Arg(
                ("--layer",),
                "layer",
                "compute the reference of LAYER",
                metavar="LAYER",
                choices=layer_image_module.LAYERS,
            ),
            args=(
                Arg(
                    ("--arch",),
                    "arch",
                    "also write the platform image of that architecture",
                    choices=ARCH_CHOICES,
                ),
            ),
            details=(
                "The reference is ghcr.io/<owner>/umbra-<layer>:<tag>, the tag"
                " a hash of the layer's inputs at HEAD (and of its parent's"
                " reference); it is written to the step outputs, with --arch"
                " also the platform image <reference>-<arch>."
            ),
            ci=True,
        ),
        Flavor(
            "Join the platform images of a layer image into its manifest"
            " list, and check that it names every architecture.",
            manifest_list,
            "--manifest-list ghcr.io/o/umbra-deps:0123456789abcdef",
            flag=value(
                "--manifest-list",
                "manifest_list",
                "push the manifest list REF",
                "REF",
            ),
            details=(
                "Pushes REF as the list of "
                + " and ".join(f"REF-{arch}" for arch in ARCH_CHOICES)
                + ", which must be published."
            ),
            ci=True,
        ),
        Flavor(
            "Tell which image layers miss a published image: their manifest"
            " list or a platform image.",
            missing_layers,
            "--missing",
            flag=switch("--missing", "", "tell which layers miss an image"),
            details=(
                "The answer is a step output per layer, toolchain and deps,"
                " true when the layer misses an image. A layer's images are"
                " the manifest list of the tag that its inputs hash to, and"
                " the platform image of each architecture."
            ),
            ci=True,
        ),
        Flavor(
            "Tell whether an image is published in its registry.",
            published,
            "--published ghcr.io/o/umbra-deps:0123456789abcdef",
            flag=value("--published", "published", "look up REF", "REF"),
            details=(
                "The answer is written to the step output exists and, when"
                " the image is published, the hex SHA-256 digest of its"
                " manifest to sha256."
            ),
            ci=True,
        ),
        Flavor(
            "Load a directory or a package image into a BuildKit cache"
            " mount, or save the mount into one.",
            buildkit_cache,
            "--buildkit-cache load --builder b --id ccache --target"
            " /root/.cache/ccache --from-package umbra-ccache",
            flag=Arg(
                ("--buildkit-cache",),
                "buildkit_cache",
                "load into the cache mount, or save it",
                choices=("load", "save"),
            ),
            args=(
                value(
                    "--builder",
                    "builder",
                    "the buildx builder",
                    "NAME",
                    required=True,
                ),
                value(
                    "--id",
                    "cache_id",
                    "the id of the cache mount",
                    "ID",
                    required=True,
                ),
                value(
                    "--target",
                    "cache_target",
                    "where the Dockerfile mounts it",
                    "DIR",
                    required=True,
                ),
                value(
                    "--from-dir",
                    "from_dir",
                    "load a directory, then remove it",
                    "DIR",
                ),
                value(
                    "--from-package",
                    "from_package",
                    "load the image ghcr.io/<owner>/NAME:latest, if"
                    " published",
                    "NAME",
                ),
                value("--to-dir", "to_dir", "save into a directory", "DIR"),
                value(
                    "--to-package",
                    "to_package",
                    "save into the image ghcr.io/<owner>/NAME:latest and"
                    " push it",
                    "NAME",
                ),
            ),
            one_of=("--from-dir", "--from-package", "--to-dir", "--to-package"),
            ci=True,
        ),
        Flavor(
            "Verify the tools and runtimes of the toolchain image it runs"
            " in.",
            verify_toolchain,
            "--verify-toolchain",
            flag=switch("--verify-toolchain", "", "verify the toolchain"),
            details=(
                "Also checks that its test programs use only the LLVM"
                " runtimes."
            ),
            ci=True,
        ),
        Flavor(
            "Tag a pushed image in its registry with every given reference.",
            tag_image,
            "--tag ghcr.io/o/umbra@sha256:0123 ghcr.io/o/umbra:1.2.3,"
            "ghcr.io/o/umbra:latest",
            flag=Arg(
                ("--tag",),
                "tag_image",
                "tag IMAGE@DIGEST, the image by digest, with TAGS, its"
                " references, comma-separated",
                metavar=("IMAGE@DIGEST", "TAGS"),
                nargs=2,
            ),
            details="Each reference points to the image's manifest itself.",
        ),
        Flavor(
            "Sign a pushed image with cosign, keyless, under the identity of"
            " the GitHub Actions job.",
            sign,
            "--sign ghcr.io/o/umbra@sha256:0123 --bundle image.sigstore.json",
            flag=value(
                "--sign",
                "sign",
                "sign IMAGE@DIGEST, the image by digest",
                "IMAGE@DIGEST",
            ),
            args=(
                value(
                    "--bundle",
                    "bundle",
                    "also write the Sigstore bundle of the signature to"
                    " FILE",
                    "FILE",
                ),
            ),
            ci=True,
        ),
        Flavor(
            "Verify the cosign signature of an image by each given"
            " reference, under the identity of the GitHub Actions workflow"
            " run.",
            verify_image,
            "--verify ghcr.io/o/umbra:1.2.3,ghcr.io/o/umbra:latest",
            flag=value(
                "--verify", "verify", "verify TAGS, comma-separated", "TAGS"
            ),
            ci=True,
        ),
        Flavor(
            "Write the SPDX SBOM of the release image: its Ubuntu packages,"
            " umbra and the submodules in it.",
            sbom,
            "--sbom umbra:test --output sbom.spdx.json",
            flag=value(
                "--sbom",
                "sbom",
                "describe IMAGE, in docker or in its registry",
                "IMAGE",
            ),
            args=(
                value(
                    "--output",
                    "output",
                    "the file to write",
                    "FILE",
                    required=True,
                ),
            ),
            details=(
                "SPDX 2.3: the Ubuntu packages come from Chisel's manifest,"
                " with their copyright files, and each submodule with its"
                " tag, commit and license."
            ),
        ),
    ),
)

COMPLETION = Command(
    "completion",
    "Print the bash completion script of forge's commands.",
    (
        Flavor(
            "Print the bash script that completes forge's commands, their"
            " flavors and options, and the values of the options with a fixed"
            " set, for python3 -m forge and the alias forge.",
            completion,
            "bash",
            args=(
                Arg(
                    (),
                    "shell",
                    "the shell: bash",
                    metavar="SHELL",
                    choices=("bash",),
                ),
            ),
            details=("Source it from ~/.bashrc (see CONTRIBUTING.md)."),
        ),
    ),
)

RELEASE = Command(
    "release",
    "Check and publish a release.",
    (
        Flavor(
            "Render the README's showcase image, docs/images/showcase.png,"
            " from examples/showcase.usda.",
            showcase,
            "--showcase",
            flag=switch(
                "--showcase", "", "render the showcase scene into its image"
            ),
            details=(
                "Builds umbra with the release preset and renders the scene"
                " into build/showcase on the CPUs of the machine, then"
                " denoises it with umbra denoise. The image is the layer"
                " umbraDenoise of its product, converted from ACEScg to sRGB"
                " through OCIO's ACES 2.0 SDR view."
            ),
            args=(VERBOSE,),
        ),
        Flavor(
            "Check the version, changelog and tags of a release or hotfix"
            " branch.",
            release_branch,
            "--branch release/1.2.0",
            flag=Arg(
                ("--branch",),
                "branch",
                "check NAME; by default, the branch of the GitHub Actions run",
                metavar="NAME",
                nargs="?",
            ),
        ),
        Flavor(
            "Check that the release tag is signed, vX.Y.Z and on main, and"
            " name the release image's tags.",
            release_tag,
            "--tag v1.2.0",
            flag=Arg(
                ("--tag",),
                "release_tag",
                "check NAME, vX.Y.Z; by default, the tag of the GitHub"
                " Actions run",
                metavar="NAME",
                nargs="?",
            ),
            details=(
                "The tag must be annotated and signed, on main, with the CMake"
                " project version X.Y.Z. The ci run of its commit's push to"
                " main must end in success: the command waits for a run in"
                " progress, and needs gh with a token. The image's tags are"
                " X.Y.Z, X.Y, X and latest."
            ),
            ci=True,
        ),
        Flavor(
            "Check the contract of the release image and start umbra in it.",
            release_image,
            "--image umbra:test",
            flag=value(
                "--image",
                "release_image",
                "check IMAGE, in docker or in its registry",
                "IMAGE",
            ),
            details=(
                "The contract: user and group 65532, which own /work; its"
                " entrypoint, command and working directory; no shell,"
                " package manager or other program. umbra starts in it with"
                " no network."
            ),
            ci=True,
        ),
        Flavor(
            "Write the assets of a release's GitHub Release, named after the"
            " CMake project version, and its notes from CHANGELOG.md.",
            release_assets,
            "--assets release-assets --arch amd64 --sbom sbom.spdx.json",
            flag=value("--assets", "assets", "write them into DIR", "DIR"),
            args=(
                Arg(
                    ("--arch",),
                    "arch",
                    "the architecture of the platform image the assets"
                    " describe; none for the image index",
                    choices=ARCH_CHOICES,
                ),
                switch(
                    "--penumbra",
                    "penumbra_assets",
                    "the assets describe the penumbra image",
                ),
                *(
                    value(
                        f"--{asset.option}",
                        ASSET_FIELDS[asset.option],
                        f"the {asset.label}",
                        "FILE",
                    )
                    for asset in release_assets_module.ASSETS
                ),
            ),
            details=(
                "With --arch, those of a platform image: its build provenance"
                " (*-ARCH.intoto.jsonl), its signature bundle"
                " (*-ARCH.sigstore.json) and its SBOM (*-ARCH.spdx.json), or"
                " only the SBOM without --provenance and --signature, as in"
                " the dry run of a release pull request. Without --arch, the"
                " image index's build provenance and signature bundle. With"
                " --penumbra, the penumbra image's three (penumbra-X.Y.Z.*)."
                " Each is checked to be of its kind."
            ),
        ),
        Flavor(
            "Join the platform images of a release, as its assets' build"
            " provenances name them, into an image index pushed by digest.",
            release_index,
            "--index ghcr.io/o/umbra release-assets",
            flag=Arg(
                ("--index",),
                "index",
                "push the index of the repository IMAGE, from the assets in"
                " DIR",
                metavar=("IMAGE", "DIR"),
                nargs=2,
            ),
            details=(
                "The index must name linux/"
                + " and linux/".join(ARCH_CHOICES)
                + "; its digest and its platform images are written to the"
                " step outputs digest and platforms."
            ),
            ci=True,
        ),
        Flavor(
            "Build penumbra's command line as a wheel, of the CMake project"
            " version, for the release's assets and the penumbra image.",
            release_wheel,
            "--wheel release-assets",
            flag=value("--wheel", "wheel", "write it into DIR", "DIR"),
            details=(
                "penumbra-X.Y.Z-py3-none-any.whl, installable with pipx;"
                " built from a copy of apps/penumbra."
            ),
        ),
        Flavor(
            "Check the contract of the penumbra image and start penumbra in"
            " it.",
            release_penumbra,
            "--penumbra-image penumbra:test",
            flag=value(
                "--penumbra-image",
                "penumbra_image",
                "check IMAGE, in docker or in its registry",
                "IMAGE",
            ),
            details=(
                "The contract: user and group 65532, its entrypoint, command"
                " and working directory /var/lib/penumbra. With no network,"
                " penumbra prints the CMake project version and the engine's"
                " and agent's help, and podman starts."
            ),
        ),
        Flavor(
            "Write the SPDX SBOM of the penumbra image: penumbra, its pinned"
            " Python packages and the Ubuntu packages of its base.",
            release_penumbra_sbom,
            "--penumbra-sbom penumbra:test sbom.spdx.json",
            flag=Arg(
                ("--penumbra-sbom",),
                "penumbra_sbom",
                "describe IMAGE in FILE",
                metavar=("IMAGE", "FILE"),
                nargs=2,
            ),
        ),
        Flavor(
            "Create the GitHub Release of the run's release tag from the"
            " assets and notes that --assets wrote.",
            github_release,
            "--github release-assets",
            flag=value(
                "--github",
                "github",
                "publish the assets and notes in DIR",
                "DIR",
            ),
            details=(
                "Every asset must be there and the tag must have no release"
                " yet; gh authenticates with GH_TOKEN."
            ),
            ci=True,
        ),
    ),
)

# The commands, in the order of the listing.
COMMANDS = (
    BUILD,
    CHECK,
    COVERAGE,
    FUZZ,
    FORMAT,
    LINT,
    BENCH,
    CLEAN,
    AUDIT,
    STATS,
    CI,
    DEPS,
    IMAGE,
    COMPLETION,
    RELEASE,
)
