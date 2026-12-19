# Maintaining Umbra

This document covers what maintaining the repository takes beyond
[CONTRIBUTING.md](../CONTRIBUTING.md), which every contributor reads. It
says how CI's jobs and caches are arranged, and how the third-party
dependencies and the images are kept. It also says how a release is
versioned and published.

## Contents

- [Continuous integration](#continuous-integration)
- [Third-party dependencies](#third-party-dependencies)
- [Versioning and releases](#versioning-and-releases)

## Continuous integration

CI runs through forge too. Every step of the workflows that runs a command
is one forge command, with these exceptions:

- trusting the checkout;
- zeroing and showing ccache's statistics;
- pushing an image;
- reporting a read-only token;
- the scans of the vulnerabilities workflow, which the scanners' own
  actions run;
- the analyses of the codeql workflow, which CodeQL's own actions run.

A step that checks an image runs the forge command inside it. It uses
`docker run` on a read-only mount of the checkout and `python3 -B`, so that
nothing is written there.

The jobs run these forge commands:

| Job | Commands |
| --- | --- |
| The build jobs | `check --preset` with `debug`, `release`, `asan`, `tsan` and `rtsan`, with `--junit`, then `audit` on their build tree. When the tests fail, `check --summary`, and the JUnit report as an artifact. |
| `coverage` | `coverage`, then `coverage --summary` |
| `bench` | `bench --suite smoke`, `bench --suite quick`, `bench --baseline` and `bench --compare` |
| `lint` | `lint --json`, which checks the formatting too, and `lint --only modules`. When the lint fails, `lint --summary`, and the records as an artifact. |
| `penumbra` | `check --penumbra` |
| The build jobs, and the `caches` job and workflow | `ci --trim-ccache`, `ci --prune-caches` and `ci --drop-caches`, which keep the compiler caches |
| `conventions` | `deps --pin`, and `ci --branch-and-commits` |
| `changes` and `nightly-report` | `ci --changes`, and for the nightly run `ci --nightly-start` and `ci --nightly-report` |
| The `pull-request` workflow | `ci --title-and-description`, and `ci --dispatch` when the base branch changes |
| The other jobs | the commands that check what CI checks, such as `deps --third-party`, `lint --only descriptions`, `ci --gate` and `release --image` |

The build and sanitizer jobs, `lint` and `release-image` run once per
architecture. They form a matrix over an amd64 runner (`ubuntu-26.04`) and
an arm64 runner (`ubuntu-26.04-arm`). Each runs natively, in the deps image
of its architecture
([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md)). Each is named
after its job and its architecture, such as `build-debug (amd64)` and
`build-debug (arm64)`.

A run takes one of five profiles. The profile says which jobs the run pays
for:

| Profile | `build-debug` | `lint` | `penumbra` | The nightly jobs | `release` |
| --- | --- | --- | --- | --- | --- |
| `pull-request` | amd64 only | amd64 only, what the pull request changes | when the pull request changes penumbra | not run | not run |
| `push` | both architectures | not run | not run | not run | not run |
| `nightly` | both architectures | both architectures, every file | run | run | not run |
| `release` | both architectures | both architectures, every file | run | run | run |
| `idle` | not run | not run | not run | not run | not run |

`third-party` and `descriptions` run in every profile but `idle`.
`conventions` runs in every profile but `push` and `idle`.

The nightly jobs are these. No pull request into `develop` and no push
runs one:

- `build-release` builds the release preset and runs every test, on both
  architectures.
- `sanitize-address`, `sanitize-thread` and `sanitize-realtime` run every
  test under ASan, TSan and RTSan, on both architectures.
- `coverage` and `bench` inform (see below).
- `release-image` builds and checks the release image and the penumbra
  image, on both architectures. It keeps each image's SBOM.
- `repeatable` runs `python3 -m forge audit --repeatable`, on amd64. It
  builds the release preset twice, cold, and compares the two installs.
- `fuzz` calls the fuzz workflow. Its `release` job fuzzes every target,
  under ASan and under UBSan. Each sanitizer has ten minutes in all. A
  crash under either fails the job.
- `vulnerabilities` calls the vulnerabilities workflow. OSV-Scanner checks
  the submodules. Grype checks the image that `release-image` builds,
  through its SBOM. A finding fails its scan's job.

The `release` job checks the versions, the changelog and the tags of a
release branch (see [Versioning and releases](#versioning-and-releases)).
So only the `release` profile runs it.

The event of the run decides its profile:

| Event | Profile |
| --- | --- |
| A scheduled run, when `develop` holds no commit newer than the head of the last nightly run that passed | `idle` |
| Any other scheduled run | `nightly` |
| A run dispatched with the `nightly` input, on any branch | `nightly` |
| A pull request into `main` from a `release/` or a `hotfix/` branch | `release` |
| Any other pull request | `pull-request` |
| A push to `develop` or `main` | `push` |
| A run dispatched without the input on a `release/` or a `hotfix/` branch | `release` |
| A run dispatched without the input on `develop` or `main` | `push` |
| A run dispatched without the input on any other branch, such as a `feature/` or a `bugfix/` branch, or on a tag | `pull-request` |

The deps workflow dispatches a run on a branch after each push that changes
its inputs (see [Third-party dependencies](#third-party-dependencies)). On
a `feature/` or a `bugfix/` branch, that run reports on the head of the
branch's pull request. So it runs what the pull request runs. On `develop`
or `main`, it runs what a push runs.

One expression of `ci.yml` decides the profile: the `profile` output of the
`changes` job. Each job that depends on the profile reads
`needs.changes.outputs.profile`, and tests no event for it.

The `nightly` and `release` profiles run every check, whatever files
changed. `python3 -m forge ci --changes` counts a scheduled run, a
dispatched run, a push and a release as a change to every kind. `lint` then
analyzes every file.

The pull request that carries a release branch back into `develop` takes
the `pull-request` profile.

A pull request into `develop` runs the debug build and its tests on amd64,
and no sanitizer. So some failures show only after the merge:

- A failure that only arm64 catches in the debug build shows in the run of
  the push to `develop`.
- A failure that only a sanitizer or the release build catches shows in the
  nightly run. It is a memory, threading or realtime error, or one of the
  optimized build. It shows the next morning, among the commits of one day.

A `bugfix/` pull request fixes such a failure. Run a sanitizer preset
before the pull request when the change is at risk, such as
`python3 -m forge check --preset tsan` for code that threads share. A
nightly run dispatched on the branch runs them all (see below). Failures of
arm64 alone are rare, for two reasons. The architecture-dependent code is
written and tested once. The pre-push hook builds and tests the debug
preset on the developer's machine, which is arm64 for the maintainer.

The nightly run is the `ci` workflow's daily `schedule`. GitHub runs a
schedule on the default branch, `develop`:

- It runs every job that a release pull request into `main` runs, but
  `release`.
- Its cron comes after the daily batch run of the fuzz workflow usually
  ends. So the nightly fuzzing starts from that day's corpus. The cron
  differs from the two of the fuzz workflow, whose jobs tell their runs
  apart by the cron.
- `gh workflow run ci.yml --ref develop -f nightly=true` starts the same
  run by hand. On another branch, the input runs the same jobs on that
  branch. Such a run shows what the sanitizers say of a pull request. It
  saves a compiler cache per preset under the branch, which GitHub evicts
  after a week unused.
- The workflow names a nightly run `nightly`, in the list of runs.
- The nightly runs of a branch have a concurrency group of their own, which
  cancels no run in progress. No push and no other dispatched run cancels a
  nightly run, or is cancelled by one. A second nightly run waits for the
  one in progress.
- A nightly run passes when every job of it passed or was skipped. `gate`
  gathers the results of the jobs it needs, as on a pull request.

A scheduled run first decides whether it starts, in the `changes` job, with
`python3 -m forge ci --nightly-start` (`forge/nightly.py`):

- It does not start when the last nightly run that completed on `develop`
  passed, on the same commit. `develop` then holds no newer commit. The run
  takes the `idle` profile: `changes` is its only job, and it ends in
  success.
- A night after a failed or a cancelled night runs, with or without a new
  commit.
- A nightly run that is dispatched always runs.

A nightly run on `develop` that fails leaves one open issue. The
`nightly-report` job keeps it, with
`python3 -m forge ci --nightly-report`. It runs after every other job, and
reads their results from the GitHub API. The job alone has `issues: write`.
The issue is kept as follows:

- The issue is titled "The nightly run on develop fails". Its labels are
  `bug`, `needs-triage` and `nightly`. The job finds the open issue by the
  `nightly` label.
- A night that fails opens the issue, or adds a comment to the open one.
  Either names the failed jobs and links the run. It lists the commits on
  `develop` since the head of the last nightly run that passed.
- A night that passes comments on the open issue and closes it.
- A nightly run dispatched on another branch reports nothing.

`audit` checks the GPU module on both architectures. In the `nightly` and
`release` profiles, `lint` runs on both architectures. The code only arm64
compiles, such as its CPU check, is then linted too. Each architecture
keeps its own clang-tidy cache. Only amd64 checks the target graph, which
is the same on arm64. `conventions` and the other jobs run on amd64 only.

Every job of the workflows sets `timeout-minutes` to its usual duration,
with margin. The usual duration includes a cold compiler cache. A hang then
ends the job, instead of holding the runner for GitHub's default of six
hours. A hung test ends sooner, at its own time limit (see [Testing
policy](../CONTRIBUTING.md#testing-policy)). A job that calls a reusable
workflow cannot set a timeout. Three jobs are that exception: the
OSV-Scanner job of the vulnerabilities workflow, and the `fuzz` and
`vulnerabilities` jobs of `ci.yml`. The jobs of the workflows they call set
their own.

The rulesets of `develop` and `main` require `gate` in place of the build
jobs and of `lint`. GitHub reports a matrix job that a pull
request does not need under its unexpanded name. An example is
`build-debug (${{ matrix.arch }})` or `lint (${{ matrix.arch }})` on a pull
request that changes only documentation. A ruleset that named
`build-debug (amd64)` or `lint (amd64)` would then wait on it forever.
`gate` runs on every pull request, whatever the jobs before it did. It runs
after `changes`, `image`, `build-debug`, `lint` and `penumbra`. It also
runs after the nightly jobs and `release`, which only some profiles run.
`python3 -m forge ci --gate` passes when each of them passed or was
skipped. It fails when one failed or was cancelled. So `gate` passes on a
pull request into `develop`, whose sanitizer jobs are skipped. The ruleset
of `main` waits for every job of a release pull request. Only the `idle`
profile skips `gate`.

The rulesets also require `title-and-description`, the check of the
`pull-request` workflow. It checks what the author writes on GitHub. The
title is a Conventional Commit. The description names every reference image
that the pull request changes (see [Pull
requests](../CONTRIBUTING.md#pull-requests)). `conventions`, of the `ci`
workflow, checks the branch name, the commits and the image pin.

- The workflow runs when a pull request opens, reopens, gets a push or is
  edited. The `ci` workflow does not run on an edit.
- So an edit of the title or of the description runs `title-and-description`
  alone. It builds nothing again, and cancels no run in progress.
- An edit may also change the base branch. GitHub changes the base of a
  stacked pull request when its base merges. The pull request then merges
  into another branch, and no push comes.
- So the workflow's `retarget` job dispatches the `ci` workflow on the head
  branch, with `ci --dispatch`. The `retarget` job alone has
  `actions: write`. A fork's or Dependabot's pull request has a read-only
  token and skips the job.

Each build job keeps its preset's ccache between runs, with
`actions/cache`, under its architecture and the image it ran in:

- A run starts from the latest cache of its branch, or else of the branch
  it merges into.
- A run saves its own cache even when it fails, with `ccache --show-stats`
  in its log.
- A push to `develop` saves the debug cache that the pull requests start
  from, on both architectures.
- The nightly run saves the caches of the other presets on `develop`. The
  next night starts from them, and so does a release pull request.

GitHub keeps 10 GB of caches per repository, and evicts the least recently
used beyond that, `develop`'s among them. So each ref keeps one ccache per
preset and architecture, the size of one build (`forge/ci_caches.py`):

- After a successful build, `ci --trim-ccache` evicts every entry the build
  did not use. ccache touches an entry on each hit, and the job zeroes the
  statistics just before the build. Without the trim, each cache would be
  the one before plus this run's misses. It would grow to `CCACHE_MAXSIZE`
  (500 MB), which stays only as a ceiling. A failed build saves its cache
  untrimmed.
- The `caches` job runs `ci --prune-caches` after the build jobs. For each
  job that passed, it deletes the older ccaches of its preset and
  architecture on the run's ref, whatever image their keys name. The
  `caches` job alone has `actions: write`. A failed job deletes nothing, so
  the last good cache stays until the next successful run. A job that the
  profile skips deletes nothing either. So a push to `develop` keeps the
  caches of the presets that only a nightly run builds. A fork's or
  Dependabot's pull request has a read-only token and skips the job.
- When a pull request closes, merged or not, the `caches` workflow runs
  `ci --drop-caches`. It deletes every cache of the pull request's merge ref
  (`refs/pull/<n>/merge`), since only that pull request restores them.

`develop` then holds eleven ccaches, about 1 GB in all: five presets on two
architectures, and the coverage job's on amd64. A pull request holds one,
the debug preset's on amd64. clang-tidy's caches sit beside them. The
nightly run saves those of `develop`, which the pull requests start from.

A pull request runs only the jobs its changes need, by the kinds of files it
changes (`forge/changes.py`):

| Changes | Jobs beyond `conventions`, `third-party` and `descriptions` |
| --- | --- |
| Documentation only: Markdown files and `docs/` | none |
| Python of `forge/`, `checks/` and `.githooks/`, the clang-query rules, workflows other than `ci.yml` | `lint` |
| penumbra: `apps/penumbra/` and `forge/penumbra.py` | `lint` and `penumbra` |
| Comments only, in a modified C++ file or a Python file the build jobs run. Its code, the C++ tokens or the Python syntax tree without docstrings, is the same as at the base branch's tip | `lint` |
| Anything else: the C++ code and what builds it, `ci.yml`, and the Python the build jobs run (forge's command line, the audits, the module check and the compiler caches' upkeep, with every module they import) | `build-debug` and `lint`, on amd64 |

No pull request into `develop` runs a sanitizer job. A C++ change may make
a nonblocking function block at run time, and only `sanitize-realtime`, the
RTSan build, sees that. The nightly run shows it, as it shows what ASan and
TSan find.

Two of the nightly jobs inform, and fail on no number:

- `coverage` fails only when the build or a test does. It writes the
  coverage per module to the job's summary. It keeps the HTML report as the
  `coverage-report` artifact of the run.
- `bench` fails only when a case or the build does, never on a slower
  number (see [Benchmarks](../benchmarks/README.md)).

A pull request that changes a fuzzed parser, its fuzz targets or their
build also runs the `fuzz` workflow (see [Fuzz
targets](../CONTRIBUTING.md#fuzz-targets)). The workflow fuzzes only when
the pull request changes C++ code, not only comments. On a pull request,
the workflow fuzzes under ASan. Every day, its batch run fuzzes `develop`
under ASan, then under UBSan, and keeps the corpus. The nightly run and a
release pull request fuzz under both, through the `fuzz` job of `ci.yml`.
They start from that corpus.

Every job of the fuzz workflow builds the targets with ClusterFuzzLite's
`build_fuzzers`. The batch and pruning runs then fuzz with its
`run_fuzzers`, which keeps each target's corpus as an artifact of the run.
The other jobs fuzz on the runner, through
`python3 -m forge fuzz --code-change` (`forge/fuzz_code_change.py`). They
are the jobs of a pull request, of the nightly run and of a release, and
the run under UBSan.

- forge downloads each target's kept corpus, the newest artifact named
  `cifuzz-corpus-<target>`. It makes two requests to the GitHub API for
  each target, and no other, and its log ends with their count.
- It runs each target for its share of the job's time, from that corpus and
  its seed corpus, under the job's sanitizer.
- The first crash that reproduces fails the job. Its input and the
  target's log are the artifact `fuzz-crash-<sanitizer>` of the run.

No job fuzzes in `run_fuzzers`' code-change mode. That mode asks of each
crash whether a build of a commit before the base has it too. It lists the
repository's artifacts to find that build, which no job uploads. The
listing may request pages until the API's rate limit. Every workflow of the
repository shares the limit of `GITHUB_TOKEN`. So `caches`, `deps-manifest`,
`title-and-description` and CodeQL then fail until it resets.
`forge/fuzz_code_change.py` describes the listing.

The `build_fuzzers` of a pull request keeps every target, for the same
reason (`keep-unaffected-fuzz-targets`). To drop some, it would search the
artifacts for a coverage report.

On a pull request, `lint` analyzes only what the pull request changes:

- clang-tidy and the clang-query rules analyze the translation units its
  files affect;
- pylint analyzes every Python file when it changes one;
- actionlint analyzes every workflow when it changes one.

`lint` analyzes every file when the pull request changes what they all
depend on:

- a `CMakeLists.txt`, `cmake/` or `CMakePresets.json`;
- the image (`docker/`, `.devcontainer/`, `third_party/`);
- a linter's configuration or rules;
- the scripts that select the files and run the linters.

The nightly run and a release pull request lint every file. A push to
`develop` or `main` lints none.

## Third-party dependencies

- Dependencies are git submodules under `third_party/`, pinned to official
  release tags. They are never patched in-tree. Patches live in a dedicated
  directory, and the build applies them.
- The versions manifest, `third_party/versions.md`, lists the name, path,
  tag, commit and license of each submodule. Update a submodule's row in
  the same commit that moves the submodule. The CI `third-party` job checks
  three things:
  1. every submodule has a row;
  2. the row's commit is the submodule commit, and the commit its upstream
     tag points to;
  3. the license is on the allow-list.
- A new dependency arrives in its own `build(deps): add <dep>` pull request.
  When umbra installs a dependency's libraries, the table of components in
  `cmake/InstallRuntime.cmake` maps them to the dependency. The install
  takes that dependency's license texts. A library the table does not cover
  stops the install.
- The NVIDIA development stack (CUDA, the OptiX headers) is not a
  submodule. It is prebuilt downloads, each pinned by version and SHA-256
  in the `nvidia` stage of `docker/toolchain.Dockerfile`. They are listed
  under "Proprietary build-time downloads" in `third_party/versions.md`.
  Nothing of the stack is compiled into umbra except the CUDA runtime. The
  CUDA runtime is linked statically into `libumbra-gpu.so`, as its license
  allows.
- The images the Dockerfiles build on are pinned by digest:
  - The `base` stage of `docker/toolchain.Dockerfile` names the Ubuntu
    image as `ubuntu:<release>@sha256:<digest>`. The digest is that of its
    multi-platform image index.
  - The other stages, and the helper image of
    `python3 -m forge image --buildkit-cache`, start from the `base` stage.
    `docker/penumbra.Dockerfile` names the same image, by the same digest.
  - The deps and release Dockerfiles take the image they build on as two
    build arguments: its content-hash tag and the digest of its manifest
    (`TOOLCHAIN_IMAGE` and `TOOLCHAIN_SHA256`, `DEPS_IMAGE` and
    `DEPS_SHA256`). They pull the image by the digest.
  - The workflows resolve the digest from the registry.
    `python3 -m forge image --published` resolves the toolchain image.
    `python3 -m forge image --resolve` resolves the deps image that the
    devcontainer pins by its tag.
- Updates arrive as weekly pull requests titled `build(deps): bump ...` and
  labeled `dependencies`, one per dependency:
  - Dependabot updates the GitHub Actions.
  - Dependabot updates the digest of the Ubuntu image when Docker Hub
    republishes its tag. A new digest changes the toolchain image's inputs.
    Run the deps workflow on the branch (see below). Moving to another
    Ubuntu release is a change of the tag by hand, which Dependabot does
    not propose.
  - The `submodules` workflow updates the submodules. It moves a submodule
    to its newest upstream release tag, of the pinned tag's shape, so it
    skips pre-releases. It updates the manifest row in the same commit, on
    a `feature/bump-<dep>-<tag>` branch. Dependabot does not update
    submodules, because it follows branch heads, not release tags.
  - The downloads that the Dockerfiles pin by version and SHA-256 get no
    pull request. They are the NVIDIA stack (CUDA, its components, CCCL,
    the cuRAND and OptiX headers), ISPC, and the prebuilt tools
    (git-cliff, git-flow-next, actionlint, ShellCheck, scc, ctcache, tev).
    1. The `submodules` workflow's weekly `downloads` job runs
       `python3 -m forge deps --check-downloads`.
    2. The command reads each pinned version from its Dockerfile `ARG`. It
       compares that version with the newest stable release upstream. For
       most downloads that is the newest GitHub release; for ctcache, the
       newest tag. For CUDA it is the newest `redistrib_<version>.json` of
       NVIDIA's redist site.
    3. The job keeps one issue, "Newer toolchain downloads available",
       labeled `dependencies`. It opens the issue when a download is
       behind, updates it in place, and closes it once all are current.
    4. The issue lists each download's pinned and newest versions, with the
       release notes. It gives the minimum driver of OptiX, or a link to
       CUDA's.

    Run the command by hand to see the same report, without the issue.
    Bump a download by hand:
    1. Set its version and every architecture's SHA-256 in the Dockerfile
       (`sha256sum` of the downloaded archives).
    2. Update its row of `third_party/versions.md`.
    3. Run the deps workflow on the branch.

    A newer CUDA or OptiX is a deliberate decision. It raises the minimum
    NVIDIA driver of every GPU host. CI has no GPU, so a green pull request
    proves only that the GPU module compiles.
  - Pull requests opened by the workflow start no workflow runs. Run the
    deps workflow on the branch. It builds and pins the image, then
    dispatches the ci and pull-request workflows on the branch (see below).
    The workflow needs the repository setting "Allow GitHub Actions to
    create and approve pull requests".
- The `vulnerabilities` workflow looks for known vulnerabilities. The
  nightly run and a release pull request run its scans, through the
  `vulnerabilities` job of `ci.yml`. So `develop` is scanned every day. A
  dispatch of the workflow scans on demand. A pull request that changes
  what it ignores runs only the check of the ignores.
  - OSV-Scanner checks each submodule's pinned commit against OSV.dev.
  - Grype checks the SBOM of an image of each architecture, its Ubuntu
    packages included. For the nightly run and a release pull request, the
    image is the one that the run builds. For a dispatch, it is the latest
    release's.
  - The NVIDIA downloads are in no open database, and nothing scans them.

  A dispatched run does not fail on a finding. The nightly run and a
  release pull request do: the scan's job fails, and so `gate`. The nightly
  run then reports it in its issue. Each finding is a code scanning alert
  in the Security tab, which closes once a run no longer reports it. Fix a
  finding by moving the dependency. Or, once you have verified that umbra
  is not affected, ignore it in the scanner's configuration in
  `.github/vulnerabilities/` (`osv-scanner.toml`, or `grype.yaml`, written
  as JSON). An ignore needs:
  - a reason that starts with the date of the check, `YYYY-MM-DD: `, and
    says why;
  - for OSV-Scanner, an `ignoreUntil`, the date to look at it again.

  An OSV-Scanner package ignored whole, in `[[PackageOverrides]]`, needs
  the same reason. `python3 -m forge deps --vulnerability-ignores`, a job
  of the workflow, fails on an entry without them.
- The `codeql` workflow analyzes the workflows, the C++ and the Python
  with CodeQL's security-extended queries. It runs on every push to
  `develop` or `main`, on every pull request into `main`, and every week.
  Each finding is a code scanning alert.
  - It analyzes no pull request into `develop`. A run on each one costs
    three runners and requests to the GitHub API, whose rate limit every
    workflow shares. The workflow analyzes the push that the merge makes,
    so a finding shows on `develop`, in the Security tab.
  - It replaces CodeQL's default setup, which analyzes no pull request
    into `main`. OpenSSF Scorecard's SAST check counts a commit as analyzed
    only when the head of its pull request is. So the commits of a release
    pull request count only when this workflow analyzes them. The commits
    of a pull request into `develop` count as unanalyzed.
  - The default setup stays disabled, in Settings, Code security, CodeQL
    analysis. Code scanning refuses the workflow's results while it is
    enabled.
  - It analyzes C++ without a build (`build-mode: none`), as the default
    setup does. The workflow then needs neither the deps image nor a
    compiler cache.
- The `scorecard` workflow rates the supply-chain practices of the
  repository with OpenSSF Scorecard. It runs every week, when a branch
  protection rule changes, and on demand. No push starts it: a merge seldom
  changes the score. Each finding is a code scanning alert. The results
  published to api.scorecard.dev serve the README badge.
- The deps workflow rebuilds the dependency images only when third-party,
  Docker or dependency build inputs change. It builds each image twice,
  natively, on an amd64 and on an arm64 runner, each with its own build
  cache. It publishes the image as the manifest list of the two platform
  images.
- When the `umbra-deps` tag changes, the deps workflow commits the new pin
  in `.devcontainer/devcontainer.json` to the branch. GitHub signs that
  commit. Pull it before pushing again. The CI `conventions` job fails
  while the pin is stale.
- A commit made by a workflow starts no workflow run. CI for a push that
  changes an image input fails until the deps workflow publishes the image.
  So at the end of every run, the deps workflow dispatches the ci and
  pull-request workflows on the branch. It runs
  `gh workflow run ci.yml --ref <branch>`, and the same with
  `pull-request.yml`. It does so after committing the pin, when the pin
  changed. The dispatched jobs have the
  same names as on a pull request. They report on the branch's head, which
  heads the pull request. The dispatched `conventions` and
  `title-and-description` jobs check the branch's open pull request (found
  with `gh pr list --head <branch>`). When there is none, `conventions`
  checks only the image pin. Dispatch both workflows the same way whenever
  a branch's head has no run of them.
- Runs with a read-only token (Dependabot branches) build and verify the
  images, but neither publish nor pin them. Branches pushed by another
  workflow do not trigger the deps workflow at all. Run it manually on such
  a branch: `gh workflow run deps.yml --ref <branch>`, or Actions, deps,
  Run workflow.

## Versioning and releases

Umbra follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html),
starting at 0.1.0. The CMake project declares the version.

| Change | Before 1.0.0 | From 1.0.0 |
| --- | --- | --- |
| Breaking change | minor | major |
| `feat` | minor | minor |
| `fix` | patch | patch |

The move to 1.0.0 is a deliberate, manual decision by the maintainer
(`git cliff --bump major`). git-cliff never makes it on its own.

git-cliff is configured in `cliff.toml` and installed in the devcontainer.
It computes the next version from the Conventional Commits since the last
`vX.Y.Z` tag, and drafts the changelog. Only `feat`, `fix`, `perf`,
`revert` and breaking commits reach the changelog. They appear under ⚠
Breaking Changes, Added, Fixed, Performance and Reverted.

To cut a release:

1. Run `git cliff --bumped-version` to compute the next version, `vX.Y.Z`.
2. Create `release/X.Y.Z` from `develop`.
3. Set the CMake project version to `X.Y.Z`
   (`project(umbra VERSION X.Y.Z ...)`). Set penumbra's version, which is
   umbra's, too (`__version__` in `apps/penumbra/penumbra/__init__.py`).
4. Run `git cliff --bump --unreleased --strip all`. It drafts a dated
   `## [X.Y.Z] - YYYY-MM-DD` section. Paste the section into
   [CHANGELOG.md](../CHANGELOG.md), right below `## [Unreleased]`, in
   [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) format. Edit the
   entries if they need it.
5. Run `python3 -m forge audit --repeatable` on the branch. It builds the
   release binaries twice, cold, and checks that both installs are the same,
   bit for bit. CI's `repeatable` job runs it too, on the pull request into
   `main`. A difference names the files that differ: find what the build
   put into them, such as a date or a path, and fix it before the release.
6. Change `examples/showcase.usda` to show what the release adds, and run
   `python3 -m forge release --showcase`. It renders the scene into
   `docs/images/showcase.png`, the README's image. Commit both.
7. Open a pull request into `main`. CI runs it in the `release` profile:
   every job of the `nightly` profile, on both architectures and whatever
   files it changes, and the `release` job (see [Continuous
   integration](#continuous-integration)). `gate` needs them all. These
   jobs check the release:
   1. The CI `release` job checks that the branch version equals the CMake
      project version and git-cliff's bumped version. It checks that
      `vX.Y.Z` is not tagged yet, and that the changelog has a dated
      section for it. It checks that every existing release tag is signed.
   2. The CI `release-image` jobs, one per architecture, each build the
      release image, `docker/umbra.Dockerfile`, natively, without
      publishing it.
   3. `python3 -m forge release --image` checks the image. It runs as UID
      65532, which owns `/work`, with no shell and no package manager. It
      has the GPU module on both architectures. The command runs
      `umbra version --build-options`, `umbra devices` and `umbra render`
      in it, without a GPU.
   4. Each job writes what the GitHub Release can carry without
      publishing: its image's SBOM and the release notes. It does so with
      `python3 -m forge release --assets`, and keeps them as the run's
      `release-assets-<arch>` artifact.
   5. Each job also builds penumbra's wheel
      (`python3 -m forge release --wheel`), and from it the penumbra image,
      `docker/penumbra.Dockerfile`.
   6. `python3 -m forge release --penumbra-image` checks the penumbra
      image. It runs as UID 65532 from `/var/lib/penumbra`, and penumbra is
      of the CMake project version. The engine, the agent and podman start
      in it.
   7. `python3 -m forge release --penumbra-sbom` writes the penumbra
      image's SBOM. The assets keep it with the wheel.
   8. The CI `repeatable` job builds the release preset twice and compares
      the installs, as step 5 does.
   9. The CI `fuzz` job fuzzes every target under ASan and under UBSan.
   10. The CI `vulnerabilities` job scans the submodules, and each image
       through the SBOM that its `release-image` job keeps. A finding fails
       the job: fix it or ignore it with its reason (see [Third-party
       dependencies](#third-party-dependencies)).
8. Once CI passes, merge the pull request with **Create a merge commit**.
   Then create the signed annotated tag `vX.Y.Z` on that merge commit of
   `main` (`git tag -s`), and push the tag. The tag need not wait for the
   `ci` run of the merge: the release workflow waits for it.

   Only the run of the push to `main` counts. A release merge usually
   changes a path of the deps workflow, such as `forge/`. That workflow then
   dispatches CI on `main`
   (see [Third-party dependencies](#third-party-dependencies)). The
   dispatched run cancels the push's run, since the newer run of a branch
   cancels the older. The release workflow's `tag` job then fails, and names
   the cancelled run. To publish:
   1. Rerun the cancelled run (`gh run rerun <ci-run-id>`). The rerun
      cancels the dispatched run, when that run has not ended.
   2. Rerun the failed job of the release run
      (`gh run rerun <release-run-id> --failed`). The job waits for the
      rerun of step 1.
9. Fast-forward the branch to `main` (`git merge --ff-only origin/main`),
   so that it holds the merge commit of `main`. Push it again: GitHub
   deleted it when it merged the pull request. Open a pull request from it
   into `develop`, and merge it with **Create a merge commit** too.
   `develop` then holds the tip of `main`. The next release branch is then
   up to date with `main`, as its ruleset requires. The pull request
   into `develop` takes the `pull-request` profile, which runs neither a
   nightly job nor `release`.

   If `develop` moved meanwhile, bring the branch up to date by merging
   `develop` into it locally, with a signed merge commit. Never rebase it,
   since `main` already holds its commits. Never use GitHub's **Update
   branch**, whose commits are not signed by you.

The tag starts the release workflow, `.github/workflows/release.yml`:

1. `python3 -m forge release --tag` checks the tag, before anything is
   built or published:
   1. The tag is `vX.Y.Z`, annotated and signed.
   2. It points to a commit of `main` whose CMake project version is
      `X.Y.Z`.
   3. The `ci` workflow's run for the push of that commit to `main` ended in
      success. Its latest attempt counts, so a rerun that passes satisfies
      the rule. The command waits for a run in progress, within the job's
      time limit. It fails, and names the run, when the run failed or was
      cancelled. It fails too when there is no such run.
2. The `publish` jobs run one per architecture, each on a runner of that
   architecture. Each job:
   1. builds the release image on the pinned deps image;
   2. pushes it to `ghcr.io/<owner>/umbra` by digest, untagged;
   3. checks it with `python3 -m forge release --image`;
   4. writes its SPDX SBOM with `python3 -m forge image --sbom`;
   5. signs it with cosign, keyless, under the workflow's identity;
   6. attests its SLSA build provenance and its SBOM.
3. The `index` job joins the two platform images into a manifest list
   (`python3 -m forge release --index`). It finds them by the digests their
   build provenances attest. It pushes the manifest list by digest, signs
   it and attests its build provenance. Only then does it tag the list
   `X.Y.Z`, `X.Y`, `X` and `latest`. It verifies the signature of each tag
   and of each platform image.
4. Beside them, the `penumbra` job builds penumbra's wheel, and from it the
   penumbra image for both architectures in one build. The arm64 image
   builds under QEMU, since it compiles nothing. The job pushes the image's
   index to `ghcr.io/<owner>/penumbra` by digest, and checks it. It writes
   its SBOM, signs and attests it, and tags it as umbra's.
5. Last, `python3 -m forge release --github` creates the GitHub Release of
   the tag. It runs in the only job that may write the repository's
   contents. The release notes are the version's section of the changelog.
   `python3 -m forge release --assets` gathers the release's assets:
   - the Sigstore bundles of the build provenance and of the signature, of
     the manifest list and of each platform image;
   - the SBOM of each platform image;
   - the penumbra image's SBOM and penumbra's wheel.

The README's [Verify the image](../README.md#verify-the-image) section
shows how to verify them.

Hotfixes follow the same steps from `main` with `hotfix/X.Y.Z`.
