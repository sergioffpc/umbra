# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The SBOM of the latest release's image, for a vulnerability scan.

A security fault may be found in a library after umbra is released with it.
The vulnerabilities workflow looks for such faults in the packages of umbra's
images. It reads the packages from an SBOM, the list of everything in an
image (forge/sbom.py), rather than from the image itself.

Started by hand, the workflow scans what the latest release ships. This
command gives it the SBOM, which the GitHub Release carries as an asset
(forge/release_assets.py). It is the one that the release attested. When the
ci workflow calls the workflow, in a nightly run or a release, it scans the
images that this run builds, and does not need this command.

The SBOMs of a release:

- ``umbra-X.Y.Z-ARCH.spdx.json`` describes umbra's image of an architecture:
  the Ubuntu packages that Chisel cut into the image, and umbra's
  submodules;
- ``penumbra-X.Y.Z.spdx.json`` describes the penumbra image: its Python and
  Ubuntu packages.

Pre-releases and drafts are not releases.

Before the first release there is no SBOM. The step then says so, and sets
its output ``found`` to ``false``, and the workflow skips the scan of the
image. Otherwise the step sets ``found`` to ``true``, and writes the SBOM to
the output file. The command needs gh, authenticated by GH_TOKEN.

Usage: python3 -m forge deps --release-sbom FILE --arch ARCH
       python3 -m forge deps --release-sbom FILE --penumbra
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
    """Writes the SBOM of the latest release's image: umbra's or penumbra's.

    Args:
        argv: The arguments without the program name:
            ``--output FILE --arch ARCH`` or ``--output FILE --penumbra``.

    Returns:
        The process exit status:
        - 0 when it writes the SBOM, or when there is no release;
        - 1 when the latest release has no such SBOM.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", required=True, type=pathlib.Path)
    image = parser.add_mutually_exclusive_group(required=True)
    image.add_argument("--arch", choices=layer_image.ARCHES)
    image.add_argument("--penumbra", action="store_true")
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
    version = tag.removeprefix("v")
    if args.penumbra:
        name = release_assets.SBOM.name(version, None, release_assets.PENUMBRA)
    else:
        name = release_assets.SBOM.name(version, args.arch)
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
