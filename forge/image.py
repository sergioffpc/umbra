# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The deps image pinned in the devcontainer configuration.

umbra is built inside the deps image, a container image with its compilers
and libraries (forge/layer_image.py). Developers work in it, as the
devcontainer, and so do the jobs of CI. All must use the same one. So the
``"image"`` line of .devcontainer/devcontainer.json names it, by a tag that
changes with its content. That line is the pin.

This command reads the pin for the jobs that run in the image. It fails when
the image is not published. It writes two step outputs:

- ``ref``, the image;
- ``sha256``, the digest of the image's manifest in the registry
  (forge/published.py). The release image's Dockerfile pins the image by it,
  since a tag can be moved to another image, and a digest cannot.

The command needs docker, logged in to the registry.

Usage: python3 -m forge image --resolve
"""

import argparse
from collections.abc import Sequence
import re

from checks import git
from forge import github
from forge import published

PIN_FILE = ".devcontainer/devcontainer.json"
IMAGE_LINE = re.compile(
    r'^[ \t]*"image":[ \t]*"(?P<ref>[^"\n]*)"', re.MULTILINE
)


def pinned_image() -> str:
    """Returns the pinned image, or an empty string when there is none."""
    text = (git.REPO_ROOT / PIN_FILE).read_text(encoding="utf-8")
    match = IMAGE_LINE.search(text)
    return match["ref"] if match else ""


def main(argv: Sequence[str] | None = None) -> int:
    """Resolves the pinned image and writes the step outputs.

    Args:
        argv: The arguments without the program name. There are none.

    Returns:
        The process exit status: 0 when the image is published, 1 otherwise.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    ref = pinned_image()
    if not ref:
        github.error('no "image" line with the pinned image', file=PIN_FILE)
        return 1
    digest = published.digest_of(ref)
    if digest is None:
        github.error(
            f"{ref} is not published: run the deps workflow on this branch to"
            " build it, then re-run CI",
            title="Image missing",
        )
        return 1
    github.set_output("ref", ref)
    github.set_output("sha256", digest)
    return 0
