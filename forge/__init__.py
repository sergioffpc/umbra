# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The commands of development and CI: builds, tests, sanitizers and checks.

forge is a layer over the CMake presets (CMakePresets.json) and the shared
checks. It runs as ``python3 -m forge <command>`` from the repository root.
It runs inside the devcontainer, and in the steps of the workflows.

The command line:

- ``commands`` holds the table of the commands and the steps of each, and
  runs them. Each command covers one domain, with a flavor for each way to
  run it.
- ``cli`` parses the command line and writes the help from the table.
- ``completion`` writes the shell completion scripts.
- ``__main__`` runs ``cli``.

The pre-push hook builds and tests through ``commands.check``.

Each module that CI calls has a ``main(argv)``. The checks of CI call
these:

- ``pin``: the devcontainer's image pin;
- ``pull_request``: the branch name, commits, title and description of a
  pull request;
- ``third_party``: the versions manifest and the licenses;
- ``release``: the version, changelog and tags of a release branch;
- ``changes``: the checks that a change needs, by its components;
- ``image``: the pinned image;
- ``gpu_module``: the GPU module of a build tree;
- ``no_gcc_runtime`` and ``no_libcuda``: the libraries that ELF files need,
  read by ``elf``;
- ``modules``: an acyclic target graph that keeps the layers, and the
  includes of each module;
- ``lint_summary``: a failed lint's records, in the job's summary;
- ``test_summary``: a failed run's JUnit report, in the job's summary.

The deps and submodules workflows call these:

- ``no_sve``: the SVE instructions of arm64 ELF files;
- ``layer_image``: the reference of a layer image;
- ``published``: whether an image is published;
- ``checkout_submodules``;
- ``buildkit_cache``: the BuildKit cache mounts;
- ``verify_toolchain``: the toolchain image;
- ``pin_devcontainer``: the pin commit;
- ``dispatch``: the ci and pull-request workflows, dispatched on a branch.
  The pull-request workflow calls it too;
- ``bump_submodules``: the pull requests that bump the submodules;
- ``check_downloads``: the report of the pinned downloads behind upstream.

The release workflow calls these:

- ``release_tag``: the release tag;
- ``release_image``: the release image's contract;
- ``sbom``: the release image's SBOM;
- ``release_assets``: the GitHub Release's assets and notes;
- ``github_release``: the GitHub Release.

The vulnerabilities workflow calls these:

- ``vulnerability_ignores``: the vulnerabilities that its scans ignore;
- ``release_sbom``: the SBOM of the latest release's image.

The fuzz workflow calls ``fuzz_code_change``: the targets that
ClusterFuzzLite built, fuzzed from the corpus that its batch runs keep.

The maintainer runs this one by hand, before a release:

- ``repeatable``: two installed trees of the release build, bit for bit.

``github`` writes the annotations and step outputs of GitHub Actions. It
also reads the event and runs gh.

forge uses only the Python 3 standard library. The commands that need no
toolchain then also run directly on a CI runner. ``fuzz --oss-fuzz`` runs on
the Python of OSS-Fuzz's builder image, 3.11. So ``cli`` and the modules it
imports keep to Python 3.11.
"""
