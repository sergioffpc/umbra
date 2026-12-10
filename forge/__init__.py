# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The commands of development and CI: builds, tests, sanitizers and checks.

A layer over the CMake presets (CMakePresets.json) and the shared checks, run
as ``python3 -m forge <command>`` from the repository root: inside the
devcontainer, and in the steps of the ci, deps and submodules workflows.

``commands`` holds the table of the commands, one per domain with a flavor per
way to run it, and the steps of each, and runs them; ``cli`` parses the command
line and writes the help from the table, ``completion`` the shell completion
scripts, and ``__main__`` runs ``cli``. The pre-push hook builds and tests
through ``commands.check``. The modules that the CI checks call, each with a
``main(argv)``: ``pin`` (the devcontainer's image pin), ``pull_request`` (the
branch name, title and commits of a pull request), ``third_party`` (the
versions manifest and licenses), ``release`` (the version, changelog and tags
of a release branch), ``changes`` (which jobs a pull request needs), ``image``
(the pinned image), ``gpu_module`` (the GPU module of a build tree),
``no_gcc_runtime`` and ``no_libcuda`` (the libraries that ELF files need, read
by ``elf``) and ``modules`` (an acyclic target graph); ``lint_summary`` and
``test_summary`` write a failed lint's records and a failed run's JUnit
report to the job's summary. Those of the deps and
submodules workflows: ``no_sve`` (the SVE instructions of arm64 ELF files),
``layer_image`` (the reference of a layer image), ``published`` (whether an
image is published), ``checkout_submodules``, ``buildkit_cache`` (BuildKit
cache mounts), ``verify_toolchain`` (the toolchain image), ``pin_devcontainer``
(the pin commit), ``bump_submodules`` (the submodule bump pull requests) and
``check_downloads`` (the report of the pinned downloads behind upstream). Those
of the release workflow: ``release_tag`` (the release tag), ``release_image``
(the release image's contract), ``sbom`` (its SBOM), ``release_assets`` (the
GitHub Release's assets and notes) and ``github_release`` (the GitHub
Release). Those of the vulnerabilities workflow: ``vulnerability_ignores``
(the vulnerabilities its scans ignore) and ``release_sbom`` (the SBOM of the
latest release's image). ``github`` writes the annotations and step outputs of
GitHub Actions, reads the event and runs gh.

Only the Python 3 standard library is used, so that the commands that need
no toolchain also run directly on a CI runner. ``fuzz --oss-fuzz`` runs on
the Python of OSS-Fuzz's builder image, 3.11, so ``cli`` and the modules it
imports keep to Python 3.11.
"""
