# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The steps of each forge command, and how they run.

A command is a list of steps, run in order until the first that fails. A
step is a program run as a subprocess from the repository root (cmake, ctest,
compute-sanitizer, a script) or a module of ``checks`` or ``forge`` imported
and called with an explicit argv. Each step is echoed to stderr before it
runs, prefixed with ``+ ``: a program as its command line, preceded by the
environment variables it sets, and a call as its module and arguments.
"""

from collections.abc import Callable, Mapping, Sequence
import dataclasses
import enum
import importlib
import os
import pathlib
import platform
import shlex
import subprocess
import sys

from checks import git
from forge import github
from forge import layer_image as layer_image_module
from forge import release_assets as release_assets_module

BUILD_DIR = git.REPO_ROOT / "build"
# The exit status of a program that cannot start.
NOT_FOUND_STATUS = 127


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


# The presets that build and check accept: debug, or release (LTO).
BUILD_PRESETS = (Preset.DEBUG, Preset.RELEASE)
# The build trees that audit accepts.
AUDIT_PRESETS = (
    Preset.DEBUG,
    Preset.RELEASE,
    Preset.ASAN,
    Preset.TSAN,
    Preset.RTSAN,
)
# The build trees that have the GPU module: the sanitizer presets leave it out.
GPU_PRESETS = (Preset.DEBUG, Preset.RELEASE)
# The machines, as platform.machine() names them, whose builds have the GPU
# module: CUDA is not built for arm64
# (docs/adr/0029-linux-arm64-is-a-native-target.md).
GPU_MACHINES = ("x86_64",)
# The checks of the ELF files of a build tree, shared with the deps workflow.
ELF_CHECKS = ("forge.no_gcc_runtime", "forge.no_libcuda")

# The fuzz targets of the network parsers (fuzz/), each with its seed
# corpus in fuzz/corpus/<target>/.
FUZZ_TARGETS = (
    "mdns_records_fuzzer",
    "cluster_connection_fuzzer",
    "remote_change_set_fuzzer",
)
# How long fuzz runs each target by default, in seconds.
FUZZ_SECONDS = 60

# The unit tests of forge bench, in forge/: the one part of forge with tests.
BENCH_TESTS = "bench*_test.py"

# The CTest label of the cluster test, which the test presets leave out,
# and its executable, which builds umbra too (tests/umbra/).
CLUSTER_LABEL = "cluster"
CLUSTER_TEST_TARGET = "umbra_app_cluster_tests"

# The issuer of the OIDC tokens of GitHub Actions jobs, which cosign signs
# under.
OIDC_ISSUER = "https://token.actions.githubusercontent.com"


class Option(enum.Enum):
    """The command-line options that a command may take."""

    PRESET = enum.auto()
    AUDIT_PRESET = enum.auto()
    LABEL = enum.auto()
    VERBOSE = enum.auto()
    CHECK = enum.auto()
    REF = enum.auto()
    BRANCH = enum.auto()
    IMAGE = enum.auto()
    TAG = enum.auto()
    OUTPUT = enum.auto()
    PUSHED = enum.auto()
    TAGS = enum.auto()
    LAYER = enum.auto()
    LAYER_OPTION = enum.auto()
    ARCH = enum.auto()
    TOUCH = enum.auto()
    PATHS = enum.auto()
    PUBLISHED_REF = enum.auto()
    BUILDKIT_CACHE = enum.auto()
    PIN_TAG = enum.auto()
    PIN_BRANCH = enum.auto()
    BASE = enum.auto()
    PR_LABEL = enum.auto()
    BUNDLE = enum.auto()
    ASSETS_DIR = enum.auto()
    ASSET_FILES = enum.auto()
    ASSET_ARCH = enum.auto()
    RELEASE_IMAGE = enum.auto()
    FUZZ = enum.auto()
    SINCE = enum.auto()
    BENCH = enum.auto()
    BENCH_RUNS = enum.auto()


@dataclasses.dataclass(frozen=True)
class Options:
    """The options of a command.

    Attributes:
        preset: The preset that the command configures, builds and tests.
        label: A regular expression. When given, only the tests with a
            matching CTest label run, from the build tree; otherwise the test
            preset runs, which leaves out the tests that need a GPU.
        verbose: Whether the tools print as much as they can: the
            configure's messages down to TRACE, every command the build
            runs, and the full output of every test.
        check: Whether format only checks, failing when it would change a
            file.
        ref: An image: the deps image that the current inputs hash to, for
            pin and pin-devcontainer; the image looked up, for published; the
            manifest list to push, for manifest-list.
        branch: The release or hotfix branch, for release, None for that of
            the GitHub Actions run; the branch to pin, for pin-devcontainer.
        image: The release image, in docker or in its registry, for
            release-image and sbom; its repository, for release-index.
        tag: The release tag, for release-tag and github-release; None for
            that of the GitHub Actions run.
        output: The file that sbom writes.
        pushed: The pushed image by digest, IMAGE@DIGEST, for sign and
            tag-image.
        bundle: The file that sign writes the Sigstore bundle of the
            signature to, if any.
        assets_dir: The directory of the GitHub Release's assets and notes,
            that release-assets writes and release-index and github-release
            read.
        sbom: The SBOM of the image, for release-assets.
        provenance: The bundle of the image's build provenance attestation,
            for release-assets; None in a dry run.
        signature: The bundle of the image's signature, for release-assets;
            None in a dry run.
        tags: The image's references, comma-separated: those to create, for
            tag-image; those to verify, for verify-image.
        layer: The image layer, for layer-image and checkout-submodules.
        arch: The architecture whose platform image layer-image also
            writes, if any; for release-assets, that of the platform image
            the assets describe, None for the image index.
        touch: Whether checkout-submodules gives the files of each
            submodule its commit time.
        paths: The files or directories that no-gcc-runtime and no-libcuda
            check.
        cache_action: load or save, for buildkit-cache.
        builder: The buildx builder, for buildkit-cache.
        cache_id: The id of the cache mount, for buildkit-cache.
        cache_target: Where the Dockerfile mounts it, for buildkit-cache.
        from_dir: The directory that buildkit-cache loads, if any.
        from_package: The package whose image buildkit-cache loads, if any.
        to_dir: The directory that buildkit-cache saves to, if any.
        to_package: The package whose image buildkit-cache saves to, if
            any.
        pin_tag: The tag of the image, for pin-devcontainer.
        base: The base branch of the pull requests, for bump-submodules.
        pr_label: The label of the pull requests, for bump-submodules.
        fuzz_targets: The targets that fuzz runs.
        fuzz_seconds: How long fuzz runs each target, in seconds.
        since: The commit lint compares HEAD with, linting only what
            changed since; None to lint every file.
        bench_args: The options of bench and the runs of bench-compare,
            passed on to forge.bench and forge.bench_compare.
    """

    preset: Preset = Preset.DEBUG
    label: str | None = None
    verbose: bool = False
    check: bool = False
    ref: str = ""
    branch: str | None = None
    image: str = ""
    tag: str | None = None
    output: str = ""
    pushed: str = ""
    tags: str = ""
    layer: str = ""
    arch: str | None = None
    touch: bool = False
    paths: tuple[str, ...] = ()
    cache_action: str = ""
    builder: str = ""
    cache_id: str = ""
    cache_target: str = ""
    from_dir: str | None = None
    from_package: str | None = None
    to_dir: str | None = None
    to_package: str | None = None
    pin_tag: str = ""
    base: str = ""
    pr_label: str = ""
    bundle: str | None = None
    assets_dir: str = ""
    sbom: str = ""
    provenance: str | None = None
    signature: str | None = None
    fuzz_targets: tuple[str, ...] = FUZZ_TARGETS
    fuzz_seconds: int = FUZZ_SECONDS
    since: str | None = None
    bench_args: tuple[str, ...] = ()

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


Step = Program | Call


def execute(steps: Sequence[Step]) -> int:
    """Runs the steps in order, echoing each, until the first that fails.

    Args:
        steps: The steps of a command.

    Returns:
        The exit status of the step that failed, or 0 when every step passed.
    """
    for step in steps:
        print(f"+ {step}", file=sys.stderr, flush=True)
        status = step.run()
        if status:
            return status
    return 0


@dataclasses.dataclass(frozen=True)
class SanitizerRun:
    """A run of the selected tests under NVIDIA's compute-sanitizer.

    Attributes:
        tool: The compute-sanitizer tool and its options.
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
# AddressSanitizer keeps the shadow gap of the address space unmapped, where
# the CUDA driver maps device memory, so that cudaMalloc would fail with out
# of memory: protect_shadow_gap=0 lets the driver map it.
ASAN_GPU_ENV = {"ASAN_OPTIONS": "protect_shadow_gap=0"}
# memcheck: out-of-bounds and misaligned device accesses, device memory
# leaks; initcheck: reads of uninitialized device memory.
ASAN_GPU_RUNS = (
    SanitizerRun(("--tool", "memcheck", "--leak-check", "full"), ASAN_GPU_ENV),
    SanitizerRun(("--tool", "initcheck"), ASAN_GPU_ENV),
)
# racecheck: shared-memory races; synccheck: misused barriers.
TSAN_GPU_RUNS = (
    SanitizerRun(("--tool", "racecheck")),
    SanitizerRun(("--tool", "synccheck")),
)


