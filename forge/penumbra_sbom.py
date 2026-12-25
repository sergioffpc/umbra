# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The SPDX 2.3 SBOM of the penumbra image.

An SBOM is the list of everything in an image (forge/sbom.py). This one
describes the penumbra image. The image contains penumbra, the Python
packages that penumbra runs on, and the Ubuntu packages of its base.

- penumbra's version is the CMake project version, and its commit is HEAD.
  Its repository is the image's org.opencontainers.image.source label, as
  for umbra's image.
- Each Python package is one that apps/penumbra/requirements.txt pins, by
  version and hash. The image installs those packages and nothing else. It has
  the license that the table of penumbra's packages in third_party/versions.md
  declares.
- Each Ubuntu package comes from Chisel's manifest in the image,
  /var/lib/chisel/manifest.wall, as for umbra's image. It has the license
  that the Ubuntu table of third_party/versions.md declares, if any.

The same image and commit always give the same SBOM, as for umbra's. The
image has two platform images, one per architecture. They hold the same
packages, each of its own architecture, so one SBOM does for both. The
command reads the platform image of the machine's architecture.

The command needs docker and git. It pulls the image when docker does not
have it.

Usage: python3 -m forge release --penumbra-sbom IMAGE FILE
"""

import argparse
from collections.abc import Sequence
import datetime
import json
import pathlib
import re
from typing import Any

from checks import git
from forge import github
from forge import penumbra
from forge import release
from forge import release_image
from forge import sbom
from forge import third_party

# A pinned requirement: name==version.
PIN = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)==([^\s;\\]+)")

# The section of third_party/versions.md that lists penumbra's packages.
PYTHON_SECTION = "## Python packages of penumbra"


def licenses() -> dict[str, str]:
    """Returns the license of each Python package that versions.md lists."""
    text = (git.REPO_ROOT / third_party.MANIFEST).read_text(encoding="utf-8")
    section = text.partition(PYTHON_SECTION)[2].partition("\n## ")[0]
    rows = (line.split("|")[1:-1] for line in section.splitlines())
    return {
        cells[0].strip(): third_party.cell(cells[2])
        for cells in rows
        if len(cells) == 3 and "`" in cells[2]
    }


def requirements(text: str) -> list[tuple[str, str]]:
    """Returns the name and version of each package that a requirements file
    pins, in the file's order.
    """
    return [
        (match[1].lower(), match[2])
        for match in (PIN.match(line) for line in text.splitlines())
        if match
    ]


def document(
    image: str, config: dict[str, Any], files: dict[str, bytes]
) -> tuple[dict[str, Any], list[str]]:
    """Returns the SBOM of the penumbra image.

    Args:
        image: The image reference.
        config: The image's ``docker image inspect`` object.
        files: Chisel's manifest and the os-release file of the image, by
            path.

    Returns:
        The SPDX document, and the errors.
    """
    errors = []
    source = (config.get("Config", {}).get("Labels") or {}).get(
        sbom.SOURCE_LABEL
    )
    if not source:
        errors.append(f"the image has no {sbom.SOURCE_LABEL} label")
        source = sbom.NOASSERTION
    if sbom.MANIFEST not in files:
        raise github.StepError(f"the image has no /{sbom.MANIFEST}")
    debs, paths = sbom.read_chisel_manifest(files[sbom.MANIFEST])
    release_info = sbom.os_release(
        files.get(sbom.OS_RELEASE, b"").decode("utf-8")
    )
    version_id = release_info.get("VERSION_ID", "")
    if not version_id:
        errors.append(f"the image has no VERSION_ID in /{sbom.OS_RELEASE}")
    cmake_lists = (git.REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = release.project_version(cmake_lists)
    commit = git.run("rev-parse", "HEAD").strip()
    timestamp = int(git.run("log", "-1", "--format=%ct", "HEAD"))
    created = datetime.datetime.fromtimestamp(timestamp, datetime.UTC)
    repository = sbom.image_repository(image)
    image_package = sbom.package("SPDXRef-Image", repository, version)
    image_package["primaryPackagePurpose"] = "CONTAINER"
    penumbra_package = sbom.package(
        "SPDXRef-Package-penumbra",
        "penumbra",
        version,
        download=f"git+{source}.git@{commit}",
        license_="Apache-2.0",
        purl=sbom.purl_of_repository(source, f"v{version}"),
        comment=f"Commit {commit}, installed from its wheel.",
    )
    penumbra_package["supplier"] = "Organization: The Umbra Authors"
    penumbra_package["primaryPackagePurpose"] = "APPLICATION"
    pinned = requirements(penumbra.REQUIREMENTS.read_text(encoding="utf-8"))
    declared = licenses()
    errors += [
        f"{third_party.MANIFEST} has no license of the package {name}"
        for name, _ in pinned
        if name not in declared
    ]
    python = [
        sbom.package(
            sbom.spdx_id("PyPI", name),
            name,
            pinned_version,
            download=f"https://pypi.org/project/{name}/{pinned_version}/",
            license_=declared.get(name, sbom.NOASSERTION),
            purl=f"pkg:pypi/{name}@{pinned_version}",
        )
        for name, pinned_version in pinned
    ]
    ubuntu = sbom.deb_packages(debs, paths, f"ubuntu-{version_id}")
    relationships = [
        ("SPDXRef-DOCUMENT", "DESCRIBES", "SPDXRef-Image"),
        ("SPDXRef-Image", "CONTAINS", "SPDXRef-Package-penumbra"),
        *(("SPDXRef-Image", "CONTAINS", deb["SPDXID"]) for deb in ubuntu),
        *(
            ("SPDXRef-Package-penumbra", "DEPENDS_ON", package["SPDXID"])
            for package in python
        ),
    ]
    image_id = str(config.get("Id", "")).removeprefix("sha256:")
    result = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"{repository}:{version}",
        "documentNamespace": f"{source}/sbom/penumbra/{version}/{image_id}",
        "comment": (
            "The Python packages are those apps/penumbra/requirements.txt"
            " pins by hash; the copyright and license of each Ubuntu package"
            " are in /usr/share/doc/<package>/copyright."
        ),
        "creationInfo": {
            "created": created.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "creators": [
                "Organization: The Umbra Authors",
                "Tool: forge-sbom",
            ],
        },
        "packages": sorted(
            [image_package, penumbra_package, *python, *ubuntu],
            key=lambda spdx: spdx["SPDXID"],
        ),
        "relationships": [
            {
                "spdxElementId": element,
                "relationshipType": kind,
                "relatedSpdxElement": related,
            }
            for element, kind, related in sorted(relationships)
        ],
    }
    return result, errors


def wanted(path: str) -> bool:
    """Returns whether the SBOM reads the image's file at a path."""
    return path in (sbom.MANIFEST, sbom.OS_RELEASE)


def main(argv: Sequence[str] | None = None) -> int:
    """Writes the SBOM of the penumbra image.

    Args:
        argv: The arguments without the program name: the image and the
            file to write.

    Returns:
        The process exit status: 0 when the SBOM is written, 1 otherwise.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("image", help="the image, in docker or its registry")
    parser.add_argument("output", metavar="FILE", help="the SBOM to write")
    args = parser.parse_args(argv)
    try:
        release_image.ensure_local(args.image)
        config = json.loads(
            release_image.docker(
                "image", "inspect", "--format", "{{json .}}", args.image
            )
        )
        _, files = release_image.export(args.image, wanted)
        document_, errors = document(args.image, config, files)
    except github.StepError as error:
        github.error(str(error))
        return 1
    for message in errors:
        github.error(message)
    if errors:
        return 1
    pathlib.Path(args.output).write_text(
        json.dumps(document_, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )
    count = len(document_["packages"])
    print(f"{args.output}: {count} packages", flush=True)
    return 0
