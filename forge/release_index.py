# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Joins the platform images of a release into its image index.

The release workflow builds the release image natively on each architecture
(docs/adr/0029-linux-arm64-is-a-native-target.md). It pushes each build by
digest, untagged, then checks, signs and attests it. An image index, or
manifest list, names one image manifest per platform. This command pushes the
index of the platform images. ``docker pull`` and ``podman pull`` take from
it the image of the machine they run on. No image is copied, since the index
refers to the platform images by digest.

The release's assets carry the build provenance of each platform image:
``umbra-X.Y.Z-<arch>.intoto.jsonl`` in DIR (see release_assets). The subject
of each provenance names the image and its digest. So the index names
exactly the images that were attested.

The command pushes the index by its own digest, untagged, as the platform
images are. So the workflow signs and attests the index too, before image
--tag gives it the release's tags. ``docker buildx imagetools create
--dry-run`` prints the index without pushing it. The index's digest is the
SHA-256 of those bytes, and the push names the index by it. The command then
reads the index back by that digest. The index must name ``linux/<arch>``
for every architecture.

The step outputs are:

- ``digest``, the index's digest, sha256:<hex>;
- ``platforms``, the platform images, ``IMAGE@DIGEST``, comma-separated.

The command needs docker with buildx, logged in to the registry.

Usage: python3 -m forge release --index IMAGE DIR
"""

import argparse
from collections.abc import Sequence
import hashlib
import json
import pathlib
import subprocess

from forge import github
from forge import layer_image
from forge import manifest_list
from forge import release_assets


def platform_images(image: str, directory: pathlib.Path) -> list[str]:
    """Returns the platform images that the release's provenances attest.

    Args:
        image: The release image's repository.
        directory: The directory of the release's assets.

    Returns:
        ``IMAGE@DIGEST`` of each architecture, in the order of ARCHES.

    Raises:
        StepError: A provenance is missing, is of the wrong kind, or attests
            another repository.
    """
    version = release_assets.project_version()
    images = []
    for arch in layer_image.ARCHES:
        path = directory / release_assets.PROVENANCE.name(version, arch)
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            raise github.StepError(f"{path} cannot be read: {error}") from error
        errors = release_assets.provenance_errors(text)
        if errors:
            raise github.StepError(f"{path} {errors[0]}")
        name, digest = release_assets.provenance_subject(text)
        if name != image:
            raise github.StepError(f"{path} attests {name}, not {image}")
        images.append(f"{image}@{digest}")
    return images


def dry_run(sources: Sequence[str]) -> bytes:
    """Returns the index of the platform images, as the push would send it.

    Raises:
        StepError: docker cannot start or cannot make the index.
    """
    try:
        result = subprocess.run(
            ["docker", "buildx", "imagetools", "create", "--dry-run", *sources],
            stdout=subprocess.PIPE,
            check=False,
        )
    except OSError as error:
        raise github.StepError(f"docker: {error.strerror}") from error
    if result.returncode:
        raise github.StepError(
            f"docker buildx imagetools create exited with status"
            f" {result.returncode}"
        )
    # imagetools prints the index followed by a newline.
    return result.stdout.removesuffix(b"\n")


def index_platforms(index: bytes) -> set[str]:
    """Returns the platforms, ``os/architecture``, that an index names."""
    manifests = json.loads(index).get("manifests", ())
    return {
        "/".join((entry["platform"]["os"], entry["platform"]["architecture"]))
        for entry in manifests
        if "platform" in entry
    }


def main(argv: Sequence[str] | None = None) -> int:
    """Pushes the release's image index by digest and verifies it.

    Args:
        argv: The arguments without the program name: the image and the
            directory of the release's assets.

    Returns:
        The process exit status: 0 when the index is pushed and names every
        platform, 1 when a platform is missing, otherwise that of docker.

    Raises:
        StepError: A platform image cannot be found, or the index cannot be
            made or read back.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("image", metavar="IMAGE", help="the image repository")
    parser.add_argument(
        "dir", metavar="DIR", help="the directory of the release's assets"
    )
    args = parser.parse_args(argv)
    image = args.image
    sources = platform_images(image, pathlib.Path(args.dir))
    index = dry_run(sources)
    wanted = [f"linux/{arch}" for arch in layer_image.ARCHES]
    missing = [name for name in wanted if name not in index_platforms(index)]
    if missing:
        github.error("the index has no image for " + ", ".join(missing))
        return 1
    digest = f"sha256:{hashlib.sha256(index).hexdigest()}"
    pushed = f"{image}@{digest}"
    status = subprocess.run(
        ["docker", "buildx", "imagetools", "create", "--tag", pushed, *sources],
        check=False,
    ).returncode
    if status:
        return status
    platforms = manifest_list.platforms_of(pushed)
    missing = [name for name in wanted if name not in platforms]
    if missing:
        github.error(f"{pushed} has no image for " + ", ".join(missing))
        return 1
    print(f"{pushed}: " + ", ".join(wanted), flush=True)
    github.set_output("digest", digest)
    github.set_output("platforms", ",".join(sources))
    return 0