def ctest_args(options: Options) -> list[str]:
    """Returns the ctest command line that runs the tests of a preset.

    Args:
        options: The preset, whose build tree is ``build/<preset>``, the
            label that selects the tests, and the verbosity.
    """
    if options.label is None:
        return ["ctest", "--preset", options.preset, *options.test_flags()]
    return [
        "ctest",
        "--test-dir",
        f"build/{options.preset}",
        "--output-on-failure",
        "-L",
        options.label,
        *options.test_flags(),
    ]


def build(options: Options) -> list[Step]:
    """Returns the steps that configure and build a preset."""
    return [
        Program(
            ["cmake", "--preset", options.preset, *options.configure_flags()]
        ),
        Program(
            [
                "cmake",
                "--build",
                "--preset",
                options.preset,
                *options.build_flags(),
            ]
        ),
    ]


def check(options: Options = Options()) -> list[Step]:
    """Returns the steps that build a preset and run its tests."""
    return [*build(options), Program(ctest_args(options))]


def sanitizer_check(
    options: Options, gpu_runs: Sequence[SanitizerRun]
) -> list[Step]:
    """Returns the steps that build a sanitizer preset and run its tests.

    With a label, the selected tests run under each of the compute-sanitizer
    runs instead, which check the kernels the tests launch.

    Args:
        options: The sanitizer preset, the label and the verbosity.
        gpu_runs: The compute-sanitizer runs of the labelled tests.
    """
    if options.label is None:
        return check(options)
    tests = ctest_args(options)
    return [
        *build(options),
        *(
            Program([*GPU_SANITIZER, *run.tool, *tests], run.env)
            for run in gpu_runs
        ),
    ]


