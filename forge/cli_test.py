# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of forge's command line: what it derives from the options, the
usage errors, the help and the shell completion.

Usage: python3 -m unittest forge.cli_test
"""

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from forge import cli
from forge import commands
from forge import completion

# The commands that forge has, in the order of its listing.
COMMAND_NAMES = (
    "build",
    "check",
    "coverage",
    "fuzz",
    "format",
    "lint",
    "bench",
    "clean",
    "audit",
    "ci",
    "deps",
    "image",
    "completion",
    "release",
)


def args_of(steps: list[commands.Step]) -> list[list[str]]:
    """Returns each step as a list of words: a program's command line, or a
    call's module and arguments."""
    return [
        (
            list(step.args)
            if isinstance(step, commands.Program)
            else [step.module, *step.argv]
        )
        for step in steps
    ]


def run_main(*argv: str) -> tuple[int, str, str]:
    """Runs forge's command line without running any step.

    Returns:
        The exit status, the standard output and the standard error.
    """
    out = io.StringIO()
    err = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            status = cli.main(list(argv), execute=lambda steps: 0)
        except SystemExit as error:
            status = error.code
    return status, out.getvalue(), err.getvalue()


class DerivedBehaviourTest(unittest.TestCase):
    """What check and bench derive from their options."""

    def test_asan_with_a_label_runs_memcheck_and_initcheck(self) -> None:
        tests = [
            "ctest",
            "--test-dir",
            "build/asan",
            "--output-on-failure",
            "-L",
            "gpu",
        ]
        sanitizer = [
            "compute-sanitizer",
            "--error-exitcode",
            "1",
            "--target-processes",
            "all",
        ]
        steps = cli.steps(["check", "--preset", "asan", "--label", "gpu"])
        self.assertEqual(
            args_of(steps),
            [
                ["cmake", "--preset", "asan"],
                ["cmake", "--build", "--preset", "asan"],
                [
                    *sanitizer,
                    "--tool",
                    "memcheck",
                    "--leak-check",
                    "full",
                    *tests,
                ],
                [*sanitizer, "--tool", "initcheck", *tests],
            ],
        )
        self.assertEqual(steps[2].env, {"ASAN_OPTIONS": "protect_shadow_gap=0"})

    def test_tsan_with_a_label_runs_racecheck_and_synccheck(self) -> None:
        steps = args_of(
            cli.steps(["check", "--preset", "tsan", "--label", "gpu"])
        )
        self.assertEqual(
            steps[2][:7],
            [
                "compute-sanitizer",
                "--error-exitcode",
                "1",
                "--target-processes",
                "all",
                "--tool",
                "racecheck",
            ],
        )
        self.assertEqual(steps[3][5:7], ["--tool", "synccheck"])
        self.assertEqual(len(steps), 4)

    def test_a_sanitizer_preset_without_a_label_runs_its_test_preset(
        self,
    ) -> None:
        self.assertEqual(
            args_of(cli.steps(["check", "--preset", "asan"])),
            [
                ["cmake", "--preset", "asan"],
                ["cmake", "--build", "--preset", "asan"],
                ["ctest", "--preset", "asan"],
            ],
        )

    def test_another_preset_with_a_label_runs_the_labelled_tests(
        self,
    ) -> None:
        self.assertEqual(
            args_of(cli.steps(["check", "--label", "gpu"]))[2],
            [
                "ctest",
                "--test-dir",
                "build/debug",
                "--output-on-failure",
                "-L",
                "gpu",
            ],
        )

    def test_the_cluster_label_builds_one_target_in_a_namespace(
        self,
    ) -> None:
        self.assertEqual(
            args_of(
                cli.steps(
                    ["check", "--preset", "release", "--label", "cluster"]
                )
            ),
            [
                ["cmake", "--preset", "release"],
                [
                    "cmake",
                    "--build",
                    "--preset",
                    "release",
                    "--target",
                    "umbra_app_cluster_tests",
                ],
                [
                    "forge.cluster_network",
                    "ctest",
                    "--test-dir",
                    "build/release",
                    "--output-on-failure",
                    "-L",
                    "cluster",
                ],
            ],
        )

    def test_a_label_that_matches_cluster_runs_in_a_namespace(self) -> None:
        steps = args_of(cli.steps(["check", "--label", "^clust"]))
        self.assertEqual(
            steps[1],
            [
                "cmake",
                "--build",
                "--preset",
                "debug",
                "--target",
                "umbra_app_cluster_tests",
            ],
        )
        self.assertEqual(steps[2][0], "forge.cluster_network")

    def test_a_label_that_matches_cluster_and_gpu_builds_everything(
        self,
    ) -> None:
        steps = args_of(cli.steps(["check", "--label", "cluster|gpu"]))
        self.assertEqual(steps[1], ["cmake", "--build", "--preset", "debug"])
        self.assertEqual(
            steps[2],
            [
                "forge.cluster_network",
                "ctest",
                "--test-dir",
                "build/debug",
                "--output-on-failure",
                "-L",
                "cluster|gpu",
            ],
        )

    def test_all_runs_lint_descriptions_and_every_preset(self) -> None:
        steps = args_of(cli.steps(["check", "--all"]))
        self.assertEqual(
            steps[:6],
            [
                ["checks.conventions"],
                ["checks.branch_name", "--current"],
                ["checks.commit_message", "--since", "develop"],
                ["checks.formatting", "--check"],
                ["checks.lint"],
                ["checks.file_description"],
            ],
        )
        tests = [step for step in steps if step[0] == "ctest"]
        self.assertEqual(
            tests,
            [
                ["ctest", "--preset", preset]
                for preset in ("debug", "release", "asan", "tsan", "rtsan")
            ],
        )

    def test_all_passes_verbose_on(self) -> None:
        steps = args_of(cli.steps(["check", "--all", "-v"]))
        self.assertIn(["ctest", "--preset", "rtsan", "--extra-verbose"], steps)

    def test_forge_runs_the_unit_tests_and_builds_nothing(self) -> None:
        self.assertIn(
            [
                sys.executable,
                "-m",
                "unittest",
                "discover",
                "--start-directory",
                "forge",
                "--pattern",
                "*_test.py",
                "--top-level-directory",
                ".",
            ],
            args_of(cli.steps(["check", "--forge"])),
        )
        self.assertNotIn(
            "cmake",
            [step[0] for step in args_of(cli.steps(["check", "--forge"]))],
        )

    def test_compare_builds_and_runs_nothing(self) -> None:
        self.assertEqual(
            args_of(
                cli.steps(
                    ["bench", "--compare", "HEAD~1", "HEAD", "--markdown", "x"]
                )
            ),
            [["forge.bench_compare", "HEAD~1", "HEAD", "--markdown", "x"]],
        )

    def test_bench_builds_release_then_runs_the_suite(self) -> None:
        self.assertEqual(
            args_of(cli.steps(["bench", "--suite", "smoke"])),
            [
                ["cmake", "--preset", "release"],
                ["cmake", "--build", "--preset", "release"],
                ["forge.bench", "--suite", "smoke"],
            ],
        )


