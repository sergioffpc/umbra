# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The SPDX 2.3 SBOM of the penumbra image.

The SBOM describes the image. The image contains penumbra, the Python
packages that penumbra runs on, and the Ubuntu packages of its base.

- penumbra's version is the CMake project version, and its commit is HEAD.
  Its repository is the image's org.opencontainers.image.source label, as
  for umbra's image (forge.sbom).
- Each Python package is one that apps/penumbra/requirements.txt pins, by
  version and hash. The image installs those packages and nothing else.
- Each Ubuntu package is one that the image's dpkg status names as
  installed. It has the license that the Ubuntu table of
  third_party/versions.md declares, if any.

The output is deterministic, as umbra's SBOM is. The image's two platform
images hold the same packages, each of its own architecture. The SBOM reads
the platform image of the machine's architecture.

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

DPKG_STATUS = "var/lib/dpkg/status"
OS_RELEASE = "usr/lib/os-release"
# A pinned requirement: name==version.
PIN = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)==([^\s;\\]+)")


def requirements(text: str) -> list[tuple[str, str]]:
    """Returns the name and version of each package that a requirements file
    pins, in the file's order.
    """
    return [
        (match[1].lower(), match[2])
        for match in (PIN.match(line) for line in text.splitlines())
        if match
    ]


def dpkg_packages(text: str) -> list[sbom.DebPackage]:
    """Returns the installed packages of a dpkg status file, by name."""
    packages = []
    for stanza in text.split("\n\n"):
        fields = {}
        for line in stanza.splitlines():
            name, separator, value = line.partition(": ")
            if separator and not line.startswith(" "):
                fields[name] = value
        if fields.get("Status", "").endswith(" installed"):
            packages.append(
                sbom.DebPackage(
                    fields["Package"],
                    fields["Version"],
                    fields.get("Architecture", "all"),
                )
            )
    return sorted(packages, key=lambda deb: deb.name)


def document(
    image: str,
    config: dict[str, Any],
    files: dict[str, bytes],
    paths: frozenset[str],
) -> tuple[dict[str, Any], list[str]]:
    """Returns the SBOM of the penumbra image.

    Args:
        image: The image reference.
        config: The image's ``docker image inspect`` object.
        files: The dpkg status and the os-release file of the image, by
            path.
        paths: The absolute paths of the image's file system.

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
    if DPKG_STATUS not in files:
        raise github.StepError(f"the image has no /{DPKG_STATUS}")
    debs = dpkg_packages(files[DPKG_STATUS].decode("utf-8"))
    release_info = sbom.os_release(files.get(OS_RELEASE, b"").decode("utf-8"))
    version_id = release_info.get("VERSION_ID", "")
    if not version_id:
        errors.append(f"the image has no VERSION_ID in /{OS_RELEASE}")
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
    python = [
        sbom.package(
            sbom.spdx_id("PyPI", name),
            name,
            pinned_version,
            download=f"https://pypi.org/project/{name}/{pinned_version}/",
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
    return path in (DPKG_STATUS, OS_RELEASE)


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
        entries, files = release_image.export(args.image, wanted)
        paths = frozenset(f"/{path}" for path in entries)
        document_, errors = document(args.image, config, files, paths)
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