def check_asan(options: Options) -> list[Step]:
    """Returns the steps of the ASan + UBSan build and tests."""
    return sanitizer_check(options.with_preset(Preset.ASAN), ASAN_GPU_RUNS)


def check_tsan(options: Options) -> list[Step]:
    """Returns the steps of the TSan + UBSan build and tests."""
    return sanitizer_check(options.with_preset(Preset.TSAN), TSAN_GPU_RUNS)


def check_rtsan(options: Options) -> list[Step]:
    """Returns the steps of the RTSan build and tests."""
    return check(options.with_preset(Preset.RTSAN))


def check_cluster(options: Options) -> list[Step]:
    """Returns the steps that build and run the cluster test.

    Only umbra and the test build. The test runs last, in a network
    namespace that forge.cluster_network makes, since forge itself stays
    in it.
    """
    return [
        Program(
            ["cmake", "--preset", options.preset, *options.configure_flags()]
        ),
        Program(
            [
                "cmake",
                "--build",
                "--preset",
                options.preset,
                "--target",
                CLUSTER_TEST_TARGET,
                *options.build_flags(),
            ]
        ),
        Call(
            "forge.cluster_network",
            [
                "ctest",
                "--test-dir",
                f"build/{options.preset}",
                "--output-on-failure",
                "-L",
                CLUSTER_LABEL,
                *options.test_flags(),
            ],
        ),
    ]


def lint(options: Options) -> list[Step]:
    """Returns the steps that check without changing any file.

    The validators shared with the git hooks (the file validators on every
    tracked file, the current branch name, the commit messages since
    develop), the formatting, then clang-tidy, the clang-query rules, pylint,
    actionlint and the Python embedded in the workflows: over every file, or
    with --since over the files changed since that commit and what they
    affect (see checks/lint.py).
    """
    since = [] if options.since is None else ["--since", options.since]
    return [
        Call("checks.conventions"),
        Call("checks.branch_name", ["--current"]),
        Call("checks.commit_message", ["--since", "develop"]),
        Call("checks.formatting", ["--check"]),
        Call("checks.lint", since),
    ]


def check_all(options: Options) -> list[Step]:
    """Returns the steps of lint, descriptions, check and the sanitizers."""
    return [
        *lint(options),
        *descriptions(options),
        *check(options),
        *check_asan(options),
        *check_tsan(options),
        *check_rtsan(options),
    ]


def coverage(options: Options) -> list[Step]:
    """Returns the steps of the coverage build, tests and report.

    The report is written to build/coverage/report.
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
    del options  # Unused: coverage-summary takes no options.
    return [Call("forge.coverage_summary")]


def fuzz(options: Options) -> list[Step]:
    """Returns the steps that build the fuzz targets and run each in turn.

    A target starts from its seed corpus and from what earlier runs kept in
    build/fuzz/corpus/<target>, where it keeps the inputs that reach new
    code; the input of a crash is written to build/fuzz/<target>-crash-*.
    """
    fuzz_preset = options.with_preset(Preset.FUZZ)
    steps: list[Step] = list(build(fuzz_preset))
    for target in options.fuzz_targets:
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


def format_sources(options: Options) -> list[Step]:
    """Returns the step that formats, or with --check checks, the sources."""
    return [Call("checks.formatting", ["--check"] if options.check else [])]


def relative(path: pathlib.Path) -> str:
    """Returns a path relative to the repository root, as a POSIX string."""
    return path.relative_to(git.REPO_ROOT).as_posix()


def clean(options: Options) -> list[Step]:
    """Returns the steps that remove what the builds built.

    Each configured build tree is cleaned, keeping its configuration; a tree
    that was never configured has nothing to clean. The benchmark results,
    build/bench/results, are no build tree and are kept.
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


