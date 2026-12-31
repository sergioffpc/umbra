# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether an image is published in its registry, and its digest there.

Whether an image is there. The deps workflow builds an image only when its
registry, the server that stores images, lacks it. The command writes the
step output ``exists``, ``true`` or ``false``, and the steps that build the
image run when it is ``false``.

The digest. A tag is a name, and can be moved from one image to another. A
digest is a code computed from the image's manifest, the document that lists
what the image is made of. It names that image and no other. When the image
is published, the command also writes ``sha256``, its digest. A Dockerfile
built on the image pins it by that digest.

With --missing, the command tells which image layers miss an image
(forge/layer_image.py). It writes a step output per layer, ``toolchain`` and
``deps``: ``true`` when the manifest list of the layer's tag, or the
platform image of an architecture, is not published. The deps workflow
builds only the layers that miss one.

The command needs docker, logged in to the registry. --missing also needs
git and GITHUB_REPOSITORY_OWNER.

Usage: python3 -m forge image --published REF
       python3 -m forge image --missing
"""

import argparse
from collections.abc import Sequence
import json

from checks import git
from forge import github
from forge import layer_image


def is_published(ref: str) -> bool:
    """Returns whether docker finds the image ``ref`` in its registry."""
    return digest_of(ref) is not None


def digest_of(ref: str) -> str | None:
    """Returns the hex SHA-256 digest of the image ``ref`` in its registry.

    The digest is that of the manifest the tag names. For an image of several
    architectures, that manifest is a manifest list (forge/manifest_list.py).
    So ``image@sha256:<digest>`` names exactly the image that the tag names
    at this moment.

    Returns:
        The 64 hex digits, or None when docker cannot start, or cannot read
        the image in the registry. That is so when there is no such image,
        and also when the registry does not answer.

    Raises:
        StepError: docker describes the image without a SHA-256 digest.
    """
    try:
        process = git.call(
            [
                "docker",
                "buildx",
                "imagetools",
                "inspect",
                "--format",
                "{{json .Manifest}}",
                ref,
            ],
            capture=True,
        )
    except OSError:
        return None
    if process.returncode:
        return None
    try:
        descriptor = json.loads(process.stdout)["digest"]
    except (ValueError, KeyError, TypeError) as error:
        raise github.StepError(f"no digest of {ref}: {error}") from error
    algorithm, _, digest = descriptor.partition(":")
    if algorithm != "sha256":
        raise github.StepError(f"{ref} has a {algorithm} digest, not sha256")
    return digest


def layer_refs(layer: str) -> list[str]:
    """Returns the images of a layer: its manifest list and platform images.

    Raises:
        StepError: An input of the layer is not tracked.
    """
    ref = f"{layer_image.image_of(layer)}:{layer_image.tag_of(layer)}"
    return [
        ref,
        *(layer_image.platform_ref(ref, arch) for arch in layer_image.ARCHES),
    ]


def missing_layers() -> int:
    """Writes, for each layer, whether it misses a published image."""
    for layer in layer_image.LAYERS:
        missing = [ref for ref in layer_refs(layer) if not is_published(ref)]
        for ref in missing:
            print(f"{ref} is not published.")
        if not missing:
            print(f"Every image of the {layer} layer is published.")
        github.set_output(layer, "true" if missing else "false")
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    """Tells whether the image is published, and its digest when it is.

    Args:
        argv: The arguments without the program name: the image, or
            --missing.

    Returns:
        The process exit status: 0.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "ref", nargs="?", metavar="REF", help="the image reference"
    )
    parser.add_argument(
        "--missing",
        action="store_true",
        help="tell which layers miss a published image",
    )
    args = parser.parse_args(argv)
    if args.missing:
        return missing_layers()
    if args.ref is None:
        parser.error("give REF or --missing")
    ref = args.ref
    digest = digest_of(ref)
    github.set_output("exists", "false" if digest is None else "true")
    if digest is not None:
        print(f"{ref} is published as sha256:{digest}.")
        github.set_output("sha256", digest)
    return 0
