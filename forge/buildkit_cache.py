# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Moves a BuildKit cache mount in and out of a builder.

The problem. The layer images (forge/layer_image.py) take long to build.
docker builds an image with BuildKit, inside a container of its own, the
builder. A step of a Dockerfile can work in a cache mount
(``RUN --mount=type=cache``), a directory that outlives the build. When a
build stops halfway, the next one finds there what the first one compiled.
But BuildKit keeps the cache mount in its builder only, and each job of CI
has a new machine and a new builder.

The solution. This command copies the cache mount out of the builder after a
build, and into the new builder before the next one:

  job 1:  builder's cache mount ──save──▶ directory or image
                                                 │
  job 2:  builder's cache mount ◀──load──────────┘

- ``save`` copies the cache mount into a directory, or into an image that it
  pushes to the registry.
- ``load`` copies a directory, or the files of an image, into the cache
  mount.

The toolchain's build tree goes by a directory, which GitHub's cache for
actions keeps between jobs. load removes the directory once it is copied.
The deps image's compiler cache goes by an image.

Nothing outside a build can reach a cache mount. So each action runs a small
build of its own, ``docker buildx build``, whose Dockerfile does the copy.
The command writes that Dockerfile to the build's standard input.

A package names the image ``ghcr.io/<owner>/<package>:latest``. Every branch
reads and writes it. Loading from a package that is not published loads
nothing, and the build starts cold, with an empty cache. A pushed image has
one manifest, without provenance or SBOM manifests, and carries the source
label of the repository. The module needs docker with buildx, logged in to
the registry for a package.

Usage: python3 -m forge image --buildkit-cache {load,save} --builder NAME
       --id ID --target DIR (--from-dir DIR | --from-package NAME |
       --to-dir DIR | --to-package NAME)