class FlavorTest(unittest.TestCase):
    """The flavors that replaced sibling commands call the same steps."""

    def test_each_flavor(self) -> None:
        cases = {
            ("coverage", "--summary"): [["forge.coverage_summary"]],
            ("lint", "--only", "descriptions"): [["checks.file_description"]],
            ("lint", "--only", "modules"): [["forge.modules"]],
            ("lint", "--since", "HEAD^1"): [
                ["checks.conventions"],
                ["checks.branch_name", "--current"],
                ["checks.commit_message", "--since", "develop"],
                ["checks.formatting", "--check"],
                ["checks.lint", "--since", "HEAD^1"],
            ],
            ("format", "--check"): [["checks.formatting", "--check"]],
            ("clean", "--all"): [["rm", "-rf", "build"]],
            ("audit", "--no-gcc-runtime", "/a", "/b"): [
                ["forge.no_gcc_runtime", "/a", "/b"]
            ],
            ("audit", "--no-libcuda", "/a"): [["forge.no_libcuda", "/a"]],
            ("ci", "--pull-request"): [["forge.pull_request"]],
            ("ci", "--changes"): [["forge.changes"]],
            ("ci", "--gate"): [["forge.gate"]],
            ("deps", "--third-party"): [["forge.third_party"]],
            ("deps", "--pin", "img:1"): [["forge.pin", "--ref", "img:1"]],
            (
                "deps",
                "--pin-devcontainer",
                "img:1",
                "--tag",
                "1",
                "--branch",
                "b",
            ): [
                [
                    "forge.pin_devcontainer",
                    "--ref",
                    "img:1",
                    "--tag",
                    "1",
                    "--branch",
                    "b",
                ]
            ],
            (
                "deps",
                "--bump-submodules",
                "--base",
                "develop",
                "--label",
                "l",
            ): [["forge.bump_submodules", "--base", "develop", "--label", "l"]],
            ("deps", "--checkout-submodules", "deps", "--touch"): [
                ["forge.checkout_submodules", "--layer", "deps", "--touch"]
            ],
            ("image", "--resolve"): [["forge.image"]],
            ("image", "--layer", "deps", "--arch", "arm64"): [
                ["forge.layer_image", "deps", "--arch", "arm64"]
            ],
            ("image", "--manifest-list", "r"): [["forge.manifest_list", "r"]],
            ("image", "--published", "r"): [["forge.published", "r"]],
            (
                "image",
                "--buildkit-cache",
                "load",
                "--builder",
                "b",
                "--id",
                "i",
                "--target",
                "/t",
                "--from-dir",
                "d",
            ): [
                [
                    "forge.buildkit_cache",
                    "load",
                    "--builder",
                    "b",
                    "--id",
                    "i",
                    "--target",
                    "/t",
                    "--from-dir",
                    "d",
                ]
            ],
            ("image", "--verify-toolchain"): [["forge.verify_toolchain"]],
            ("image", "--tag", "i@d", "i:1,i:2"): [
                [
                    "docker",
                    "buildx",
                    "imagetools",
                    "create",
                    "--prefer-index=false",
                    "--tag",
                    "i:1",
                    "--tag",
                    "i:2",
                    "i@d",
                ]
            ],
            ("image", "--sign", "i@d", "--bundle", "f"): [
                ["cosign", "sign", "--yes", "--bundle", "f", "i@d"]
            ],
            ("image", "--sbom", "i", "--output", "f"): [
                ["forge.sbom", "i", "--output", "f"]
            ],
            ("release", "--branch"): [["forge.release"]],
            ("release", "--branch", "release/1.0.0"): [
                ["forge.release", "--branch", "release/1.0.0"]
            ],
            ("release", "--tag"): [["forge.release_tag"]],
            ("release", "--tag", "v1.0.0"): [
                ["forge.release_tag", "--tag", "v1.0.0"]
            ],
            ("release", "--image", "i"): [["forge.release_image", "i"]],
            ("release", "--assets", "d", "--arch", "amd64", "--sbom", "s"): [
                ["forge.release_assets", "d", "--arch", "amd64", "--sbom", "s"]
            ],
            ("release", "--index", "i", "d"): [
                ["forge.release_index", "i", "d"]
            ],
            ("release", "--github", "d"): [["forge.github_release", "d"]],
            ("bench", "--baseline"): [["forge.bench_baseline"]],
            ("completion", "bash"): [["forge.completion", "bash"]],
            ("fuzz", "mdns_records_fuzzer", "--seconds", "5"): [
                ["cmake", "--preset", "fuzz"],
                ["cmake", "--build", "--preset", "fuzz"],
                [
                    "build/fuzz/fuzz/mdns_records_fuzzer",
                    "-max_total_time=5",
                    "-create_missing_dirs=1",
                    "-artifact_prefix=build/fuzz/mdns_records_fuzzer-",
                    "build/fuzz/corpus/mdns_records_fuzzer",
                    "fuzz/corpus/mdns_records_fuzzer",
                ],
            ],
        }
        for argv, expected in cases.items():
            with self.subTest(argv=argv):
                self.assertEqual(args_of(cli.steps(list(argv))), expected)