def distclean(options: Options) -> list[Step]:
    """Returns the step that removes the build trees and their configuration."""
    del options  # Unused: distclean takes no options.
    return [Program(["rm", "-rf", relative(BUILD_DIR)])]


def audit(options: Options) -> list[Step]:
    """Returns the steps that check the build tree of a preset.

    The debug and release trees must have the GPU module, on the machines
    that build it. No ELF file of the tree may need a GCC runtime, or the
    CUDA driver unless it is a module loaded at run time.
    """
    tree = f"build/{options.preset}"
    gpu_module = [Call("forge.gpu_module", [tree])]
    has_gpu_module = (
        options.preset in GPU_PRESETS and platform.machine() in GPU_MACHINES
    )
    return [
        *(gpu_module if has_gpu_module else []),
        *(Call(module, [tree]) for module in ELF_CHECKS),
    ]


def pin(options: Options) -> list[Step]:
    """Returns the step that checks the devcontainer's deps image pin."""
    return [Call("forge.pin", ["--ref", options.ref])]


def pull_request(options: Options) -> list[Step]:
    """Returns the step that checks the pull request of the run."""
    del options  # Unused: pull-request takes no options.
    return [Call("forge.pull_request")]


def third_party(options: Options) -> list[Step]:
    """Returns the step that checks the third-party versions manifest."""
    del options  # Unused: third-party takes no options.
    return [Call("forge.third_party")]


def release(options: Options) -> list[Step]:
    """Returns the step that checks a release or hotfix branch."""
    branch = [] if options.branch is None else ["--branch", options.branch]
    return [Call("forge.release", branch)]


def changes(options: Options) -> list[Step]:
    """Returns the step that tells whether a pull request changes code."""
    del options  # Unused: changes takes no options.
    return [Call("forge.changes")]


def gate(options: Options) -> list[Step]:
    """Returns the step that checks the build and sanitizer jobs passed."""
    del options  # Unused: gate takes no options.
    return [Call("forge.gate")]


def image(options: Options) -> list[Step]:
    """Returns the step that resolves the pinned deps image."""
    del options  # Unused: image takes no options.
    return [Call("forge.image")]


def release_image(options: Options) -> list[Step]:
    """Returns the step that checks the release image and starts umbra."""
    return [Call("forge.release_image", [options.image])]


def release_tag(options: Options) -> list[Step]:
    """Returns the step that checks a release tag and names the image tags."""
    tag = [] if options.tag is None else ["--tag", options.tag]
    return [Call("forge.release_tag", tag)]


def sbom(options: Options) -> list[Step]:
    """Returns the step that writes the SPDX SBOM of the release image."""
    return [Call("forge.sbom", [options.image, "--output", options.output])]


def sign(options: Options) -> list[Step]:
    """Returns the step that signs a pushed image with cosign, keyless.

    cosign signs under the identity of the OIDC token of the GitHub Actions
    job, records the signature in Sigstore's transparency log and stores its
    Sigstore bundle next to the image; with --bundle, also in a file.
    """
    bundle = [] if options.bundle is None else ["--bundle", options.bundle]
    return [Program(["cosign", "sign", "--yes", *bundle, options.pushed])]


def tag_image(options: Options) -> list[Step]:
    """Returns the step that tags a pushed image in its registry.

    Each tag points to the pushed manifest or image index itself, so that
    the image signed and attested by digest is the one the tags name. From a
    single image manifest, imagetools would otherwise wrap it in a new,
    unsigned image index; --prefer-index=false copies the manifest as it is.
    An image index, as the release's, is copied as it is either way.
    """
    tags = [tag for tag in options.tags.split(",") if tag]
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
                options.pushed,
            ]
        )
    ]


