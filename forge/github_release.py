# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The GitHub Release of a release tag.

A GitHub Release is the page of a release on GitHub: a title, notes on what
changed, and files to download, its assets. This command creates that of the
tag vX.Y.Z, titled umbra X.Y.Z.

It reads the directory that release --assets wrote. The release's notes are
notes.md. Its assets, in order, are these (forge/release_assets.py says what
each is):

- the build provenance and the signature bundle of the image index;
- the build provenance, the signature bundle and the SBOM of each platform
  image;
- those three of the penumbra image;
- penumbra's wheel.

An umbra asset is named umbra-X.Y.Z, then -<arch> for a platform image, then
its suffix. A penumbra asset is named penumbra-X.Y.Z, then its suffix.

Every asset must be there, and the tag must have no release. The command
creates a release whole, once, so nobody finds one with a part missing. The
tag is that of the GitHub Actions run. The command needs gh, with a token in
``GH_TOKEN`` that may write the repository's contents.

Usage: python3 -m forge release --github DIR
"""

import argparse
from collections.abc import Sequence
import pathlib

from checks import git
from forge import github
from forge import release_assets
from forge import release_tag


def has_release(tag: str, repository: str) -> bool:
    """Returns whether gh finds the GitHub Release of a tag.

    A gh that fails for another reason, such as no network, also counts as
    no release.

    Raises:
        github.StepError: gh cannot start.
    """
    try:
        status = git.call(
            ["gh", "release", "view", tag, "--repo", repository], capture=True
        ).returncode
    except OSError as error:
        raise github.StepError(f"gh: {error.strerror}") from error
    return status == 0


def main(argv: Sequence[str] | None = None) -> int:
    """Creates the GitHub Release of the release tag with its assets.

    Args:
        argv: The arguments without the program name: the directory.

    Returns:
        The process exit status: 0 when the release is created, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "dir", metavar="DIR", help="the directory that release --assets wrote"
    )
    args = parser.parse_args(argv)
    tag = release_tag.tag_of_run()
    if not release_tag.RELEASE_TAG.fullmatch(tag):
        github.error(f"{tag} is not a release tag, vX.Y.Z")
        return 1
    version = tag.removeprefix("v")
    directory = pathlib.Path(args.dir)
    notes = directory / release_assets.NOTES
    assets = [
        (directory / name, title)
        for name, title in release_assets.release_files(version)
    ]
    missing = [
        str(path)
        for path in (notes, *(path for path, _ in assets))
        if not path.is_file()
    ]
    for path in missing:
        github.error(
            f"{path} is missing: run release --assets with every asset"
        )
    if missing:
        return 1
    repository = github.variable("GITHUB_REPOSITORY")
    if has_release(tag, repository):
        github.error(
            f"{tag} already has a GitHub Release: delete it to publish again"
        )
        return 1
    files = [f"{path}#{title}" for path, title in assets]
    github.gh(
        "release",
        "create",
        tag,
        "--repo",
        repository,
        "--verify-tag",
        "--title",
        f"umbra {version}",
        "--notes-file",
        str(notes),
        *files,
    )
    print(f"Released {tag} on GitHub with {len(files)} assets", flush=True)
    return 0
