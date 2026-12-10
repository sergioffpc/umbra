# Maintaining Umbra

What maintaining the repository takes beyond
[CONTRIBUTING.md](../CONTRIBUTING.md), which every contributor reads: how
CI's jobs and caches are arranged, how the third-party dependencies and the
images are kept, and how a release is versioned and published.

## Contents

- [Continuous integration](#continuous-integration)
- [Third-party dependencies](#third-party-dependencies)
- [Versioning and releases](#versioning-and-releases)

## Continuous integration

CI runs through forge too: every step of the workflows that runs a command
is one forge command, apart from trusting the checkout, zeroing and showing
ccache's statistics, pushing an image, reporting a read-only token and the
scans of the vulnerabilities workflow, which the scanners' own actions run.
A step that checks an image runs the forge command inside it, with
`docker run` on a read-only mount of the checkout and `python3 -B`, so that
nothing is written there. The build jobs run
`check --preset` with `debug`, `release`, `asan`, `tsan` and `rtsan`, with
`--junit`, then `audit` on their build tree, and when the tests fail,
`check --summary` and the JUnit report as an artifact; `coverage` runs
`coverage`, then `coverage --summary`; `bench` runs `bench --suite smoke`,
`bench --suite quick`, `bench --baseline` and `bench --compare`; `lint` runs
`lint --json`, which checks the formatting too, and `lint --only modules`,
and when the lint fails, `lint --summary` and the records as an artifact;
`penumbra` runs `check --penumbra`; the
other jobs run the commands
that check what CI checks, such as `deps --pin`, `deps --third-party`,
`lint --only descriptions`, `ci --gate` and `release --image`; the
build jobs and the `caches` job and workflow keep the compiler caches with
`ci --trim-ccache`, `ci --prune-caches` and `ci --drop-caches`.

The build and sanitizer jobs, `lint` and `release-image` run once per
architecture, as a matrix over an amd64 runner (`ubuntu-26.04`) and an
arm64 runner (`ubuntu-26.04-arm`), each in the deps image of its
architecture, natively
([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md)): each is
named after its job and its architecture, such as `build-debug (amd64)`
and `build-debug (arm64)`. A pull request runs the build and sanitizer jobs
and `lint` on amd64 only, and `build-release` not at all; every push to
`develop`, and every dispatched run, runs them all on both architectures.
`release-image` runs only for a release or hotfix branch, on its pull
request into `main` and on a run dispatched on it, always on both
architectures (see [Versioning and releases](#versioning-and-releases)). A
failure only arm64 or the release build catches shows on `develop` and is
fixed with a `bugfix/` pull request. The architecture-dependent code is
written and tested once, so such failures grow rarer, and the pre-push hook
builds and tests the debug preset on the developer's machine, which is
arm64 for the maintainer.
`audit` checks the GPU module on both
architectures. `lint` runs on both, on `develop`, so that the code only arm64
compiles, such as its CPU check, is linted too; each architecture keeps its
own clang-tidy cache, and only amd64 checks the target graph, which is
the same on arm64. `conventions` and the other jobs run on amd64 only.

Every job of the workflows sets `timeout-minutes`, its usual duration (a
cold compiler cache included) with margin, so that a hang ends the job
instead of holding the runner for GitHub's default of six hours; a hung
test ends sooner, at its own time limit (see [Testing
policy](../CONTRIBUTING.md#testing-policy)). A job that calls a reusable workflow cannot set
one: the OSV-Scanner job of the vulnerabilities workflow is the exception.

The rulesets of `develop` and `main` require `gate` in place of those
jobs and of lint: a matrix job that a pull request does not need is reported
under its unexpanded name, such as `build-debug (${{ matrix.arch }})` or
`lint (${{ matrix.arch }})` on a pull request that changes only
documentation, so a ruleset that named `build-debug (amd64)` or
`lint (amd64)` would wait on it forever. `gate` runs on
every pull request, after `changes`, `image`, the build and sanitizer
jobs, `lint` and `penumbra`, whatever they did, and `python3 -m forge ci --gate` passes when each passed
or was skipped and fails when one failed or was cancelled.

Each build job keeps its preset's ccache between runs, with
`actions/cache`, under its architecture and the image it ran in: a run
starts from the latest cache of its branch, or else of the branch it merges
into, and saves its own even when it fails, with `ccache --show-stats` in
its log. A push to `develop` saves the cache that the pull requests start
from. GitHub keeps 10 GB of caches per repository and evicts the least
recently used beyond that, `develop`'s among them, so each ref keeps one
ccache per preset and architecture, the size of one build
(`forge/ci_caches.py`):

- After a successful build, `ci --trim-ccache` evicts every entry the build
  did not use: ccache touches an entry on each hit, and the job zeroes the
  statistics just before the build. Without it each cache would be the one
  before plus this run's misses, growing to `CCACHE_MAXSIZE` (500 MB), which
  stays only as a ceiling. A failed build saves its cache untrimmed.
- The `caches` job, after the build jobs, runs `ci --prune-caches`: for
  each job that passed, it deletes the older ccaches of its preset and
  architecture on the run's ref, whatever image their keys name. It alone
  has `actions: write`. A failed job deletes nothing, so the last good cache
  stays until the next successful run. A fork's or Dependabot's pull request
  has a read-only token and skips it.
- When a pull request closes, merged or not, the `caches` workflow runs
  `ci --drop-caches`, which deletes every cache of its merge ref
  (`refs/pull/<n>/merge`), since only that pull request restores them.

`develop` then holds eleven ccaches, five presets on two architectures and
the coverage job's on amd64, about 1 GB in all, and a pull request four
(debug, asan, tsan and rtsan on amd64), about a third of that, beside clang-tidy's.

A pull request runs only the jobs its changes need, by the kinds of files it
changes (`forge/changes.py`):

| Changes | Jobs beyond `conventions`, `third-party` and `descriptions` |
| --- | --- |
| Documentation only: Markdown files and `docs/` | none |
| Python of `forge/`, `checks/` and `.githooks/`, the clang-query rules, workflows other than `ci.yml` | `lint` |
| penumbra: `apps/penumbra/` and `forge/penumbra.py` | `lint` and `penumbra` |
| Anything else: the C++ code and what builds it, `ci.yml`, and the Python the build jobs run (forge's command line, the audits, the module check and the compiler caches' upkeep, with every module they import) | `build-debug`, `sanitize-address`, `sanitize-thread`, `sanitize-realtime` and `lint`, on amd64 |

`sanitize-realtime`, the RTSan build, runs on pull requests too, and `gate`
needs it: a C++ change may make a nonblocking function block at run time,
which only this build sees. `coverage` is not a required check: it runs on
every push to `develop` and on dispatched runs, never on pull requests,
and fails only when the build or a test does: it writes the coverage per
module to the job's summary and keeps the HTML report as the
`coverage-report` artifact of the run. Nor is `bench`, which runs on the
same events (see [Benchmarks](../benchmarks/README.md)). A pull request that changes a
network parser, its fuzz targets or their build also runs the `fuzz`
workflow (see [Fuzz targets](../CONTRIBUTING.md#fuzz-targets)).

On a pull request, `lint` analyzes only what it changes: clang-tidy and the
clang-query rules the translation units its files affect, pylint every
Python file when it changes one, actionlint every workflow when it changes
one. It lints every file when the pull request changes what they all depend
on: a `CMakeLists.txt`, `cmake/`, `CMakePresets.json`, the image
(`docker/`, `.devcontainer/`, `third_party/`), a linter's configuration or
rules, or the scripts that select the files and run the linters. A push to `develop` or `main` runs every
job over every file.

## Third-party dependencies

- Dependencies are git submodules under `third_party/`, pinned to official
  release tags, never patched in-tree. Patches live in a dedicated directory
  and are applied at build time.
- The versions manifest, `third_party/versions.md`, lists the name, path,
  tag, commit and license of each submodule. Update its row in the same
  commit that moves a submodule. The CI `third-party` job checks that every
  submodule has a row, that the row's commit is the submodule commit and the
  commit its upstream tag points to, and that the license is on the
  allow-list.
- A new dependency arrives in its own `build(deps): add <dep>` pull request.
  When umbra installs its libraries, the table of components in
  `cmake/InstallRuntime.cmake` maps them to the dependency, whose license
  texts the install takes; a library the table does not cover stops the
  install.
- The NVIDIA development stack (CUDA, the OptiX headers) is not a
  submodule: it is prebuilt downloads, each pinned by version and SHA-256 in
  the `nvidia` stage of `docker/toolchain.Dockerfile`, and listed under
  "Proprietary build-time downloads" in `third_party/versions.md`. Nothing of
  it is compiled into umbra except the CUDA runtime, linked statically into
  `libumbra-gpu.so` as its license allows.
- The images the Dockerfiles build on are pinned by digest. The Ubuntu
  image is named in the `base` stage of `docker/toolchain.Dockerfile`, as
  `ubuntu:<release>@sha256:<digest>`, the digest of its multi-platform
  image index; the other stages, and the helper image of
  `python3 -m forge image --buildkit-cache`, start from it.
  `docker/penumbra.Dockerfile` names the same image, by the same digest.
  The deps and release Dockerfiles take the image they build on as two
  build arguments, its content-hash tag and the digest of its manifest
  (`TOOLCHAIN_IMAGE` and `TOOLCHAIN_SHA256`, `DEPS_IMAGE` and
  `DEPS_SHA256`), and pull it by the digest. The workflows resolve the
  digest from the registry: `python3 -m forge image --published` for the
  toolchain image, `python3 -m forge image --resolve` for the deps image the
  devcontainer pins by its tag.
- Updates arrive as weekly pull requests titled `build(deps): bump ...` and
  labeled `dependencies`, one per dependency:
  - GitHub Actions are updated by Dependabot.
  - The digest of the Ubuntu image is updated by Dependabot when Docker Hub
    republishes its tag. A new digest changes the toolchain image's inputs:
    run the deps workflow on the branch (see below). Moving to another Ubuntu
    release is a change of the tag by hand, which Dependabot does not
    propose.
  - Submodules are updated by the `submodules` workflow, which moves a
    submodule to its newest upstream release tag (tags shaped like the pinned
    one, so pre-releases are skipped) and updates its manifest row in the same
    commit, on a `feature/bump-<dep>-<tag>` branch. Dependabot is not used
    for submodules because it follows branch heads, not release tags.
  - The downloads that the Dockerfiles pin by version and SHA-256 (the
    NVIDIA stack: CUDA, its components, CCCL, the cuRAND and OptiX headers;
    ISPC; and the prebuilt tools: git-cliff, git-flow-next, actionlint,
    ShellCheck, ctcache, tev) get no pull request. The `submodules`
    workflow's weekly `downloads` job runs
    `python3 -m forge deps --check-downloads`, which reads each pinned
    version from its Dockerfile `ARG` and compares it with the newest stable
    release upstream: GitHub releases (tags for ctcache), and for CUDA the
    newest `redistrib_<version>.json` of NVIDIA's redist site. It keeps one
    issue, "Newer toolchain downloads available", labeled `dependencies`:
    opened when a download is behind, updated in place, closed once all are
    current. It lists each download's pinned and newest versions with the
    release notes, and the minimum driver of OptiX, or a link to CUDA's. Run
    it by hand to see the same report, without the issue. Bump a download by
    hand: its version and every architecture's SHA-256 in the Dockerfile
    (`sha256sum` of the downloaded archives), with its row of
    `third_party/versions.md`, then run the deps workflow on the branch. A
    newer CUDA or OptiX is a deliberate decision: it raises the minimum
    NVIDIA driver of every GPU host, and CI has no GPU, so a green pull
    request proves only that the GPU module compiles.
  - Pull requests opened by the workflow start no workflow runs. Run the
    deps workflow on the branch: it builds and pins the image, then
    dispatches CI on the branch (see below). The workflow needs the
    repository setting "Allow GitHub Actions to create and approve pull
    requests".
- Known vulnerabilities are looked for by the `vulnerabilities` workflow,
  every week and on demand; a pull request that changes what it ignores
  runs only the check of the ignores. OSV-Scanner checks each
  submodule's pinned commit against OSV.dev, and Grype the SBOM of the latest
  release's image of each architecture, its Ubuntu packages among it. The
  NVIDIA downloads are in no open database and are not scanned. A run does
  not fail on a finding: each is a code scanning alert in the Security tab,
  which closes once a run no longer reports it. Fix it by moving the
  dependency, or, once you have verified that umbra is not affected, ignore
  it in the scanner's configuration in
  `.github/vulnerabilities/` (`osv-scanner.toml`, or `grype.yaml`, written
  as JSON) with a reason that starts with the date of the check,
  `YYYY-MM-DD: `, and says why, and for OSV-Scanner an `ignoreUntil` when it
  is looked at again (an OSV-Scanner package ignored whole, in
  `[[PackageOverrides]]`, needs the same reason).
  `python3 -m forge deps --vulnerability-ignores`, a job
  of the workflow, fails on an entry without them.
- Dependency images are rebuilt by the deps workflow only when third-party,
  Docker or dependency build inputs change. Each is built twice, natively, on
  an amd64 and on an arm64 runner, each with its own build cache, and
  published as the manifest list of the two platform images.
- When the `umbra-deps` tag changes, the deps workflow commits the new pin in
  `.devcontainer/devcontainer.json` to the branch (GitHub signs that commit);
  pull it before pushing again. The CI `conventions` job fails while the pin
  is stale.
- A commit made by a workflow starts no workflow run, and CI for a push that
  changes an image input fails until the deps workflow publishes the image.
  So at the end of every run the deps workflow dispatches the ci workflow on
  the branch (`gh workflow run ci.yml --ref <branch>`), after committing the
  pin when it changed. Its jobs, with the same names as on a pull request,
  report on the branch's head, which heads the pull request.
  The dispatched `conventions` job checks the branch's open pull request
  (found with `gh pr list --head <branch>`), and only the image pin when
  there is none. Dispatch CI the same way whenever a branch's head has no CI
  run.
- Runs with a read-only token (Dependabot branches) build and verify the
  images but neither publish nor pin them, and branches pushed by another
  workflow do not trigger the deps workflow at all. Run it manually on such a
  branch: `gh workflow run deps.yml --ref <branch>`, or Actions, deps, Run
  workflow.

## Versioning and releases

Umbra follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html),
starting at 0.1.0. The version is declared in the CMake project.

| Change | Before 1.0.0 | From 1.0.0 |
| --- | --- | --- |
| Breaking change | minor | major |
| `feat` | minor | minor |
| `fix` | patch | patch |

The move to 1.0.0 is a deliberate, manual decision by the maintainers
(`git cliff --bump major`); git-cliff never makes it on its own.

git-cliff (configured in `cliff.toml`, installed in the devcontainer) computes
the next version from the Conventional Commits since the last `vX.Y.Z` tag and
drafts the changelog. Only `feat`, `fix`, `perf`, `revert` and breaking
commits reach the changelog, under ⚠ Breaking Changes, Added, Fixed,
Performance and Reverted.

To cut a release:

1. Run `git cliff --bumped-version` to compute the next version, `vX.Y.Z`.
2. Create `release/X.Y.Z` from `develop`.
3. Set the CMake project version to `X.Y.Z`
   (`project(umbra VERSION X.Y.Z ...)`), and penumbra's, which is umbra's
   (`__version__` in `apps/penumbra/penumbra/__init__.py`).
4. Run `git cliff --bump --unreleased --strip all` and paste the dated
   `## [X.Y.Z] - YYYY-MM-DD` section it drafts into
   [CHANGELOG.md](../CHANGELOG.md), right below `## [Unreleased]`, in
   [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) format. Edit the
   entries if they need it.
5. Open a pull request into `main`. The CI `release` job checks that the
   branch version equals the CMake project version and git-cliff's bumped
   version, that `vX.Y.Z` is not tagged yet, that the changelog has a dated
   section for it, and that every existing release tag is signed. The CI
   `release-image` jobs, one per architecture, each build the release image,
   `docker/umbra.Dockerfile`, natively, without publishing it, and
   `python3 -m forge release --image` checks that it runs as UID 65532, which
   owns `/work`, with no shell and no package manager, with the GPU module
   on both architectures, and runs
   `umbra version --build-options`, `umbra devices` and `umbra render` in
   it, without a GPU. Each job then writes what the GitHub Release can carry
   without publishing, its image's SBOM and the release notes, with
   `python3 -m forge release --assets`, and keeps them as the run's
   `release-assets-<arch>` artifact. Each job also builds penumbra's wheel
   (`python3 -m forge release --wheel`) and, from it, the penumbra image,
   `docker/penumbra.Dockerfile`; `python3 -m forge release --penumbra-image`
   checks that it runs as UID 65532 from `/var/lib/penumbra`, that penumbra
   is of the CMake project version, and that the engine, the agent and
   podman start in it, and `python3 -m forge release --penumbra-sbom`
   writes its SBOM, kept with the wheel among the assets.
6. Once CI passes, merge the pull request with **Create a merge commit**.
   Then create the signed annotated tag `vX.Y.Z` on that merge commit of
   `main` (`git tag -s`) and push the tag.
7. Fast-forward the branch to `main` (`git merge --ff-only origin/main`),
   so that it holds the merge commit of `main`, and push it again: GitHub
   deleted it when it merged the pull request. Open a pull request from it
   into `develop` and merge it with **Create a merge commit** too.
   `develop` then holds the tip of `main`, so the next release branch is up
   to date with `main`, as its ruleset requires. The `release` and
   `release-image` jobs run only on the pull request into `main`. If
   `develop` moved meanwhile, bring the branch up to date by merging
   `develop` into it locally (a signed merge commit), never by rebasing it,
   since `main` already holds its commits, and never with GitHub's
   **Update branch**, whose commits are not signed by you.

The tag starts the release workflow, `.github/workflows/release.yml`:
`python3 -m forge release --tag` checks that the tag is `vX.Y.Z`, annotated
and signed, on a commit of `main` whose CMake project version is `X.Y.Z`.
The `publish` jobs, one per architecture on a runner of that architecture,
then each build the release image on the pinned deps image, push it to
`ghcr.io/<owner>/umbra` by digest, untagged, check it with
`python3 -m forge release --image`, write its SPDX SBOM with
`python3 -m forge image --sbom`, sign it with cosign, keyless, under the workflow's
identity, and attest its SLSA build provenance and its SBOM. The `index`
job joins the two platform images, by the digests their build provenances
attest, into a manifest list (`python3 -m forge release --index`), pushes it
by digest, signs it and attests its build provenance, and only then tags it
`X.Y.Z`, `X.Y`, `X` and `latest`, and verifies the signature of each tag
and of each platform image. Beside them, the `penumbra` job builds
penumbra's wheel and, from it, the penumbra image for both architectures in
one build (the arm64 one under QEMU, since it compiles nothing), pushes its
index to `ghcr.io/<owner>/penumbra` by digest, checks it, writes its SBOM,
signs and attests it, and tags it as umbra's. Last, `python3 -m forge release --github`, in the
only job that may write the repository's contents, creates the GitHub
Release of the tag: its notes are the version's section of the changelog,
and its assets the Sigstore bundles of the build provenance and of the
signature of the manifest list and of each platform image, and the SBOM of
each platform image, then the penumbra image's and penumbra's wheel,
gathered by `python3 -m forge release --assets`. The
README's
[Verify the image](../README.md#verify-the-image) section shows how to verify
them.

Hotfixes follow the same steps from `main` with `hotfix/X.Y.Z`.