"""

import argparse
from collections.abc import Sequence
import re
import shutil
import subprocess
import sys
import tempfile

from checks import git
from forge import github
from forge import published

# The Dockerfile whose base stage names the image that copies the files in
# and out of the cache mount. That image is the toolchain's Ubuntu image,
# pinned there by digest.
TOOLCHAIN_DOCKERFILE = "docker/toolchain.Dockerfile"
BASE_STAGE = re.compile(
    r"^FROM[ \t]+(?P<image>\S+)[ \t]+AS[ \t]+base$", re.MULTILINE
)
# The tag of a package image.
PACKAGE_TAG = "latest"


def base_image() -> str:
    """Returns the image of the base stage of the toolchain's Dockerfile.

    Raises:
        StepError: The Dockerfile has no base stage.
    """
    text = (git.REPO_ROOT / TOOLCHAIN_DOCKERFILE).read_text(encoding="utf-8")
    match = BASE_STAGE.search(text)
    if match is None:
        raise github.StepError(f"no base stage in {TOOLCHAIN_DOCKERFILE}")
    return match["image"]


def package_ref(package: str) -> str:
    """Returns the image of a cache package."""
    return f"{github.package_image(package)}:{PACKAGE_TAG}"


def cache_mount(cache_id: str, target: str) -> str:
    """Returns the mount option of the cache mount.

    With sharing=locked, a build that uses the mount waits for another one
    that does.
    """
    return f"--mount=type=cache,id={cache_id},target={target},sharing=locked"


# Every stage runs its RUN instructions with bash, which stops at the first
# command that fails (errexit), at a variable that is not set (nounset), and
# at a failure anywhere in a pipeline (pipefail).
SHELL = (
    'SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail",'
    ' "-c"]\n'
)


def load_dockerfile(cache_id: str, target: str, source: str) -> str:
    """Returns the Dockerfile that copies a bind mount into the cache mount.

    Args:
        cache_id: The id of the cache mount.
        target: Where the Dockerfile mounts it.
        source: The options of the bind mount, after ``type=bind``.
    """
    return (
        f"FROM {base_image()}\n"
        f"{SHELL}"
        f"RUN {cache_mount(cache_id, target)} \\\n"
        f"  --mount=type=bind{source},target=/restore \\\n"
        f"  cp -a /restore/. {target}/\n"
    )


def save_dockerfile(cache_id: str, target: str, label: str) -> str:
    """Returns the Dockerfile whose image holds the files of the cache mount.

    Args:
        cache_id: The id of the cache mount.
        target: Where the Dockerfile mounts it.
        label: Lines added to the final stage, such as a LABEL.
    """
    return (
        f"FROM {base_image()} AS export\n"
        f"{SHELL}"
        f"RUN {cache_mount(cache_id, target)} \\\n"
        f"  mkdir /export \\\n"
        f"  && cp -a {target}/. /export/\n"
        "FROM scratch\n"
        f"{label}"
        "COPY --from=export /export/ /\n"
    )


def buildx(builder: str, options: Sequence[str], dockerfile: str) -> int:
    """Builds a Dockerfile given on standard input.

    Args:
        builder: The buildx builder.
        options: The options and the context directory.
        dockerfile: The Dockerfile.

    Returns:
        The exit status of docker.

    Raises:
        StepError: docker cannot start.
    """
    command = ["docker", "buildx", "build", "--builder", builder, "--file", "-"]
    sys.stdout.flush()
    try:
        return subprocess.run(
            [*command, *options], input=dockerfile, text=True, check=False
        ).returncode
    except OSError as error:
        raise github.StepError(f"docker: {error.strerror}") from error


def load(args: argparse.Namespace) -> int:
    """Copies a directory or a package image into the cache mount."""
    if args.from_dir is not None:
        dockerfile = load_dockerfile(args.id, args.target, "")
        status = buildx(args.builder, [args.from_dir], dockerfile)
        if not status:
            shutil.rmtree(args.from_dir)
        return status
    ref = package_ref(args.from_package)
    if not published.is_published(ref):
        print("No compiler cache yet: the build starts cold.")
        return 0
    dockerfile = load_dockerfile(args.id, args.target, f",from={ref}")
    with tempfile.TemporaryDirectory() as empty:
        return buildx(args.builder, [empty], dockerfile)


def save(args: argparse.Namespace) -> int:
    """Copies the cache mount into a directory or a package image."""
    with tempfile.TemporaryDirectory() as empty:
        if args.to_dir is not None:
            shutil.rmtree(args.to_dir, ignore_errors=True)
            dockerfile = save_dockerfile(args.id, args.target, "")
            output = f"type=local,dest={args.to_dir}"
            return buildx(args.builder, ["--output", output, empty], dockerfile)
        source = github.variable("GITHUB_SERVER_URL")
        repository = github.variable("GITHUB_REPOSITORY")
        label = f"LABEL org.opencontainers.image.source={source}/{repository}\n"
        dockerfile = save_dockerfile(args.id, args.target, label)
        output = f"type=image,name={package_ref(args.to_package)},push=true"
        options = ["--provenance=false", "--sbom=false", "--output", output]
        return buildx(args.builder, [*options, empty], dockerfile)


def parser() -> argparse.ArgumentParser:
    """Returns the parser of the command line."""
    root = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    root.add_argument("action", choices=("load", "save"))
    root.add_argument("--builder", required=True, metavar="NAME")
    root.add_argument("--id", required=True, help="the cache mount's id")
    root.add_argument(
        "--target", required=True, metavar="DIR", help="where it is mounted"
    )
    where = root.add_mutually_exclusive_group(required=True)
    where.add_argument("--from-dir", metavar="DIR")
    where.add_argument("--from-package", metavar="NAME")
    where.add_argument("--to-dir", metavar="DIR")
    where.add_argument("--to-package", metavar="NAME")
    return root


def main(argv: Sequence[str] | None = None) -> int:
    """Loads or saves a cache mount.

    Args:
        argv: The arguments without the program name.

    Returns:
        The process exit status: that of docker, or 2 when the source or
        destination does not match the action.

    Raises:
        StepError: docker cannot start, or a GitHub Actions variable that
            a package needs is unset.
    """
    root = parser()
    args = root.parse_args(argv)
    loading = args.action == "load"
    if loading != (args.from_dir is not None or args.from_package is not None):
        root.error(
            "load takes --from-dir or --from-package, save --to-dir or"
            " --to-package"
        )
    return load(args) if loading else save(args)
