# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The assets and the release notes of a release's GitHub Release.

A release publishes its image, and the GitHub Release of its tag carries,
beside the notes, the files that describe and sign that image:

- ``umbra-X.Y.Z.intoto.jsonl``, the SLSA build provenance of the image: the
  Sigstore bundle of its attestation, one JSON object on one line, whose
  DSSE envelope holds the in-toto statement;
- ``umbra-X.Y.Z.sigstore.json``, the Sigstore bundle of the image's cosign
  signature: the signature of its digest, the certificate of the workflow's
  identity and the entry of Sigstore's transparency log;
- ``umbra-X.Y.Z.spdx.json``, the SPDX SBOM of the image.

X.Y.Z is the CMake project version. The notes are the body of the version's
section of CHANGELOG.md, without its heading, and are written to
``notes.md``. Each asset is read before it is copied, so that a file of the
wrong kind fails the step. The provenance and the signature are made only
when the release is published, since both are records of Sigstore's public
transparency log: the dry run of a release pull request gives only the SBOM.

Usage: python3 -m forge release-assets DIR --sbom FILE
    [--provenance FILE --signature FILE]
"""

import argparse
import base64
import binascii
from collections.abc import Callable, Sequence
import dataclasses
import json
import pathlib
import shutil
from typing import Any

from checks import git
from forge import github
from forge import release

NOTES = "notes.md"
SPDX_VERSION = "SPDX-2.3"
BUNDLE_MEDIA_TYPE = "application/vnd.dev.sigstore.bundle"
IN_TOTO_PAYLOAD_TYPE = "application/vnd.in-toto+json"
SLSA_PROVENANCE = "https://slsa.dev/provenance/v1"


@dataclasses.dataclass(frozen=True)
class Asset:
    """A kind of asset of the GitHub Release.

    Attributes:
        option: The option of release-assets that names its source file.
        label: What it is, as the release's page shows it.
        suffix: What follows umbra-X.Y.Z in its name; the provenance and
            signature suffixes are those that OpenSSF Scorecard recognizes.
        errors: Returns how the text of a file breaks the kind, if it does.
    """

    option: str
    label: str
    suffix: str
    errors: Callable[[str], list[str]]

    def name(self, version: str) -> str:
        """Returns the asset's name in the release of a version, X.Y.Z."""
        return f"umbra-{version}{self.suffix}"


def sbom_errors(text: str) -> list[str]:
    """Returns why a file is not an SPDX 2.3 document."""
    try:
        document = json.loads(text)
    except json.JSONDecodeError as error:
        return [f"is not JSON: {error}"]
    if not isinstance(document, dict):
        return ["is not a JSON object"]
    if document.get("spdxVersion") != SPDX_VERSION:
        return [f"is not an {SPDX_VERSION} document"]
    return []


def bundle_errors(bundle: Any) -> list[str]:
    """Returns why a parsed JSON value is not a Sigstore bundle."""
    if not isinstance(bundle, dict):
        return ["is not a JSON object"]
    media_type = bundle.get("mediaType")
    if not isinstance(media_type, str) or not media_type.startswith(
        BUNDLE_MEDIA_TYPE
    ):
        return [f"is not a Sigstore bundle ({BUNDLE_MEDIA_TYPE})"]
    return []


def signature_errors(text: str) -> list[str]:
    """Returns why a file is not the Sigstore bundle of a signature."""
    try:
        bundle = json.loads(text)
    except json.JSONDecodeError as error:
        return [f"is not JSON: {error}"]
    return bundle_errors(bundle)


def provenance_errors(text: str) -> list[str]:
    """Returns why a file is not the bundle of one SLSA provenance.

    The file must hold one line, a Sigstore bundle whose DSSE envelope signs
    an in-toto statement of the SLSA provenance predicate.
    """
    lines = text.splitlines()
    if len(lines) != 1:
        return [f"has {len(lines)} lines, not one bundle"]
    try:
        bundle = json.loads(lines[0])
    except json.JSONDecodeError as error:
        return [f"is not JSON Lines: {error}"]
    errors = bundle_errors(bundle)
    if errors:
        return errors
    envelope = bundle.get("dsseEnvelope")
    if not isinstance(envelope, dict) or (
        envelope.get("payloadType") != IN_TOTO_PAYLOAD_TYPE
    ):
        return [f"has no DSSE envelope of {IN_TOTO_PAYLOAD_TYPE}"]
    try:
        statement = json.loads(base64.b64decode(envelope.get("payload", "")))
    except (binascii.Error, TypeError, ValueError) as error:
        return [f"has a payload that is no in-toto statement: {error}"]
    if not isinstance(statement, dict):
        return ["has a payload that is no in-toto statement"]
    predicate = statement.get("predicateType")
    if predicate != SLSA_PROVENANCE:
        return [f"attests {predicate}, not {SLSA_PROVENANCE}"]
    return []