def verify_image(options: Options) -> list[Step]:
    """Returns the steps that verify the signature of each tag of an image.

    Each tag is verified as users verify it, by tag, so that a tag naming
    anything but the signed manifest fails. The certificate must carry the
    identity of the GitHub Actions workflow run at its ref, and the issuer of
    GitHub Actions' OIDC tokens.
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
    tags = [tag for tag in options.tags.split(",") if tag]
    return [Program(["cosign", "verify", *flags, tag]) for tag in tags]


def release_assets(options: Options) -> list[Step]:
    """Returns the step that writes the GitHub Release's assets and notes."""
    files = ["--arch", options.arch] if options.arch else []
    for asset in release_assets_module.ASSETS:
        source = getattr(options, asset.option)
        if source:
            files += [f"--{asset.option}", source]
    return [Call("forge.release_assets", [options.assets_dir, *files])]


def release_index(options: Options) -> list[Step]:
    """Returns the step that pushes the release's image index by digest."""
    return [Call("forge.release_index", [options.image, options.assets_dir])]


def github_release(options: Options) -> list[Step]:
    """Returns the step that creates the GitHub Release of a release tag."""
    tag = [] if options.tag is None else ["--tag", options.tag]
    return [Call("forge.github_release", [options.assets_dir, *tag])]


def layer_image(options: Options) -> list[Step]:
    """Returns the step that computes the reference of a layer image."""
    arch = ["--arch", options.arch] if options.arch else []
    return [Call("forge.layer_image", [options.layer, *arch])]


def manifest_list(options: Options) -> list[Step]:
    """Returns the step that joins the platform images of a layer image."""
    return [Call("forge.manifest_list", [options.ref])]


def checkout_submodules(options: Options) -> list[Step]:
    """Returns the step that checks out the submodules of a layer image."""
    touch = ["--touch"] if options.touch else []
    return [
        Call("forge.checkout_submodules", ["--layer", options.layer, *touch])
    ]


def no_gcc_runtime(options: Options) -> list[Step]:
    """Returns the step that checks ELF files for a GCC runtime."""
    return [Call("forge.no_gcc_runtime", options.paths)]


def no_libcuda(options: Options) -> list[Step]:
    """Returns the step that checks ELF files for the CUDA driver."""
    return [Call("forge.no_libcuda", options.paths)]


def published(options: Options) -> list[Step]:
    """Returns the step that tells whether an image is published."""
    return [Call("forge.published", [options.ref])]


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
                options.cache_action,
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
    del options  # Unused: verify-toolchain takes no options.
    return [Call("forge.verify_toolchain")]