# The environment that ClusterFuzzLite's compile gives fuzz --oss-fuzz.
OSS_FUZZ_ENV = {
    "CXX": "clang++",
    "CXXFLAGS": "-fsanitize=address",
    "LIB_FUZZING_ENGINE": "-fsanitize=fuzzer",
    "SRC": "/src",
    "WORK": "/work",
    "OUT": "/out",
}


class OssFuzzTest(unittest.TestCase):
    """fuzz --oss-fuzz, the build of the fuzz targets for ClusterFuzzLite."""

    def test_builds_the_dependencies_then_the_targets_into_out(self) -> None:
        jobs = str(len(os.sched_getaffinity(0)))
        with mock.patch.dict(os.environ, OSS_FUZZ_ENV, clear=True):
            steps = args_of(cli.steps(["fuzz", "--oss-fuzz"]))
        install = "-DCMAKE_INSTALL_PREFIX=/work/prefix"
        targets = (
            "mdns_records_fuzzer",
            "cluster_connection_fuzzer",
            "remote_change_set_fuzzer",
        )
        self.assertEqual(
            steps,
            [
                [
                    "cmake",
                    "-S",
                    "/src/deps/Imath",
                    "-B",
                    "/work/Imath",
                    "-DCMAKE_BUILD_TYPE=Release",
                    install,
                    "-DBUILD_SHARED_LIBS=OFF",
                    "-DBUILD_TESTING=OFF",
                    "-DIMATH_INSTALL_PKG_CONFIG=OFF",
                ],
                ["cmake", "--build", "/work/Imath", "--parallel", jobs],
                ["cmake", "--install", "/work/Imath"],
                [
                    "cmake",
                    "-S",
                    "/src/deps/mdns",
                    "-B",
                    "/work/mdns",
                    "-DCMAKE_BUILD_TYPE=Release",
                    install,
                    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
                    "-DMDNS_BUILD_EXAMPLE=OFF",
                ],
                ["cmake", "--build", "/work/mdns", "--parallel", jobs],
                ["cmake", "--install", "/work/mdns"],
                [
                    "cmake",
                    "-S",
                    "/src/umbra",
                    "-B",
                    "/work/umbra",
                    "-DCMAKE_BUILD_TYPE=Debug",
                    "-DCMAKE_PREFIX_PATH=/work/prefix",
                    "-DUMBRA_FUZZ=ON",
                    "-DUMBRA_FUZZ_ENGINE=-fsanitize=fuzzer",
                ],
                [
                    "cmake",
                    "--build",
                    "/work/umbra",
                    "--parallel",
                    jobs,
                    "--target",
                    *targets,
                ],
                *(
                    step
                    for target in targets
                    for step in (
                        ["cp", f"/work/umbra/fuzz/{target}", f"/out/{target}"],
                        [
                            "zip",
                            "-q",
                            "-j",
                            "-r",
                            f"/out/{target}_seed_corpus.zip",
                            f"/src/umbra/fuzz/corpus/{target}",
                        ],
                    )
                ),
            ],
        )

    def test_a_missing_variable_fails_naming_it(self) -> None:
        for name in OSS_FUZZ_ENV:
            with self.subTest(name=name):
                env = {k: v for k, v in OSS_FUZZ_ENV.items() if k != name}
                with mock.patch.dict(os.environ, env, clear=True):
                    status, out, err = run_main("fuzz", "--oss-fuzz")
                self.assertEqual(status, 1)
                self.assertEqual(out, "")
                self.assertIn(f"error: {name} is not set", err)

    def test_a_target_or_seconds_is_a_usage_error(self) -> None:
        cases = (
            (["mdns_records_fuzzer"], "TARGET"),
            (["--seconds", "5"], "--seconds"),
            (["-v"], "--verbose"),
        )
        for argv, name in cases:
            with self.subTest(argv=argv):
                status, _, err = run_main("fuzz", "--oss-fuzz", *argv)
                self.assertEqual(status, 2, err)
                self.assertIn("usage:", err)
                self.assertIn("--oss-fuzz", err)
                self.assertIn(name, err)


