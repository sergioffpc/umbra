# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Reports the pinned toolchain downloads that have a newer upstream release.

Some of umbra's tools are not built from source. docker/toolchain.Dockerfile
downloads them as archives, and pins each by version and SHA-256: the build
takes that version, and refuses an archive whose bytes differ. A pinned
version never moves by itself. So somebody must learn when a newer one is
out, and this command says so.

The downloads (``DOWNLOADS``):

- the NVIDIA stack: CUDA, its components, CCCL, the cuRAND headers, the
  OptiX headers and the OptiX Toolkit;
- ISPC;
- the toolchain image's prebuilt tools.

The Dockerfile ``ARG`` of a download, a named value at the top of a build
step, is the one place that holds its pinned version. The command compares
that version with the newest stable release upstream, at the project that
makes it:

- GitHub releases, or tags for a repository that publishes no releases. The
  newest is the highest version. Drafts and pre-releases are left out. So is
  every tag not shaped like the pinned version, such as ``v2.0.0-rc.1``,
  ``stable`` or ``trunk-artifacts``. A tag of the same shape has the same
  count of dot-separated numbers after the prefix. With 1.7.12 pinned and
  the prefix v, v1.8.0 has the shape, and v1.8 has not.
- NVIDIA's CUDA redist site, which holds the archives of CUDA. The newest
  ``redistrib_<version>.json`` of its index is the newest CUDA release. That
  file gives the version of each component in the release.

The command only reports, and bumps nothing. To bump a download is to move
its pin to a newer version. A maintainer does it by hand: the version and
every architecture's SHA-256 in the Dockerfile, together with its row of
third_party/versions.md. Then the maintainer runs the deps workflow on the
branch (docs/maintaining.md, "Third-party dependencies").

CUDA and OptiX need the most care:

- A newer CUDA needs a newer minimum NVIDIA driver on every GPU host.
- An OptiX SDK has a minimum driver of its own.
- CI has no GPU, so a green pull request proves only that the GPU module
  compiles.

The report names OptiX's minimum driver, read from its release notes. It
links CUDA's minimum driver, which NVIDIA publishes only as a table.

The command prints a line per download. It exits 0 whether or not a download
is behind. It exits 1 when a download cannot be checked, such as when an
upstream cannot be read or a version is not pinned.

With --issue-label, the command also keeps one issue of the repository,
titled ``TITLE``:

- It opens the issue with that label when a download is behind.
- It replaces the issue's body on later runs.
- It closes the issue once every download is current.

The command reads GitHub through gh, authenticated with ``GH_TOKEN``
(``gh auth login`` by hand). It reads NVIDIA's site over HTTPS.