def pin_devcontainer(options: Options) -> list[Step]:
    """Returns the step that pins the deps image on a branch."""
    return [
        Call(
            "forge.pin_devcontainer",
            [
                "--ref",
                options.ref,
                "--tag",
                options.pin_tag,
                "--branch",
                options.branch or "",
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


def bench(options: Options) -> list[Step]:
    """Returns the steps that build the release preset and run its
    benchmarks, filing the results in build/bench/results."""
    return [
        *build(options.with_preset(Preset.RELEASE)),
        Call("forge.bench", options.bench_args),
    ]


def bench_compare(options: Options) -> list[Step]:
    """Returns the step that compares two benchmark runs."""
    return [Call("forge.bench_compare", options.bench_args)]


def bench_baseline(options: Options) -> list[Step]:
    """Returns the step that fetches the results of the last successful
    develop run."""
    del options  # Unused: bench-baseline takes no options.
    return [Call("forge.bench_baseline")]


def bench_test(options: Options) -> list[Step]:
    """Returns the step that runs the unit tests of forge bench."""
    del options  # Unused: bench-test takes no options.
    return [
        Program(
            [
                sys.executable,
                "-m",
                "unittest",
                "discover",
                "--start-directory",
                "forge",
                "--pattern",
                BENCH_TESTS,
                "--top-level-directory",
                ".",
            ]
        )
    ]


def descriptions(options: Options) -> list[Step]:
    """Returns the step that checks every C++ file opens with a description."""
    del options  # Unused: descriptions takes no options.
    return [Call("checks.file_description")]


def modules(options: Options) -> list[Step]:
    """Returns the step that checks that the target graph is acyclic."""
    del options  # Unused: modules takes no options.
    return [Call("forge.modules")]


@dataclasses.dataclass(frozen=True)
class Command:
    """A forge command.

    Attributes:
        name: The name given on the command line.
        summary: What the command does, for the list of commands.
        details: What its help adds to the summary, if anything.
        steps: Returns the steps of the command for its options.
        options: The command-line options it takes.
    """

    name: str
    summary: str
    steps: Callable[[Options], list[Step]]
    options: tuple[Option, ...] = ()
    details: str = ""


COMMANDS = (
    Command(
        "build",
        "Build a preset.",
        build,
        (Option.PRESET, Option.VERBOSE),
    ),
    Command(
        "check",
        "Build a preset and run its tests, except those that need a GPU.",
        check,
        (Option.PRESET, Option.LABEL, Option.VERBOSE),
    ),
    Command(
        "check-asan",
        "Build the ASan + UBSan preset and run its tests; with --label, also"
        " under compute-sanitizer memcheck and initcheck.",
        check_asan,
        (Option.LABEL, Option.VERBOSE),
        details=(
            "--label gpu runs only the tests that need a GPU, on a GPU host."
        ),
    ),
    Command(
        "check-tsan",
        "Build the TSan + UBSan integer checks preset and run its tests; with"
        " --label, also under compute-sanitizer racecheck and synccheck.",
        check_tsan,
        (Option.LABEL, Option.VERBOSE),
        details=(
            "Its UBSan checks are the integer, conversion and nullability ones."
            " --label gpu runs only the tests that need a GPU, on a GPU host."
        ),
    ),
    Command(
        "check-rtsan",
        "Build the RTSan preset and run its tests: the functions declared"
        " nonblocking neither allocate, lock nor block.",
        check_rtsan,
        (Option.VERBOSE,),
        details=(
            "A function declared [[clang::nonblocking]] that allocates, locks "
            "or blocks, itself or through what it calls, inside third-party "
            "libraries too, aborts its test."
        ),
    ),
    Command(
        "check-cluster",
        "Build umbra and run the cluster test: a coordinator and workers on a"
        " network of their own, where workers fail, leave and join.",
        check_cluster,
        (Option.PRESET, Option.VERBOSE),
        details=(
            "The test runs in a new network namespace with a veth pair for"
            " mDNS: as root it needs CAP_SYS_ADMIN and CAP_NET_ADMIN,"
            " otherwise unprivileged user namespaces."
        ),
    ),
    Command(
        "check-all",
        "Run lint, descriptions, check, check-asan, check-tsan and"
        " check-rtsan: everything before a pull request.",
        check_all,
        (Option.VERBOSE,),
        details=("Stops at the first that fails."),
    ),
    Command(
        "coverage",
        "Build the coverage preset, run its tests and write the report to"
        " build/coverage/report.",
        coverage,
        (Option.VERBOSE,),
        details=(
            "Clang source-based coverage of every umbra source file, those no "
            "test reaches at 0%; the tests and the bridges to the "
            "dependencies are left out, and the GPU module is reported apart. "
            "It informs and has no minimum: CI runs it on every push to "
            "develop."
        ),
    ),
    Command(
        "coverage-summary",
        "Write the coverage of each module, from the report of coverage, to"
        " the job's summary (CI).",
        coverage_summary,
        details=(
            "Outside GitHub Actions the table is printed. It never fails for"
            " a percentage."
        ),
    ),
    Command(
        "fuzz",
        "Build the fuzz targets of the network parsers and fuzz each one, or"
        " the one given, for a while.",
        fuzz,
        (Option.FUZZ, Option.VERBOSE),
        details=(
            "libFuzzer under ASan and UBSan, from each target's seed corpus"
            " (fuzz/corpus/) and the corpus that earlier runs kept in"
            " build/fuzz/corpus/; a crash stops the command and leaves its"
            " input in build/fuzz/."
        ),
    ),
    Command(
        "format",
        "Format the C++ and Python sources; with --check, fail when a file"
        " is not formatted instead.",
        format_sources,
        (Option.CHECK,),
        details=("C++ with clang-format, Python with pyink and isort."),
    ),
    Command(
        "lint",
        "Check without changing any file: validators, formatting, static"
        " analysis.",
        lint,
        (Option.SINCE,),
        details=(
            "Runs the validators shared with the git hooks (the file "
            "validators on every tracked file, the current branch name, the "
            "commit messages since develop), the formatting check, then "
            "clang-tidy, the clang-query rules, pylint, actionlint and the "
            "embedded Python checks. With --since BASE, the static analysis "
            "covers only the files changed since BASE and the translation "
            "units they affect, or every file when the change reaches them "
            "all (the build configuration, the image, the rules)."
        ),
    ),
    Command(
        "bench",
        "Build the release preset, run its benchmarks and file the results"
        " in build/bench/results.",
        bench,
        (Option.BENCH, Option.VERBOSE),
        details=(
            "Informative: a failing case or a crash fails the command, a slower"
            " number never does. The results file is named"
            " <date>-<commit>-<machine>.json, the machine a hash of the CPU,"
            " its cores, the GPUs and the architecture. A build type other"
            " than Release is refused, and a CPU frequency governor other than"
            " performance is warned about. The macro tier renders the scenes"
            " generated in build/bench/scenes, and the production scenes the"
            " environment variable UMBRA_BENCH_SCENES names (paths separated"
            " by ':', each a USD file or a directory of them), with"
            " umbra render --stats."
        ),
    ),
    Command(
        "bench-compare",
        "Compare two benchmark runs, each a results file or a commit, case"
        " by case: faster, slower or within noise.",
        bench_compare,
        (Option.BENCH_RUNS,),
        details=(
            "Cases are matched by name and machine. A case is within noise"
            " when the IQR bands of the two runs overlap or the medians differ"
            " by less than 2 %. A commit names the newest results file of it"
            " in build/bench/results, smoke runs left out. Exits 0 whatever"
            " the verdicts, 1 when a run cannot be read."
        ),
    ),
    Command(
        "bench-test",
        "Run the unit tests of forge bench: the machine key, the comparison,"
        " the folding of the macro runs and the generated scenes.",
        bench_test,
        details=(
            "The standard-library unittest tests of forge/bench*_test.py,"
            " the one part of forge with tests."
        ),
    ),
    Command(
        "bench-baseline",
        "Fetch the benchmark results of the last successful develop run, the"
        " base of the bench job's comparison (CI).",
        bench_baseline,
        details=(
            "Downloads the bench-results artifacts of the successful develop"
            " runs, newest first, into build/bench/baseline until one holds"
            " results of the machine and suite of the newest run in"
            " build/bench/results, else takes the newest; its path is the"
            " step output results, empty when no run kept any."
        ),
    ),
    Command(
        "clean",
        "Remove what the builds built, keeping their configuration and the"
        " benchmark results.",
        clean,
        (Option.VERBOSE,),
    ),
    Command(
        "distclean",
        "Remove the build trees, with their configuration, and the"
        " benchmark results.",
        distclean,
    ),
    Command(
        "audit",
        "Check a build tree: the GPU module (debug and release, on amd64), no"
        " GCC runtime and no CUDA driver.",
        audit,
        (Option.AUDIT_PRESET,),
        details=(
            "The debug and release trees have the GPU module, except on "
            "arm64, which does not build it; no ELF file needs a GCC runtime; "
            "none needs the CUDA driver unless it is a module loaded at run "
            "time."
        ),
    ),
    Command(
        "pin",
        "Check that the devcontainer pins the deps image of the current"
        " inputs.",
        pin,
        (Option.REF,),
    ),
    Command(
        "pull-request",
        "Check the branch name, title and commits of the run's pull request"
        " (CI).",
        pull_request,
    ),
    Command(
        "third-party",
        "Check the third-party versions manifest against the submodules, the"
        " license allow-list and the upstream tags.",
        third_party,
    ),
    Command(
        "release",
        "Check the version, changelog and tags of a release or hotfix"
        " branch.",
        release,
        (Option.BRANCH,),
    ),
    Command(
        "changes",
        "Tell whether the run's pull request changes more than documentation"
        " (CI).",
        changes,
    ),
    Command(
        "gate",
        "Pass when every build and sanitizer job the run needed passed or"
        " was skipped (CI).",
        gate,
    ),
    Command(
        "image",
        "Resolve the pinned deps image and check that it is published (CI).",
        image,
    ),
    Command(
        "descriptions",
        "Check that every C++ file in scope opens with a description block.",
        descriptions,
        details=(
            "The block continues the SPDX header's comment after a bare '//' "
            "line, in src/, include/, apps/, tests/ and benchmarks/. Only its "
            "presence is checked; review judges what it says."
        ),
    ),
    Command("modules", "Check that the target graph is acyclic.", modules),
    Command(
        "release-image",
        "Check the contract of the release image and start umbra in it"
        " (CI).",
        release_image,
        (Option.IMAGE,),
        details=(
            "The contract: user and group 65532, which own /work; its "
            "entrypoint, command and working directory; no shell, package "
            "manager or other program. umbra starts in it with no network."
        ),
    ),
    Command(
        "release-tag",
        "Check that the release tag is signed, vX.Y.Z and on main, and name"
        " the release image's tags (CI).",
        release_tag,
        (Option.TAG,),
        details=(
            "The tag must be annotated and signed, on main, with the CMake "
            "project version X.Y.Z; the image's tags are X.Y.Z, X.Y, X and "
            "latest."
        ),
    ),
    Command(
        "sbom",
        "Write the SPDX SBOM of the release image: its Ubuntu packages,"
        " umbra and the submodules in it.",
        sbom,
        (Option.IMAGE, Option.OUTPUT),
        details=(
            "SPDX 2.3: the Ubuntu packages come from Chisel's manifest, with"
            " their copyright files, and each submodule with its tag, commit"
            " and license."
        ),
    ),
    Command(
        "sign",
        "Sign a pushed image with cosign, keyless, under the identity of the"
        " GitHub Actions job (CI).",
        sign,
        (Option.PUSHED, Option.BUNDLE),
    ),
    Command(
        "tag-image",
        "Tag a pushed image in its registry with every given reference.",
        tag_image,
        (Option.PUSHED, Option.TAGS),
        details=("Each reference points to the image's manifest itself."),
    ),
    Command(
        "verify-image",
        "Verify the cosign signature of an image by each given reference,"
        " under the identity of the GitHub Actions workflow run (CI).",
        verify_image,
        (Option.TAGS,),
    ),
    Command(
        "release-assets",
        "Write the assets of a release's GitHub Release, named after the"
        " CMake project version, and its notes from CHANGELOG.md.",
        release_assets,
        (Option.ASSETS_DIR, Option.ASSET_ARCH, Option.ASSET_FILES),
        details=(
            "With --arch, those of a platform image: its build provenance"
            " (*-ARCH.intoto.jsonl), its signature bundle"
            " (*-ARCH.sigstore.json) and its SBOM (*-ARCH.spdx.json), or only"
            " the SBOM without --provenance and --signature, as in the dry run"
            " of a release pull request. Without --arch, the image index's"
            " build provenance and signature bundle. Each is checked to be of"
            " its kind."
        ),
    ),
    Command(
        "release-index",
        "Join the platform images of a release, as its assets' build"
        " provenances name them, into an image index pushed by digest (CI).",
        release_index,
        (Option.RELEASE_IMAGE, Option.ASSETS_DIR),
        details=(
            "The index must name linux/"
            + " and linux/".join(layer_image_module.ARCHES)
            + "; its digest and its platform images are written to the step"
            " outputs digest and platforms."
        ),
    ),
    Command(
        "github-release",
        "Create the GitHub Release of a release tag from the assets and"
        " notes that release-assets wrote (CI).",
        github_release,
        (Option.ASSETS_DIR, Option.TAG),
        details=(
            "Every asset must be there and the tag must have no release yet;"
            " gh authenticates with GH_TOKEN."
        ),
    ),
    Command(
        "layer-image",
        "Compute the content-addressed reference of a container image layer"
        " (CI).",
        layer_image,
        (Option.LAYER, Option.ARCH),
        details=(
            "The reference is ghcr.io/<owner>/umbra-<layer>:<tag>, the tag a "
            "hash of the layer's inputs at HEAD (and of its parent's "
            "reference); it is written to the step outputs, with --arch also "
            "the platform image <reference>-<arch>."
        ),
    ),
    Command(
        "manifest-list",
        "Join the platform images of a layer image into its manifest list,"
        " and check that it names every architecture (CI).",
        manifest_list,
        (Option.PUBLISHED_REF,),
        details=(
            "Pushes REF as the list of "
            + " and ".join(f"REF-{arch}" for arch in layer_image_module.ARCHES)
            + ", which must be published."
        ),
    ),
    Command(
        "published",
        "Tell whether an image is published in its registry (CI).",
        published,
        (Option.PUBLISHED_REF,),
        details=(
            "The answer is written to the step output exists and, when the "
            "image is published, the hex SHA-256 digest of its manifest to "
            "sha256."
        ),
    ),
    Command(
        "checkout-submodules",
        "Check out the submodules of a layer image; with --touch, give their"
        " files their commit time (CI).",
        checkout_submodules,
        (Option.LAYER_OPTION, Option.TOUCH),
        details=("--touch keeps a cached build tree newer than the sources."),
    ),
    Command(
        "buildkit-cache",
        "Load a directory or a package image into a BuildKit cache mount, or"
        " save the mount into one (CI).",
        buildkit_cache,
        (Option.BUILDKIT_CACHE,),
    ),
    Command(
        "no-gcc-runtime",
        "Check that no ELF file under some paths needs a GCC runtime.",
        no_gcc_runtime,
        (Option.PATHS,),
        details=(
            "Directly or through its dependencies; every dependency must also "
            "resolve."
        ),
    ),
    Command(
        "no-libcuda",
        "Check that no ELF file under some paths needs the CUDA driver,"
        " except the modules loaded at run time.",
        no_libcuda,
        (Option.PATHS,),
    ),
    Command(
        "verify-toolchain",
        "Verify the tools and runtimes of the toolchain image it runs in"
        " (CI).",
        verify_toolchain,
        details=(
            "Also checks that its test programs use only the LLVM runtimes."
        ),
    ),
    Command(
        "pin-devcontainer",
        "Pin the deps image in the devcontainer configuration of a branch,"
        " then dispatch CI on it (CI).",
        pin_devcontainer,
        (Option.REF, Option.PIN_TAG, Option.PIN_BRANCH),
    ),
    Command(
        "bump-submodules",
        "Open a pull request per submodule with a newer upstream release tag"
        " (CI).",
        bump_submodules,
        (Option.BASE, Option.PR_LABEL),
    ),
)
