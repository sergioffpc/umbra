# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The assets and the release notes of a release's GitHub Release.

The problem. Anyone can publish an image and call it umbra. A user wants to
know three things of the one they pulled: who made it, how, and what is in
it. A release answers each with a file:

- Who: the signature. It is made from the image's digest, the code computed
  from the image's content. Changing one byte of the image changes the
  digest, and the signature fits no longer. cosign makes it.
- How: the build provenance. It says what workflow built the image, from what
  commit. SLSA defines what it holds.
- What: the SBOM, the list of everything in the image (forge/sbom.py).

An attestation is a signed statement about an image. The provenance is one.

No secret key. A key that signs releases could be stolen. So the workflow
signs without one of its own, through Sigstore, a public service. Sigstore
gives the workflow a certificate, which says that the signer is this
workflow of this repository. It also writes each signature into its
transparency log, a public list that anyone can read. A signature made in
umbra's name shows there. The signature, the certificate and the log's entry
together are a Sigstore bundle, all that a user needs for the check (README.md,
"Verify the image").

A release publishes its image as an image index of one platform image per
architecture (forge/manifest_list.py). The GitHub Release of its tag carries
the notes, and the files above as its assets:

  the image index           provenance   signature
    ├─ the amd64 image      provenance   signature   SBOM
    └─ the arm64 image      provenance   signature   SBOM
  the penumbra image        provenance   signature   SBOM

A platform image of architecture ARCH has three assets:

- ``umbra-X.Y.Z-ARCH.intoto.jsonl``, its SLSA build provenance. That is the
  Sigstore bundle of its attestation, one JSON object on one line. The
  bundle's DSSE envelope holds the statement, in the format of in-toto.
- ``umbra-X.Y.Z-ARCH.sigstore.json``, the Sigstore bundle of its cosign
  signature. The bundle holds the signature of the image's digest, the
  certificate of the workflow's identity and the entry of Sigstore's
  transparency log.
- ``umbra-X.Y.Z-ARCH.spdx.json``, its SBOM, in the format SPDX.

The release's tags name the index. The index has the first two assets,
without the architecture: ``umbra-X.Y.Z.intoto.jsonl`` and
``umbra-X.Y.Z.sigstore.json``. It has no SBOM, since it holds only its
platform images, which have theirs.

The penumbra image is the image of the engine and the agents
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). It is one
image index too. With --penumbra, the command writes its three assets:
``penumbra-X.Y.Z.intoto.jsonl``, ``penumbra-X.Y.Z.sigstore.json`` and
``penumbra-X.Y.Z.spdx.json``. The release also carries penumbra's command
line as a wheel, ``penumbra-X.Y.Z-py3-none-any.whl``. ``python3 -m forge
release --wheel`` writes it (forge/penumbra.py).

X.Y.Z is the CMake project version. The notes are the body of the version's
section of CHANGELOG.md, without its heading. The command writes them to
``notes.md``. It reads each asset before it copies it, so that a file of the
wrong kind fails the step.

The dry run. A release pull request runs the release's jobs without
publishing anything. What Sigstore's log holds is public. So the provenance
and the signature are made only when the release is published. The dry run
gives only the SBOM of each platform image and of the penumbra image.

Usage: python3 -m forge release --assets DIR --arch ARCH --sbom FILE
       python3 -m forge release --assets DIR --penumbra --sbom FILE ...
    [--provenance FILE --signature FILE]
       python3 -m forge release --assets DIR --provenance FILE
    --signature FILE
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
from forge import layer_image
from forge import penumbra
from forge import release

NOTES = "notes.md"
# The images a release publishes.
UMBRA = "umbra"
PENUMBRA = "penumbra"
WHEEL_TITLE = "penumbra's command line, for pipx"
SPDX_VERSION = "SPDX-2.3"
BUNDLE_MEDIA_TYPE = "application/vnd.dev.sigstore.bundle"
IN_TOTO_PAYLOAD_TYPE = "application/vnd.in-toto+json"
SLSA_PROVENANCE = "https://slsa.dev/provenance/v1"


@dataclasses.dataclass(frozen=True)
class Asset:
    """A kind of asset of the GitHub Release.

    Attributes:
        option: The option of release --assets that names its source file.
        label: What the asset is, as the release's page shows it before the
            image it describes.
        suffix: The end of its name, after umbra-X.Y.Z and the architecture
            of a platform image. The provenance and signature suffixes are
            those that OpenSSF Scorecard recognizes.
        errors: Returns how the text of a file breaks the kind, if it does.
    """

    option: str
    label: str
    suffix: str
    errors: Callable[[str], list[str]]

    def name(self, version: str, arch: str | None, image: str = UMBRA) -> str:
        """Returns the asset's name in the release of a version.

        Args:
            version: The version, X.Y.Z.
            arch: The architecture of the platform image it describes, one
                of layer_image.ARCHES, or None for the image index.
            image: The image it describes, umbra's or penumbra's.
        """
        platform = f"-{arch}" if arch else ""
        return f"{image}-{version}{platform}{self.suffix}"

    def title(self, arch: str | None, image: str = UMBRA) -> str:
        """Returns what the release's page shows for the asset.

        Args:
            arch: The architecture of the platform image it describes, or
                None for the image index.
            image: The image it describes, umbra's or penumbra's.
        """
        if image != UMBRA:
            return f"{self.label} of the {image} image"
        described = f"the {arch} image" if arch else "the image index"
        return f"{self.label} of {described}"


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

    The file must hold one line, a Sigstore bundle. The bundle's DSSE
    envelope signs an in-toto statement of the SLSA provenance predicate.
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
    "SLSA build provenance",
    ".intoto.jsonl",
    provenance_errors,
)
SIGNATURE = Asset(
    "signature",
    "cosign signature bundle",
    ".sigstore.json",
    signature_errors,
)
SBOM = Asset("sbom", "SPDX SBOM", ".spdx.json", sbom_errors)
# Every kind of asset, in the order of the release's list. A platform image
# has each kind, and the image index has the first two.
ASSETS = (PROVENANCE, SIGNATURE, SBOM)
INDEX_ASSETS = (PROVENANCE, SIGNATURE)


