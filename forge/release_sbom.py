# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The SBOM of the latest release's image, for a vulnerability scan.

The vulnerabilities workflow scans what the latest release ships: the
packages of its image. It scans them through the SPDX SBOM that the GitHub
Release carries, ``umbra-X.Y.Z-ARCH.spdx.json`` (see
forge/release_assets.py), rather than the image itself. The SBOM is what the
release attested. It holds the Ubuntu packages that Chisel cut into the
image, beside umbra's submodules. Pre-releases and drafts are not releases.

Before the first release there is no SBOM. The step then says so, and sets
its output ``found`` to ``false``, and the workflow skips the scan of the
image. Otherwise the step sets ``found`` to ``true``, and writes the SBOM to
the output file. The command needs gh, authenticated by GH_TOKEN.

Usage: python3 -m forge deps --release-sbom FILE --arch ARCH
"""

import argparse
from collections.abc import Sequence
import json
import pathlib

from forge import github
from forge import layer_image
from forge import release_assets


def latest_release() -> dict | None:
    """Returns the tag and assets of the latest release, or None.

    Returns None when there is no release.

    Raises:
        StepError: gh fails for another reason than there being none.
    """
    listed = json.loads(
        github.gh(
            "release",
            "list",
            "--exclude-drafts",
            "--exclude-pre-releases",
            "--limit",
            "1",
            "--json",
            "tagName",
        )
    )
    if not listed:
        return None
    tag = listed[0]["tagName"]
    return json.loads(
        github.gh("release", "view", tag, "--json", "tagName,assets")
    )


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the SBOM of the latest release's image of an architecture.

    Args:
        argv: The arguments without the program name:
            ``--output FILE --arch ARCH``.

    Returns:
        The process exit status:
        - 0 when it writes the SBOM, or when there is no release;
        - 1 when the latest release has no SBOM of the architecture.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--arch", required=True, choices=layer_image.ARCHES)
    args = parser.parse_args(argv)
    release = latest_release()
    if release is None:
        github.notice(
            "There is no release yet, so no image SBOM to scan; the scan of"
            " the release image is skipped.",
            title="No release",
        )
        github.set_output("found", "false")
        return 0
    tag = release["tagName"]
    name = release_assets.SBOM.name(tag.removeprefix("v"), args.arch)
    if name not in {asset["name"] for asset in release["assets"]}:
        github.error(
            f"release {tag} has no {name}: its assets are not those forge"
            " release --assets writes"
        )
        return 1
    args.output.parent.mkdir(parents=True, exist_ok=True)
    github.gh(
        "release",
        "download",
        tag,
        "--pattern",
        name,
        "--output",
        str(args.output),
        "--clobber",
    )
    print(f"Wrote {name} of {tag} to {args.output}.")
    github.set_output("found", "true")
    return 0