PROVENANCE = Asset(
    "provenance",
    "SLSA build provenance of the image",
    ".intoto.jsonl",
    provenance_errors,
)
SIGNATURE = Asset(
    "signature",
    "cosign signature bundle of the image",
    ".sigstore.json",
    signature_errors,
)
SBOM = Asset("sbom", "SPDX SBOM of the image", ".spdx.json", sbom_errors)
# Every asset of a published release, in the order of the release's list.
ASSETS = (PROVENANCE, SIGNATURE, SBOM)


def changelog_notes(changelog: str, version: str) -> str:
    """Returns the body of a version's section of a changelog.

    Args:
        changelog: The text of CHANGELOG.md.
        version: The version, X.Y.Z.

    Returns:
        The lines between the section's ``## [X.Y.Z] - YYYY-MM-DD`` heading
        and the next ``## `` heading, stripped of the blank lines around
        them; an empty string when the section is missing or empty.
    """
    heading = f"## [{version}] - "
    body: list[str] = []
    inside = False
    for line in changelog.splitlines():
        if line.startswith("## "):
            if inside:
                break
            inside = line.startswith(heading)
        elif inside:
            body.append(line)
    return "\n".join(body).strip()


def project_version() -> str:
    """Returns the CMake project version, X.Y.Z.

    Raises:
        github.StepError: CMakeLists.txt declares none.
    """
    cmake_lists = git.REPO_ROOT / "CMakeLists.txt"
    version = release.project_version(cmake_lists.read_text(encoding="utf-8"))
    if not version:
        raise github.StepError(
            "CMakeLists.txt declares no 'project(umbra VERSION X.Y.Z ...)'"
        )
    return version


def release_notes(version: str) -> str:
    """Returns the release notes of a version, from CHANGELOG.md.

    Raises:
        github.StepError: CHANGELOG.md has no section, or an empty one, for
            the version.
    """
    changelog = (git.REPO_ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
    notes = changelog_notes(changelog, version)
    if not notes:
        raise github.StepError(
            f"CHANGELOG.md has no '## [{version}] - YYYY-MM-DD' section, or"
            " an empty one"
        )
    return notes


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the assets and the release notes of the GitHub Release.

    Args:
        argv: The arguments without the program name: the directory,
            ``--sbom FILE`` and, when publishing, ``--provenance FILE`` and
            ``--signature FILE``.

    Returns:
        The process exit status: 0 when every given file is an asset of its
        kind and is written with the notes, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("dir", metavar="DIR", help="the directory to write")
    for asset in ASSETS:
        parser.add_argument(
            f"--{asset.option}",
            required=asset is SBOM,
            metavar="FILE",
            help=f"the {asset.label}",
        )
    args = parser.parse_args(argv)
    sources = {
        asset: getattr(args, asset.option)
        for asset in ASSETS
        if getattr(args, asset.option)
    }
    if (PROVENANCE in sources) != (SIGNATURE in sources):
        parser.error("give both --provenance and --signature, or neither")
    version = project_version()
    notes = release_notes(version)
    errors = []
    for asset, source in sources.items():
        try:
            text = pathlib.Path(source).read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            errors.append(f"{source} cannot be read: {error}")
            continue
        errors.extend(f"{source} {error}" for error in asset.errors(text))
    for message in errors:
        github.error(message)
    if errors:
        return 1
    directory = pathlib.Path(args.dir)
    directory.mkdir(parents=True, exist_ok=True)
    for asset, source in sources.items():
        target = directory / asset.name(version)
        shutil.copyfile(source, target)
        print(f"{target}: the {asset.label}", flush=True)
    (directory / NOTES).write_text(notes + "\n", encoding="utf-8")
    print(f"{directory / NOTES}: the release notes of {version}", flush=True)
    return 0