def release_files(version: str) -> list[tuple[str, str]]:
    """Returns every asset of a published release, in the release's order.

    Args:
        version: The version, X.Y.Z.

    Returns:
        The name and the title of each asset, in this order:
        - those of the image index;
        - those of each platform image;
        - those of the penumbra image;
        - penumbra's wheel.
    """
    images: list[tuple[str | None, tuple[Asset, ...]]] = [
        (None, INDEX_ASSETS),
        *((arch, ASSETS) for arch in layer_image.ARCHES),
    ]
    return [
        *(
            (asset.name(version, arch), asset.title(arch))
            for arch, assets in images
            for asset in assets
        ),
        *(
            (asset.name(version, None, PENUMBRA), asset.title(None, PENUMBRA))
            for asset in ASSETS
        ),
        (penumbra.wheel_name(version), WHEEL_TITLE),
    ]


def provenance_subject(text: str) -> tuple[str, str]:
    """Returns the image that a build provenance asset attests.

    Args:
        text: The asset, which provenance_errors accepts.

    Returns:
        Two strings: the name of its in-toto statement's subject, which is
        the image's repository, and the digest of the subject's manifest,
        sha256:<hex>.

    Raises:
        github.StepError: The statement has no single subject with a SHA-256
            digest.
    """
    bundle = json.loads(text.splitlines()[0])
    statement = json.loads(base64.b64decode(bundle["dsseEnvelope"]["payload"]))
    subjects = statement.get("subject")
    if not isinstance(subjects, list) or len(subjects) != 1:
        raise github.StepError("the provenance has no single subject")
    name = subjects[0].get("name")
    digest = subjects[0].get("digest", {}).get("sha256")
    if not isinstance(name, str) or not isinstance(digest, str):
        raise github.StepError("the provenance's subject has no sha256 digest")
    return name, f"sha256:{digest}"


def changelog_notes(changelog: str, version: str) -> str:
    """Returns the body of a version's section of a changelog.

    Args:
        changelog: The text of CHANGELOG.md.
        version: The version, X.Y.Z.

    Returns:
        The lines between the section's ``## [X.Y.Z] - YYYY-MM-DD`` heading
        and the next ``## `` heading, without the blank lines around them.
        An empty string when the section is missing or empty.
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
        argv: The arguments without the program name:
            - the directory;
            - for a platform image, ``--arch ARCH`` and ``--sbom FILE``;
            - for the penumbra image, ``--penumbra`` and ``--sbom FILE``;
            - when publishing, ``--provenance FILE`` and ``--signature
              FILE``, which are all that the image index has.

    Returns:
        The process exit status: 0 when every given file is an asset of its
        kind and is written with the notes, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("dir", metavar="DIR", help="the directory to write")
    parser.add_argument(
        "--arch",
        choices=layer_image.ARCHES,
        help="the architecture of the platform image; none for the index",
    )
    parser.add_argument(
        "--penumbra",
        action="store_true",
        help="the assets of the penumbra image",
    )
    for asset in ASSETS:
        parser.add_argument(
            f"--{asset.option}", metavar="FILE", help=f"the {asset.label}"
        )
    args = parser.parse_args(argv)
    arch = args.arch
    sources = {
        asset: getattr(args, asset.option)
        for asset in ASSETS
        if getattr(args, asset.option)
    }
    image = PENUMBRA if args.penumbra else UMBRA
    if args.penumbra and (arch or SBOM not in sources):
        parser.error("the penumbra image needs its --sbom, and no --arch")
    if (PROVENANCE in sources) != (SIGNATURE in sources):
        parser.error("give both --provenance and --signature, or neither")
    if arch and SBOM not in sources:
        parser.error("a platform image needs its --sbom")
    if not arch and not args.penumbra and set(sources) != set(INDEX_ASSETS):
        parser.error(
            "the image index has --provenance and --signature, and no --sbom"
        )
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
        target = directory / asset.name(version, arch, image)
        shutil.copyfile(source, target)
        print(f"{target}: the {asset.title(arch, image)}", flush=True)
    (directory / NOTES).write_text(notes + "\n", encoding="utf-8")
    print(f"{directory / NOTES}: the release notes of {version}", flush=True)
    return 0