class UsageErrorTest(unittest.TestCase):
    """Invalid combinations exit 2, naming the conflicting options."""

    def assert_usage_error(self, argv: list[str], *names: str) -> None:
        """Asserts the command line exits 2 with every name in its error."""
        status, _, err = run_main(*argv)
        self.assertEqual(status, 2, err)
        self.assertIn("usage:", err)
        for name in names:
            self.assertIn(name, err)

    def test_conflicts(self) -> None:
        cases = (
            (["check", "--all", "--preset", "asan"], "--all", "--preset"),
            (["check", "--all", "--label", "gpu"], "--all", "--label"),
            (
                ["bench", "--compare", "a", "b", "--suite", "full"],
                "--compare",
                "--suite",
            ),
            (
                ["bench", "--compare", "a", "b", "--baseline"],
                "--compare",
                "--baseline",
            ),
            (["bench", "--test"], "--test"),
            (["check", "--forge", "--preset", "asan"], "--forge", "--preset"),
            (["check", "--forge", "--label", "gpu"], "--forge", "--label"),
            (["check", "--forge", "--all"], "--forge", "--all"),
            (["completion", "zsh"], "zsh"),
            (["bench", "--markdown", "f"], "--markdown", "--compare"),
            (["coverage", "--summary", "-v"], "--summary", "--verbose"),
            (
                ["lint", "--only", "modules", "--since", "x"],
                "--only",
                "--since",
            ),
            (["clean", "--all", "-v"], "--all", "--verbose"),
            (
                ["audit", "--no-libcuda", "p", "--preset", "asan"],
                "--no-libcuda",
                "--preset",
            ),
            (["ci", "--gate", "--changes"], "--gate", "--changes"),
            (["image", "--sign", "i", "--output", "f"], "--sign", "--output"),
            (
                ["release", "--github", "d", "--arch", "amd64"],
                "--github",
                "--arch",
            ),
        )
        for argv, *names in cases:
            with self.subTest(argv=argv):
                self.assert_usage_error(argv, *names)

    def test_a_command_without_its_flavor(self) -> None:
        self.assert_usage_error(["ci"], "--pull-request", "--gate")

    def test_a_flavor_without_a_required_option(self) -> None:
        self.assert_usage_error(["image", "--sbom", "i"], "--sbom", "--output")
        self.assert_usage_error(
            [
                "image",
                "--buildkit-cache",
                "load",
                "--builder",
                "b",
                "--id",
                "i",
                "--target",
                "t",
            ],
            "--from-dir",
            "--to-package",
        )

    def test_an_invalid_preset(self) -> None:
        self.assert_usage_error(["build", "--preset", "asan"], "--preset")

    def test_an_old_command_is_gone(self) -> None:
        for name in ("check-asan", "bench-compare", "distclean", "gate"):
            with self.subTest(name=name):
                self.assert_usage_error([name], name)


