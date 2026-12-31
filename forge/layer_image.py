# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The content-addressed image reference of a container image layer.

This file owns the content digest: a short code computed from bytes, which
changes when any of them does.

Images. A container image is a file system in a package: a program with every
library and tool it needs. The program then runs the same on any machine. An
image is stored on a server called a registry. Its reference says where and
which: ``ghcr.io/<owner>/umbra-deps:<tag>``. A Dockerfile is the recipe that
builds an image.

umbra is built in such an image. Two images, one on top of the other, hold
what the build needs. umbra calls each of them a layer:

  Ubuntu ──▶ toolchain: the compilers ──▶ deps: umbra's libraries

The image that a layer is built on is its parent. The parent of deps is
toolchain.

The problem. Building a layer compiles LLVM, or dozens of libraries, which
takes long. So a layer is built once, published, and used from then on. But
when something it is built from changes, the published image is out of date.
Somebody must notice, or umbra is built with old libraries.

The solution. The tag names the content. The command computes the tag from
everything that goes into the image. Same content, same tag: the image is
there already, and nothing is built. Any change gives another tag, no image
has it, and the image must be built. Every workflow computes the reference
here, so they all agree on it.

How the tag is computed. A digest function reads any number of bytes, and
gives a number of fixed size. Equal bytes always give an equal digest. If one
byte differs, the digest differs altogether, and in practice two contents
never share one. The function here is SHA-256, whose digest has 64
hexadecimal digits. The tag keeps the first 16. The recipe::

    tag = first 16 hex digits of sha256 over
            "parent <parent image ref>\\n"     (layers with a parent only)
            + `git ls-tree -r HEAD -- <layer input paths>`
    ref = ghcr.io/<owner>/umbra-<layer>:<tag>

``git ls-tree`` lists every tracked file under the input paths: its mode,
its path and its object id. git computes the object id from the file's
content, so a file that changes has another id. For a submodule, a
repository inside this one, the list holds its commit. So the command reads
the commit of this repository alone, and checks out no submodule.

The parent's reference is part of the digest too. When the toolchain
changes, its tag changes, and so does the tag of deps, which is built on it:

  toolchain's inputs ──▶ toolchain's tag ──┐
                                           ├──▶ deps' tag
  deps' inputs ────────────────────────────┘

The inputs of a layer are:

- its Dockerfile, .dockerignore, and any other file its Dockerfile reads,
  such as docker/python-tools.txt;
- the dependency build files every layer uses: third_party/CMakeLists.txt
  and third_party/cmake/;
- its layer file, and its layer directory of helpers only it uses
  (layers/<layer>/), if any;
- for each of its dependencies, the submodule, its config/ file and its
  patches/ directory.

A file that only another layer uses is not an input. As an input, it would
rebuild this layer for a change that this layer never sees. To add a layer,
add an entry to LAYERS with its paths and its parent layer.

Architectures. A program is compiled for one kind of processor. So each layer
is built once per architecture in ARCHES, on a machine of that architecture
(docs/adr/0029-linux-arm64-is-a-native-target.md). Each build is pushed as a
platform image, ``ref-<arch>``. ``ref`` itself is a manifest list, which
names the platform images (forge/manifest_list.py). Whoever pulls ``ref``
gets the image of their own architecture. The inputs are the same for every
architecture, so the architectures share the tag.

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
# The mode that git gives a submodule in its lists, where a file has the mode
# of its permissions.
GITLINK_MODE = "160000"
# The hexadecimal digits of the digest that a tag keeps.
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
                    "openpgl",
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
