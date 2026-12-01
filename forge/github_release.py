# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The GitHub Release of a release tag.

Creates the release of the tag vX.Y.Z, titled umbra X.Y.Z, from the
directory that release --assets wrote: its notes are notes.md, and its assets
the build provenance and the signature bundle of the image index, and the
build provenance, the signature bundle and the SBOM of each platform image,
each named umbra-X.Y.Z, then -<arch> for a platform image, with its suffix
(see release_assets). Every asset must be there, and the tag must have no
release yet: a release is created whole, once. The tag is --tag, or in
GitHub Actions the tag of the run. Needs gh, with a token that may write the
repository's contents in ``GH_TOKEN``.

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
    """Returns whether a tag of a repository has a GitHub Release.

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
        argv: The arguments without the program name: the directory and
            ``[--tag NAME]``.

    Returns:
        The process exit status: 0 when the release is created, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "dir", metavar="DIR", help="the directory that release --assets wrote"
    )
    parser.add_argument(
        "--tag",
        metavar="NAME",
        help="the release tag, vX.Y.Z; by default, the tag of the run",
    )
    args = parser.parse_args(argv)
    tag = args.tag or release_tag.tag_of_run()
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