class HelpTest(unittest.TestCase):
    """The listing of the commands and the help of each."""

    def test_exactly_the_commands(self) -> None:
        self.assertEqual(
            tuple(command.name for command in commands.COMMANDS),
            COMMAND_NAMES,
        )

    def test_the_listing_three_ways(self) -> None:
        listings = [run_main(), run_main("--help"), run_main("help")]
        for status, out, _ in listings:
            self.assertEqual(status, 0)
            self.assertEqual(out, listings[0][1])
        listing = listings[0][1]
        for command in commands.COMMANDS:
            self.assertIn(f"  {command.name} ", listing)
            self.assertIn(command.summary, " ".join(listing.split()))
            for flavor in command.flavors:
                if flavor.flag is not None:
                    self.assertIn(flavor.flag.flags[-1], listing)
        self.assertIn("--compare BASE NEW", listing)
        self.assertIn("--gate (CI)", listing)

    def test_a_command_two_ways(self) -> None:
        for command in commands.COMMANDS:
            with self.subTest(command=command.name):
                status, by_help, _ = run_main("help", command.name)
                self.assertEqual(status, 0)
                status, by_option, _ = run_main(command.name, "--help")
                self.assertEqual(status, 0)
                self.assertEqual(by_help, by_option)
                self.assertTrue(by_help.startswith("usage: python3 -m forge"))
                examples = by_help.count("example: python3 -m forge ")
                self.assertEqual(examples, len(command.flavors))

    def test_a_command_says_what_it_derives(self) -> None:
        _, out, _ = run_main("help", "check")
        text = " ".join(out.split())
        self.assertIn("compute-sanitizer", text)
        self.assertIn("network namespace", text)
        self.assertIn("--label REGEX", text)
        _, out, _ = run_main("help", "bench")
        self.assertIn("builds and runs nothing", " ".join(out.split()))

    def test_ci_flavors_are_marked(self) -> None:
        _, out, _ = run_main("help", "image")
        self.assertIn("--resolve (CI)", out)

    def test_help_of_an_unknown_command(self) -> None:
        status, _, err = run_main("help", "check-all")
        self.assertEqual(status, 2)
        self.assertIn("check-all", err)


