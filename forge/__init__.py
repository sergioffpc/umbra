# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The commands of development and CI: builds, tests, sanitizers and checks.

To build umbra, test it or check it takes many tools, each with its own
options. A developer should not have to remember them, and CI should not run
others than the developer does. So both call one program, forge, which knows
the tools and their options. It runs as ``python3 -m forge <command>`` from
the repository root, in the devcontainer and in the steps of the workflows.

forge builds and tests through the CMake presets (CMakePresets.json), and
checks through the package ``checks``.

The command line:

- ``commands`` holds the table of the commands and the steps of each, and
  runs them. Each command covers one domain, with a flavor for each way to
  run it.
- ``cli`` parses the command line and writes the help from the table.
- ``completion`` writes the shell completion scripts.
- ``__main__`` runs ``cli``.

The pre-push hook builds and tests through ``commands.check``.

Each other module does the work of a step, and most have a ``main(argv)``
that the step calls. They are, by the forge command that runs them:

``check``:

- ``test_selection``: the tests that a narrowed check runs;
- ``test_summary``: a failed run's JUnit report, in the job's summary;
- ``penumbra``: penumbra's tests. ``release`` also builds its wheel with it.

``lint``:

- ``modules``: an acyclic target graph that keeps the layers, and the
  includes of each module;
- ``lint_summary``: a failed lint's records, in the job's summary.

``coverage`` and ``fuzz``:

- ``coverage_summary``: the coverage of each module, in the job's summary;
- ``fuzz_code_change``: the targets that ClusterFuzzLite built, fuzzed from
  the corpus that its batch runs keep. The fuzz workflow runs it.

``bench``:

- ``bench``: the benchmarks, run and their results filed. ``bench_macro``,
  ``bench_scenes``, ``bench_cluster`` and ``cluster_network`` serve it;
- ``bench_compare``: two runs, compared;
- ``bench_baseline``: the results of the last successful nightly run.

``audit``:

- ``gpu_module``: the GPU module of a build tree;
- ``no_gcc_runtime`` and ``no_libcuda``: the libraries that ELF files need.
  An ELF file is a program or a library of Linux;
- ``no_sve``: the SVE instructions of arm64 ELF files;
- ``elf``: what those three share;
- ``repeatable``: two installed trees of the release build, bit for bit.

``ci``:

- ``pull_request``: the branch name, commits, title and description of a
  pull request;
- ``changes``: the checks that a change needs, by its components;
- ``gate``: whether the jobs that a run needs passed;
- ``nightly``: whether the nightly run starts, and the issue of a failed one;
- ``ci_caches``: the compiler caches that CI keeps;
- ``dispatch``: the ci and pull-request workflows, dispatched on a branch.
  ``pin_devcontainer`` uses it too.

``deps``:

- ``third_party``: the versions manifest and the licenses;
- ``pin``: the devcontainer's image pin;
- ``pin_devcontainer``: the pin commit;
- ``checkout_submodules``: the submodules of a layer image;
- ``bump_submodules``: the pull requests that bump the submodules;
- ``check_downloads``: the report of the pinned downloads behind upstream;
- ``vulnerability_ignores``: the vulnerabilities that the scans ignore;
- ``release_sbom``: the SBOM of the latest release's image, for a scan.

``image``:

- ``image``: the pinned image;
- ``layer_image``: the reference of a layer image;
- ``manifest_list``: the platform images of a layer image, joined;
- ``published``: whether an image is published;
- ``buildkit_cache``: the BuildKit cache mounts;
- ``verify_toolchain``: the toolchain image;
- ``sbom``: the release image's SBOM, the list of what it contains.

``release``:

- ``release``: the version, changelog and tags of a release branch;
- ``release_tag``: the release tag;
- ``release_image`` and ``release_penumbra``: the contracts of the release
  image and of the penumbra image;
- ``penumbra_sbom``: the penumbra image's SBOM;
- ``release_index``: the release's image index;
- ``release_assets``: the GitHub Release's assets and notes;
- ``github_release``: the GitHub Release.

``github`` writes the annotations and step outputs of GitHub Actions. It
also reads the event and runs gh, GitHub's command line.

forge uses only the Python 3 standard library. The commands that need no
toolchain then also run directly on a CI runner. ``fuzz --oss-fuzz`` runs on
the Python of OSS-Fuzz's builder image, 3.11. So ``cli`` and the modules it
imports keep to Python 3.11.
"""
