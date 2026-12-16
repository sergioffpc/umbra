# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Whether an image is published in its registry, and its digest there.

The command writes the step output ``exists``, ``true`` or ``false``. The
steps that build the image then run only when it is missing. When the image
is published, the command also writes ``sha256``. A Dockerfile built on the
image pins it by that digest. The command needs docker, logged in to the
registry.

Usage: python3 -m forge image --published REF
"""

import argparse
from collections.abc import Sequence
import json

from checks import git
from forge import github


def is_published(ref: str) -> bool:
    """Returns whether the registry has the image ``ref``."""
    return digest_of(ref) is not None


def digest_of(ref: str) -> str | None:
    """Returns the hex SHA-256 digest of the image ``ref`` in its registry.

    The digest is that of the manifest the tag names. For a multi-platform
    image, that manifest is an image index. So ``image@sha256:<digest>`` names
    exactly the image the tag names at this moment.

    Returns:
        The 64 hex digits, or None when the registry has no such image.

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


def main(argv: Sequence[str] | None = None) -> int:
    """Tells whether the image is published, and its digest when it is.

    Args:
        argv: The arguments without the program name: the image.

    Returns:
        The process exit status: 0.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("ref", metavar="REF", help="the image reference")
    ref = parser.parse_args(argv).ref
    digest = digest_of(ref)
    github.set_output("exists", "false" if digest is None else "true")
    if digest is not None:
        print(f"{ref} is published as sha256:{digest}.")
        github.set_output("sha256", digest)
    return 0