def flags_of(command: commands.Command) -> set[str]:
    """Returns every flag a command takes."""
    return {
        flag
        for flavor in command.flavors
        for arg in (flavor.flag, *flavor.args)
        if arg is not None
        for flag in arg.flags
    }


class CompletionTest(unittest.TestCase):
    """The bash completion script."""

    def test_every_command_flavor_and_option_appears(self) -> None:
        for shell in completion.SHELLS:
            script = completion.script(shell)
            for command in commands.COMMANDS:
                with self.subTest(shell=shell, command=command.name):
                    self.assertIn(command.name, script)
                    for flag in flags_of(command):
                        self.assertIn(flag, script)

    def test_bash_accepts_the_script(self) -> None:
        with tempfile.NamedTemporaryFile("w", suffix=".bash") as file:
            file.write(completion.script("bash"))
            file.flush()
            result = subprocess.run(
                ["bash", "-n", file.name],
                capture_output=True,
                text=True,
                check=False,
            )
        self.assertEqual(result.returncode, 0, result.stderr)

    def complete(self, *words: str) -> list[str]:
        """Returns what bash completes for the last of the words."""
        line = " ".join(f"'{word}'" for word in words)
        driver = (
            f"COMP_WORDS=({line}); COMP_CWORD={len(words) - 1};"
            " _forge_complete; printf '%s\\n' \"${COMPREPLY[@]}\""
        )
        with tempfile.NamedTemporaryFile("w", suffix=".bash") as file:
            file.write(completion.script("bash"))
            file.flush()
            result = subprocess.run(
                [
                    "bash",
                    "--norc",
                    "--noprofile",
                    "-c",
                    f"source {file.name}; {driver}",
                ],
                capture_output=True,
                text=True,
                check=True,
            )
        return sorted(result.stdout.split())

    def test_bash_completes_a_command(self) -> None:
        self.assertEqual(
            self.complete("forge", "c"),
            ["check", "ci", "clean", "completion", "coverage"],
        )
        self.assertEqual(
            self.complete("python3", "-m", "forge", "bu"), ["build"]
        )

    def test_bash_completes_a_flavor(self) -> None:
        self.assertEqual(self.complete("forge", "bench", "--c"), ["--compare"])

    def test_bash_completes_a_free_value_as_a_file(self) -> None:
        self.assertEqual(self.complete("forge", "fuzz", "--seconds", ""), [])

    def test_bash_completes_an_option_value(self) -> None:
        self.assertEqual(
            self.complete("forge", "check", "--preset", "a"), ["asan"]
        )
        self.assertEqual(
            self.complete("forge", "check", "--label", ""),
            ["cluster", "gpu"],
        )
        self.assertEqual(
            self.complete("python3", "-m", "forge", "completion", ""),
            ["bash"],
        )


if __name__ == "__main__":
    unittest.main()
