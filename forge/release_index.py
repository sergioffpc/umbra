# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Joins the platform images of a release into its image index.

The release workflow builds the release image once per architecture, each on
a machine of its own (docs/adr/0029-linux-arm64-is-a-native-target.md). It
pushes each build, then checks, signs and attests it (forge/release_assets.py
says what that is). Users want one name for both. That is an image index, or
manifest list: it names the image of each architecture, and ``docker pull``
and ``podman pull`` take the one of their machine (forge/manifest_list.py).
This command pushes the index. It copies no image, since the index names each
by its digest.

Which images it joins. The index must name exactly the images that were
checked and attested. So the command reads their digests from the
attestations. DIR holds the release's assets, among them the build provenance
of each platform image, ``umbra-X.Y.Z-<arch>.intoto.jsonl``. A provenance has
a subject: the image that it is about, with its digest.

No tag before the end. An image can be pushed without a tag, by its digest.
The platform images are, and so is the index. Nobody finds them by name, so
the workflow can still sign and attest the index. Only then does image --tag
give it the release's tags. The steps:

1. ``docker buildx imagetools create --dry-run`` prints the index, and pushes
   nothing. The command checks that it names ``linux/<arch>`` for every
   architecture.
2. The index's digest is the SHA-256 of the bytes printed.
3. The command pushes the index under that digest.
4. It reads the index back by the digest, and checks the architectures again.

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