Usage: python3 -m forge deps --check-downloads [--issue-label NAME]
"""

import argparse
from collections.abc import Callable, Mapping, Sequence
import dataclasses
import functools
import json
import re
import urllib.error
import urllib.request

from checks import git
from forge import bump_submodules
from forge import github

# The prefix of the URLs of GitHub's REST API that gh reads.
GITHUB_API = "https://api.github.com/"
# The directory of NVIDIA's CUDA redist archives and their manifests.
REDIST = "https://developer.download.nvidia.com/compute/cuda/redist/"
# CUDA's release notes, those of the newest release.
CUDA_NOTES = (
    "https://docs.nvidia.com/cuda/cuda-toolkit-release-notes/index.html"
)
# Their table of the minimum driver of each CUDA release.
CUDA_DRIVERS = f"{CUDA_NOTES}#cuda-driver"
# The title of the report issue. No other issue of the dependencies label
# carries it, since the vulnerability scan reports to code scanning instead.
TITLE = "Newer toolchain downloads available"
# How long a request to NVIDIA's site may take, in seconds.
TIMEOUT = 60

# Returns the text of a URL's response. Raises LookupFailed when it cannot.
Fetch = Callable[[str], str]


class LookupFailed(Exception):
    """An upstream cannot be read."""


def parse_version(text: str) -> tuple[int, ...] | None:
    """Returns a version of dot-separated numbers as numbers.

    Returns:
        The numbers, or None when text is not only numbers and dots.
    """
    if not re.fullmatch(r"[0-9]+(\.[0-9]+)*", text):
        return None
    return tuple(int(part) for part in text.split("."))


@dataclasses.dataclass(frozen=True)
class Release:
    """An upstream release.

    Attributes:
        version: Its version, written as the Dockerfile pins it.
        notes: The URL of its release notes.
        driver: The minimum NVIDIA driver it needs, or a link to the page
            that gives it; empty when it needs none.
    """

    version: str
    notes: str
    driver: str = ""


def newest_shaped(
    candidates: Sequence[tuple[str, Release]], prefix: str, pinned: str
) -> Release | None:
    """Returns the newest release whose tag has the pinned version's shape.

    A tag of that shape is the prefix, then as many dot-separated numbers as
    the pinned version has.

    Args:
        candidates: Each stable release's tag and the release, with an empty
            version.
        prefix: What the tags put before the version.
        pinned: The pinned version.
    """
    shape = len(parse_version(pinned) or ())
    shaped = []
    for tag, release in candidates:
        if not tag.startswith(prefix):
            continue
        text = tag[len(prefix) :]
        version = parse_version(text)
        if version is not None and len(version) == shape:
            shaped.append((version, dataclasses.replace(release, version=text)))
    return max(shaped, key=lambda item: item[0])[1] if shaped else None


def optix_driver(notes: str) -> str:
    """Returns the minimum driver that OptiX's release notes name.

    The notes say it in words, such as "requires a R590 driver or later" or
    "Requires NVIDIA 530.41 driver or newer".

    Returns:
        The driver, such as ``R590``; empty when the notes name none.
    """
    match = re.search(
        r"requires\s+(?:an?\s+)?(?:NVIDIA\s+)?(R?[0-9]+(?:\.[0-9]+)?)\s+driver",
        notes,
        flags=re.IGNORECASE,
    )
    return match.group(1) if match else ""


@dataclasses.dataclass(frozen=True)
class GitHubReleases:
    """Versions that are a GitHub repository's releases.

    Attributes:
        repository: The repository, ``owner/name``.
        prefix: What its tags put before the version.
        driver: Whether the release notes name a minimum NVIDIA driver, as
            OptiX's do.
    """

    repository: str
    prefix: str = "v"
    driver: bool = False

    def newest(self, pinned: str, fetch: Fetch) -> Release | None:
        """Returns the newest stable release shaped like the pinned
        version, or None when there is none."""
        releases = json.loads(
            fetch(f"{GITHUB_API}repos/{self.repository}/releases?per_page=100")
        )
        candidates = [
            (
                release["tag_name"],
                Release(
                    "",
                    release["html_url"],
                    optix_driver(release["body"] or "") if self.driver else "",
                ),
            )
            for release in releases
            if not release["draft"] and not release["prerelease"]
        ]
        return newest_shaped(candidates, self.prefix, pinned)


@dataclasses.dataclass(frozen=True)
class GitHubTags:
    """Versions that are a GitHub repository's tags, for one that
    publishes no releases.

    Attributes:
        repository: The repository, ``owner/name``.
        prefix: What its tags put before the version.
    """

    repository: str
    prefix: str = "v"

    def newest(self, pinned: str, fetch: Fetch) -> Release | None:
        """Returns the newest tag shaped like the pinned version, or None
        when there is none."""
        tags = json.loads(
            fetch(f"{GITHUB_API}repos/{self.repository}/tags?per_page=100")
        )
        tree = f"https://github.com/{self.repository}/tree"
        candidates = [
            (name, Release("", f"{tree}/{name}"))
            for name in (tag["name"] for tag in tags)
        ]
        return newest_shaped(candidates, self.prefix, pinned)


@dataclasses.dataclass(frozen=True)
class CudaRedist:
    """Versions of NVIDIA's CUDA redist archives.

    Attributes:
        component: The component's key in the manifests, such as
            ``cuda_nvcc``; empty for the CUDA release itself.
    """

    component: str = ""

    def newest(self, pinned: str, fetch: Fetch) -> Release | None:
        """Returns the component in the newest CUDA release, or that release.

        Returns None when the site lists no release, or when the newest
        release lacks the component.
        """
        del pinned  # Every manifest is a release, so none is left out.
        labels = re.findall(r"redistrib_([0-9.]+)\.json", fetch(REDIST))
        versions = [
            (version, label)
            for label in labels
            if (version := parse_version(label)) is not None
        ]
        if not versions:
            return None
        label = max(versions)[1]
        if not self.component:
            return Release(label, CUDA_NOTES, CUDA_DRIVERS)
        manifest = json.loads(fetch(f"{REDIST}redistrib_{label}.json"))
        entry = manifest.get(self.component)
        if not isinstance(entry, dict) or "version" not in entry:
            return None
        return Release(entry["version"], CUDA_NOTES)


@dataclasses.dataclass(frozen=True)
class Download:
    """A download that a Dockerfile pins by version.

    Attributes:
        name: Its name in the report.
        dockerfile: The Dockerfile that pins it, relative to the repository
            root.
        arg: The ``ARG`` that holds its version.
        source: Where its upstream versions are listed.
    """

    name: str
    dockerfile: str
    arg: str
    source: GitHubReleases | GitHubTags | CudaRedist


TOOLCHAIN = "docker/toolchain.Dockerfile"
DOWNLOADS = (
    Download("CUDA", TOOLCHAIN, "CUDA_VERSION", CudaRedist()),
    *(
        Download(name, TOOLCHAIN, arg, CudaRedist(component))
        for name, arg, component in (
            ("nvcc", "CUDA_NVCC_VERSION", "cuda_nvcc"),
            ("crt", "CUDA_CRT_VERSION", "cuda_crt"),
            ("libnvvm", "LIBNVVM_VERSION", "libnvvm"),
            ("cudart", "CUDA_CUDART_VERSION", "cuda_cudart"),
            ("cuobjdump", "CUDA_CUOBJDUMP_VERSION", "cuda_cuobjdump"),
            ("nvdisasm", "CUDA_NVDISASM_VERSION", "cuda_nvdisasm"),
            (
                "compute-sanitizer",
                "CUDA_SANITIZER_API_VERSION",
                "cuda_sanitizer_api",
            ),
            ("cuda-gdb", "CUDA_GDB_VERSION", "cuda_gdb"),
            ("cuRAND headers", "LIBCURAND_VERSION", "libcurand"),
            ("CCCL", "CCCL_VERSION", "cccl"),
        )
    ),
    Download(
        "OptiX headers",
        TOOLCHAIN,
        "OPTIX_VERSION",
        GitHubReleases("NVIDIA/optix-dev", driver=True),
    ),
    Download(
        "OptiX Toolkit",
        TOOLCHAIN,
        "OPTIX_TOOLKIT_VERSION",
        GitHubReleases("NVIDIA/optix-toolkit"),
    ),
    Download("ISPC", TOOLCHAIN, "ISPC_VERSION", GitHubReleases("ispc/ispc")),
    Download(
        "git-cliff",
        TOOLCHAIN,
        "GIT_CLIFF_VERSION",
        GitHubReleases("orhun/git-cliff"),
    ),
    Download(
        "git-flow-next",
        TOOLCHAIN,
        "GIT_FLOW_NEXT_VERSION",
        GitHubReleases("gittower/git-flow-next"),
    ),
    Download(
        "actionlint",
        TOOLCHAIN,
        "ACTIONLINT_VERSION",
        GitHubReleases("rhysd/actionlint"),
    ),
    Download(
        "ShellCheck",
        TOOLCHAIN,
        "SHELLCHECK_VERSION",
        GitHubReleases("koalaman/shellcheck"),
    ),
    Download(
        "scc",
        TOOLCHAIN,
        "SCC_VERSION",
        GitHubReleases("boyter/scc"),
    ),
    Download(
        "ctcache",
        TOOLCHAIN,
        "CTCACHE_VERSION",
        GitHubTags("matus-chochlik/ctcache", prefix=""),
    ),
)


@dataclasses.dataclass(frozen=True)
class Result:
    """What the check found for one download.

    Attributes:
        download: The download.
        pinned: The version its Dockerfile pins; empty when it pins none.
        newest: The newest upstream release's version; empty when unknown.
        notes: The URL of that release's notes.
        driver: The minimum NVIDIA driver it needs, or a link to the page
            that gives it; empty when it needs none.
        error: Why the download cannot be checked; empty when it can.
    """

    download: Download
    pinned: str
    newest: str = ""
    notes: str = ""
    driver: str = ""
    error: str = ""

    @property
    def behind(self) -> bool:
        """Whether upstream has a newer release than the pinned one."""
        newest = parse_version(self.newest)
        pinned = parse_version(self.pinned)
        return bool(newest and pinned and newest > pinned)


def pinned_version(dockerfile: str, arg: str) -> str:
    """Returns the default value of a Dockerfile's ``ARG``, or empty.

    The value is empty when the ``ARG`` has no default.
    """
    match = re.search(
        rf"^ARG {re.escape(arg)}=(\S+)$", dockerfile, flags=re.MULTILINE
    )
    return match.group(1) if match else ""


def check_one(download: Download, dockerfile: str, fetch: Fetch) -> Result:
    """Compares a download's pinned version with upstream's newest."""
    pinned = pinned_version(dockerfile, download.arg)
    if not parse_version(pinned):
        return Result(
            download,
            pinned,
            error=f"{download.dockerfile} pins no version in ARG"
            f" {download.arg}",
        )
    try:
        release = download.source.newest(pinned, fetch)
    except LookupFailed as failure:
        return Result(download, pinned, error=str(failure))
    except (ValueError, KeyError, TypeError) as failure:
        # json.JSONDecodeError is a ValueError. Upstream answered, but not
        # with what the check reads.
        return Result(
            download, pinned, error=f"unexpected upstream answer: {failure!r}"
        )
    if release is None:
        return Result(download, pinned, error="no stable release upstream")
    return Result(
        download, pinned, release.version, release.notes, release.driver
    )


def check(
    downloads: Sequence[Download],
    dockerfiles: Mapping[str, str],
    fetch: Fetch,
) -> list[Result]:
    """Compares each download's pinned version with upstream's newest.

    Args:
        downloads: The downloads.
        dockerfiles: The text of each of their Dockerfiles, by path.
        fetch: Returns the text of a URL's response.

    Returns:
        A result per download, in order.
    """
    return [
        check_one(download, dockerfiles[download.dockerfile], fetch)
        for download in downloads
    ]


def line(result: Result) -> str:
    """Returns the line that the command prints for a result."""
    name = f"{result.download.name} ({result.download.arg})"
    if result.error:
        pinned = result.pinned or "no version"
        return f"{name}: {pinned}, cannot check: {result.error}"
    if result.behind:
        driver = f", minimum driver {result.driver}" if result.driver else ""
        return (
            f"{name}: {result.pinned}, newest {result.newest}"
            f" ({result.notes}{driver})"
        )
    return f"{name}: {result.pinned}, newest {result.newest}, current"


def issue_body(results: Sequence[Result]) -> str:
    """Returns the body of the report issue.

    The body lists the downloads behind, and those that cannot be checked.
    """
    behind = [result for result in results if result.behind]
    failed = [result for result in results if result.error]
    rows = "".join(
        f"| {r.download.name} | `{r.download.dockerfile}` `{r.download.arg}`"
        f" | {r.pinned} | {r.newest} | [notes]({r.notes}) |"
        f" {driver_cell(r.driver)} |\n"
        for r in behind
    )
    body = (
        "`python3 -m forge deps --check-downloads` found pinned downloads with"
        " a newer stable release upstream.\n\n"
        "| Download | Pinned in | Pinned | Newest | Release notes"
        " | Minimum driver |\n"
        "|---|---|---|---|---|---|\n"
        f"{rows}\n"
        "Each is bumped by hand: its version and every architecture's"
        " SHA-256 in its Dockerfile, with its row of"
        " `third_party/versions.md`, then the deps workflow is run on the"
        " branch (see Third-party dependencies in docs/maintaining.md).\n\n"
        "A newer CUDA or OptiX is a deliberate decision: it raises the minimum"
        " NVIDIA driver of every GPU host, and CI has no GPU, so a green pull"
        " request proves only that the GPU module compiles.\n"
    )
    if failed:
        body += "\nNot checked:\n\n" + "".join(
            f"- {r.download.name}: {r.error}\n" for r in failed
        )
    return body


def driver_cell(driver: str) -> str:
    """Returns a minimum driver as a table cell: a link stays a link."""
    if driver.startswith("https://"):
        return f"[table]({driver})"
    return driver


def report_issue(
    repository: str, label: str, results: Sequence[Result]
) -> None:
    """Opens, updates or closes the report issue.

    - A download is behind, and no issue of the title is open: the function
      opens one.
    - A download is behind, and the issue is open: the function replaces its
      body.
    - No download is behind, and every download is checked: the function
      closes the issue.
    - Otherwise the function leaves the issue alone.
    """
    listed = json.loads(
        github.gh(
            "issue",
            "list",
            "--repo",
            repository,
            "--state",
            "open",
            "--label",
            label,
            "--limit",
            "100",
            "--json",
            "number,title",
        )
    )
    number = next(
        (str(issue["number"]) for issue in listed if issue["title"] == TITLE),
        "",
    )
    if any(result.behind for result in results):
        body = issue_body(results)
        if number:
            github.gh(
                "issue",
                "edit",
                number,
                "--repo",
                repository,
                "--body-file",
                "-",
                stdin=body,
            )
            print(f"Updated issue #{number}.")
            return
        bump_submodules.ensure_label(repository, label)
        print(
            github.gh(
                "issue",
                "create",
                "--repo",
                repository,
                "--title",
                TITLE,
                "--label",
                label,
                "--body-file",
                "-",
                stdin=body,
            ),
            end="",
        )
        return
    if number and not any(result.error for result in results):
        github.gh(
            "issue",
            "close",
            number,
            "--repo",
            repository,
            "--comment",
            "Every pinned download is the newest stable release upstream.",
        )
        print(f"Closed issue #{number}.")


def fetch_upstream(url: str) -> str:
    """Returns the text of a URL's response.

    The function reads GitHub's API through gh, and other sites over HTTPS.

    Raises:
        LookupFailed: The URL cannot be read.
    """
    if url.startswith(GITHUB_API):
        try:
            return github.gh("api", url.removeprefix(GITHUB_API))
        except github.StepError as failure:
            raise LookupFailed(f"{url}: {failure}") from failure
    try:
        with urllib.request.urlopen(url, timeout=TIMEOUT) as response:
            return response.read().decode("utf-8")
    except (urllib.error.URLError, OSError, UnicodeError) as failure:
        raise LookupFailed(f"{url}: {failure}") from failure


def main(argv: Sequence[str] | None = None) -> int:
    """Checks the downloads, and keeps the report issue if asked.

    Args:
        argv: The arguments without the program name: ``[--issue-label
            NAME]``.

    Returns:
        The process exit status: 0 when every download is checked, behind
        or not; 1 when one cannot be.

    Raises:
        StepError: gh fails to keep the issue, or GITHUB_REPOSITORY is unset
            with --issue-label.
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--issue-label",
        metavar="NAME",
        help="keep the report issue, labelled NAME",
    )
    args = parser.parse_args(argv)
    dockerfiles = {
        path: (git.REPO_ROOT / path).read_text(encoding="utf-8")
        for path in {download.dockerfile for download in DOWNLOADS}
    }
    results = check(DOWNLOADS, dockerfiles, functools.cache(fetch_upstream))
    for result in results:
        print(line(result))
        if result.error:
            github.error(
                f"{result.download.name}: {result.error}",
                file=result.download.dockerfile,
            )
    if args.issue_label:
        report_issue(
            github.variable("GITHUB_REPOSITORY"), args.issue_label, results
        )
    return 1 if any(result.error for result in results) else 0
