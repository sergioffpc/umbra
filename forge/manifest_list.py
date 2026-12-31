# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Joins the platform images of a layer image into one manifest list.

The problem. An image holds compiled programs, and a program compiled for one
architecture does not run on another. So a layer image
(forge/layer_image.py) is built once per architecture, on a machine of that
architecture (docs/adr/0029-linux-arm64-is-a-native-target.md). Each build is
pushed as its platform image, ``REF-<arch>`` (``layer_image.platform_ref``).
But whoever uses the image wants one name for it, on any machine.

The solution. In a registry, an image is a manifest, a document that lists
what the image is made of. A manifest list, or image index, is a manifest
that names other manifests, one per architecture:

                          ┌─ linux/amd64 ──▶ REF-amd64
  REF, the manifest list ─┤
                          └─ linux/arm64 ──▶ REF-arm64

``docker pull REF`` and ``podman pull REF`` read the list, and take the image
of the machine they run on. So does the devcontainer that pins ``REF``.

This command pushes, as ``REF``, the list of the platform images of every
architecture in ``layer_image.ARCHES``. It copies no image, since the list
names each by its digest, the code computed from its manifest.

The command then reads the pushed list back. It fails unless the list names
a ``linux/<arch>`` image for every architecture. The command needs docker with
buildx, logged in to the registry, and every platform image published.

Usage: python3 -m forge image --manifest-list REF
"""

import argparse
from collections.abc import Sequence
import json

from checks import git
from forge import github
from forge import layer_image


def platforms_of(ref: str) -> set[str]:
    """Returns the platforms, ``os/architecture``, a manifest list names.

    Raises:
        StepError: The registry has no manifest list ``ref``.
    """
    result = git.call(
        ["docker", "buildx", "imagetools", "inspect", "--raw", ref],
        capture=True,
    )
    if result.returncode:
        raise github.StepError(f"cannot read {ref}: {result.stderr.strip()}")
    index = json.loads(result.stdout)
    platforms = (
        entry["platform"]
        for entry in index.get("manifests", ())
        if "platform" in entry
    )
    return {
        "/".join((platform["os"], platform["architecture"]))
        for platform in platforms
    }


def main(argv: Sequence[str] | None = None) -> int:
    """Pushes the manifest list of a layer image and verifies its platforms.

    Args:
        argv: The arguments without the program name: the layer image.

    Returns:
        The process exit status: 0 when the list names every platform, 1
        when a platform is missing, otherwise that of docker.

    Raises:
        StepError: The pushed list cannot be read back.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("ref", metavar="REF", help="the layer image")
    ref = parser.parse_args(argv).ref
    sources = [
        layer_image.platform_ref(ref, arch) for arch in layer_image.ARCHES
    ]
    status = git.call(
        ["docker", "buildx", "imagetools", "create", "--tag", ref, *sources]
    ).returncode
    if status:
        return status
    wanted = [f"linux/{arch}" for arch in layer_image.ARCHES]
    platforms = platforms_of(ref)
    missing = [platform for platform in wanted if platform not in platforms]
    if missing:
        github.error(f"{ref} has no image for " + ", ".join(missing))
        return 1
    print(f"{ref}: " + ", ".join(wanted))
    return 0
