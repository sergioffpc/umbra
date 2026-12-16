# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The content-addressed image reference of a container image layer.

Every workflow that builds or pins a layer image computes its reference here,
so that the workflows agree on tags. The recipe::

    tag = first 16 hex digits of sha256 over
            "parent <parent image ref>\\n"     (layers with a parent only)
            + `git ls-tree -r HEAD -- <layer input paths>`
    ref = ghcr.io/<owner>/umbra-<layer>:<tag>

``git ls-tree`` lists the mode, object id and path of every tracked file
under the input paths. It also lists the commit of every submodule among
them. The tag therefore changes exactly when one of these changes:

- a submodule commit;
- a patch;
- a dependency build file;
- a Dockerfile of the layer;
- the parent's tag.

The tag is computed from the commit alone, without checking out submodules.

A layer's inputs are:

- its Dockerfile, .dockerignore, and any other file its Dockerfile reads,
  such as docker/python-tools.txt;
- the dependency build files every layer uses: third_party/CMakeLists.txt
  and third_party/cmake/;
- its layer file, and its layer directory of helpers only it uses
  (layers/<layer>/), if any;
- for each of its dependencies, the submodule, its config/ file and its
  patches/ directory.

A file that only another layer uses is not an input. Otherwise that other
layer's changes rebuild this one. To add a layer, add an entry to LAYERS
with its paths and its parent layer.

Each layer is built natively for every architecture in ARCHES
(docs/adr/0029-linux-arm64-is-a-native-target.md). Each build is pushed as a
platform image, ``ref-<arch>``. ``ref`` itself is the manifest list that
joins them (``python3 -m forge image --manifest-list``). From that list,
docker and podman pull the image of the machine's architecture. The inputs
are the same for every architecture, so the architectures share the tag.

The step outputs are:

- ``tag``;
- ``image``, the reference without the tag;
- ``ref``, ``image:tag``;
- ``submodules``, the space-separated paths of the submodules among the
  layer's inputs, to check out before building the layer;
- with ``--arch``, ``platform_ref``, the platform image of that
  architecture.

The command needs git and GITHUB_REPOSITORY_OWNER.

Usage: python3 -m forge image --layer {toolchain,deps} [--arch {amd64,arm64}]
"""

import argparse
from collections.abc import Sequence
import dataclasses
import hashlib

from checks import git
from forge import github

# The dependency build files that every layer uses.
DEPENDENCY_BUILD = ("third_party/CMakeLists.txt", "third_party/cmake")
# Inputs that may be absent: a dependency without patches.
OPTIONAL_INPUTS = "third_party/patches/"
# The git mode of a submodule.
GITLINK_MODE = "160000"
TAG_LENGTH = 16
# The architectures every layer is built for, as Docker names them. Each is
# the TARGETARCH of a build and the architecture of a platform linux/<arch>.
ARCHES = ("amd64", "arm64")


def dependency(name: str) -> tuple[str, ...]:
    """Returns the inputs of a dependency: submodule, config and patches."""
    return (
        f"third_party/{name}",
        f"third_party/config/{name}.cmake",
        f"third_party/patches/{name}",
    )


@dataclasses.dataclass(frozen=True)
class Layer:
    """A container image layer.

    Attributes:
        parent: The layer it is built on, or None.
        inputs: The paths whose content the image is built from.
    """

    parent: str | None
    inputs: tuple[str, ...]


LAYERS = {
    "toolchain": Layer(
        None,
        (
            "docker/toolchain.Dockerfile",
            "docker/toolchain.Dockerfile.dockerignore",
            "docker/python-tools.txt",
            *DEPENDENCY_BUILD,
            "third_party/layers/toolchain.cmake",
            *dependency("llvm-project"),
        ),
    ),
    "deps": Layer(
        "toolchain",
        (
            "docker/deps.Dockerfile",
            "docker/deps.Dockerfile.dockerignore",
            *DEPENDENCY_BUILD,
            "third_party/layers/deps.cmake",
            "third_party/layers/deps",
            *(
                path
                for name in (
                    "googletest",
                    "benchmark",
                    "oneTBB",
                    "embree",
                    "openqmc",
                    "Imath",
                    "openexr",
                    "OpenSubdiv",
                    "MaterialX",
                    "yaml-cpp",
                    "pystring",
                    "OpenColorIO",
                    "fmt",
                    "robin-map",
                    "json",
                    "mdns",
                    "abseil-cpp",
                    "re2",
                    "libtiff",
                    "pugixml",
                    "ptex",
                    "OpenImageIO",
                    "openvdb",
                    "OpenShadingLanguage",
                    "alembic",
                    "OpenUSD",
                    "oidn",
                    "libaom",
                    "FFmpeg",
                    "libsodium",
                    "fuzztest",
                )
                for path in dependency(name)
            ),
        ),
    ),
}


def image_of(layer: str) -> str:
    """Returns the image of a layer, without its tag."""
    return github.package_image(f"umbra-{layer}")


def tag_of(layer: str) -> str:
    """Returns the content hash tag of a layer.

    Raises:
        StepError: An input of the layer is not tracked.
    """
    spec = LAYERS[layer]
    for path in spec.inputs:
        if path.startswith(OPTIONAL_INPUTS):
            continue
        if not git.run("ls-tree", "HEAD", "--", path):
            raise github.StepError(
                f"input '{path}' of layer '{layer}' is not tracked"
            )
    digest = hashlib.sha256()
    if spec.parent is not None:
        parent = f"{image_of(spec.parent)}:{tag_of(spec.parent)}"
        digest.update(f"parent {parent}\n".encode())
    digest.update(git.run("ls-tree", "-r", "HEAD", "--", *spec.inputs).encode())
    return digest.hexdigest()[:TAG_LENGTH]


def platform_ref(ref: str, arch: str) -> str:
    """Returns the platform image of an architecture in a layer image ``ref``.

    Args:
        ref: The layer image, ``image:tag``, the manifest list.
        arch: One of ARCHES.
    """
    return f"{ref}-{arch}"


def submodules_of(layer: str) -> list[str]:
    """Returns the paths of the submodules among the inputs of a layer."""
    listing = git.run("ls-tree", "HEAD", "--", *LAYERS[layer].inputs)
    paths = []
    for line in listing.splitlines():
        info, path = line.split("\t", 1)
        if info.split()[0] == GITLINK_MODE:
            paths.append(path)
    return paths


def main(argv: Sequence[str] | None = None) -> int:
    """Computes the reference of a layer image and writes the step outputs.

    Args:
        argv: The arguments without the program name: the layer and, if
            any, ``--arch``.

    Returns:
        The process exit status: 0.

    Raises:
        StepError: An input of the layer is not tracked, or
            GITHUB_REPOSITORY_OWNER is unset.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("layer", choices=LAYERS, help="the image layer")
    parser.add_argument(
        "--arch", choices=ARCHES, help="also write that platform image"
    )
    args = parser.parse_args(argv)
    tag = tag_of(args.layer)
    image = image_of(args.layer)
    ref = f"{image}:{tag}"
    github.set_output("tag", tag)
    github.set_output("image", image)
    github.set_output("ref", ref)
    github.set_output("submodules", " ".join(submodules_of(args.layer)))
    print(f"{args.layer} image: {ref}")
    if args.arch is not None:
        platform = platform_ref(ref, args.arch)
        github.set_output("platform_ref", platform)
        print(f"{args.arch} platform image: {platform}")
    return 0
