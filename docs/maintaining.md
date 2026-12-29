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

Each job is named after what it runs, so that its name tells which job
fails:

- A job that runs a forge command starts with the command, then names what
  it acts on: `check-umbra-debug`, `lint-cpp`, `bench-umbra`,
  `audit-umbra-repeatable`, `release-umbra-image`.
- A job whose main step is another tool's action starts with that action's
  verb: `build-deps-image`, `analyze-cpp`, `scan-submodules`, `fuzz-daily`.
- A job of CI's own upkeep starts with `ci-`: `ci-changes`, `ci-gate`,
  `ci-prune-caches`, `ci-title-and-description`.
- A job that calls a workflow takes the workflow's name: `fuzz`,
  `vulnerabilities`.

The jobs of `ci.yml` run these forge commands:

| Job | Commands |
| --- | --- |
| `check-umbra-debug`, `check-umbra-release`, `check-umbra-asan`, `check-umbra-tsan` and `check-umbra-rtsan` | `check --preset` with `debug`, `release`, `asan`, `tsan` and `rtsan`, with `--junit`, then `audit` on their build tree. When the tests fail, `check --summary`, and the JUnit report as an artifact. |
| `coverage-umbra` | `coverage`, then `coverage --summary` |
| `bench-umbra` | `bench --suite smoke`, `bench --suite quick`, `bench --baseline` and `bench --compare` |
| `lint-cpp` | `lint --cpp --json`, then `lint --only modules` |
| `lint-python`, `lint-workflows` and `lint-docs` | `lint --python --json`, `lint --workflows --json` and `lint --docs --json` |
| The four lint jobs, when the lint fails | `lint --summary`, and the records as an artifact |
| `check-penumbra` | `check --penumbra` |
| `check-penumbra-databases` | `check --penumbra`, on PostgreSQL and then on MariaDB |
| The check jobs, `coverage-umbra` and `ci-prune-caches`, and the `caches` workflow | `ci --trim-ccache`, `ci --prune-caches` and `ci --drop-caches`, which keep the compiler caches |
| `ci-conventions` | `deps --pin`, and `ci --branch-and-commits` |
| `ci-night`, `ci-changes` and `ci-night-report` | `ci --nightly-start`, `ci --changes` and `ci --nightly-report` |
| `ci-gate` | `ci --gate` |
| The other jobs | the commands that check what CI checks, such as `deps --third-party`, `release --version` and `release --image` |

The jobs of the other workflows:

| Workflow | Jobs |
| --- | --- |
| `pull-request` | `ci-title-and-description`, which runs `ci --title-and-description`, and `ci-dispatch`, which runs `ci --dispatch` when the base branch changes |
| `caches` | `ci-drop-caches` |
| `deps` | `image-published`, `build-toolchain-image`, `image-toolchain-manifest`, `build-deps-image`, `image-deps-manifest` and `deps-pin-devcontainer` |
| `fuzz` | `fuzz-release`, `fuzz-daily`, `fuzz-daily-undefined` and `prune-weekly` |
| `vulnerabilities` | `deps-vulnerability-ignores`, `scan-submodules`, `scan-umbra-image` and `scan-penumbra-image` |
| `codeql` | `ci-changes`, `analyze-actions`, `analyze-cpp` and `analyze-python` |
| `scorecard` | `analyze-scorecard` |
| `submodules` | `deps-bump-submodules` and `deps-check-downloads` |
| `release` | `release-tag`, `release-umbra-image`, `release-penumbra-image`, `release-umbra-index` and `release-github` |

The check and sanitizer jobs, `lint-cpp`, `release-umbra-image` and
`release-penumbra-image` run once per architecture. They form a matrix over
an amd64 runner (`ubuntu-26.04`) and an arm64 runner (`ubuntu-26.04-arm`).
Each runs natively, in the deps image of its architecture
([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md)). Each is named
after its job and its architecture, such as `check-umbra-debug (amd64)` and
`check-umbra-debug (arm64)`. The jobs of the fuzz workflow are named after
their sanitizer, such as `fuzz-daily (address)`.

A run takes one of five profiles. The profile says which jobs the run may
pay for. Of those, a job runs when the change needs it (see below):

| Profile | `check-umbra-debug` | The lint jobs and `check-penumbra` | The nightly jobs | `release-branch` |
| --- | --- | --- | --- | --- |
| `pull-request` | amd64 only | `lint-cpp` on amd64 only, on what the pull request changes | not run | not run |
| `push` | both architectures | not run | not run | not run |
| `nightly` | both architectures | `lint-cpp` on both architectures, every file | run | not run |
| `release` | both architectures | `lint-cpp` on both architectures, every file | run | run |
| `idle` | not run | not run | not run | not run |

`deps-third-party` runs in every profile but `idle`, when the change needs
it. `ci-conventions` runs in every profile but `push` and `idle`.

The nightly jobs are these. No pull request into `develop` and no push
runs one:

- `check-umbra-release` builds the release preset and runs every test, on
  both architectures.
- `check-umbra-asan`, `check-umbra-tsan` and `check-umbra-rtsan` run every
  test under ASan, TSan and RTSan, on both architectures.
- `check-penumbra-databases` runs penumbra's tests on real servers of
  PostgreSQL and MariaDB, on amd64. `check-penumbra` runs them on SQLite
  ([ADR 0083](adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md)).
- `coverage-umbra` and `bench-umbra` inform (see below).
- `release-umbra-image` builds and checks the release image, on both
  architectures. It keeps the image's SBOM.
- `release-penumbra-image` builds penumbra's wheel, and from it the
  penumbra image, and checks it, on both architectures. It keeps the
  image's SBOM.
- `audit-umbra-repeatable` runs `python3 -m forge audit --repeatable`, on
  amd64. It builds the release preset twice, cold, and compares the two
  installs.
- `fuzz` calls the fuzz workflow. Its `fuzz-release` jobs fuzz every
  target, under ASan and under UBSan. Each sanitizer has ten minutes in
  all. A crash under either fails the job.
- `vulnerabilities` calls the vulnerabilities workflow. OSV-Scanner checks
  the submodules. Grype checks the images that `release-umbra-image` and
  `release-penumbra-image` build, through their SBOMs. A finding fails its
  scan's job.

The `release-branch` job checks the versions, the changelog and the tags of
a release branch (see [Versioning and releases](#versioning-and-releases)).
So only the `release` profile runs it.

The event of the run decides its profile:

| Event | Profile |
| --- | --- |
| A scheduled run, when `develop` holds no commit newer than the head of the last nightly run that passed, or only commits that change documents | `idle` |
| Any other scheduled run | `nightly` |
| A run dispatched with the `nightly` input, on any branch | `nightly` |
| A pull request into `main` from a `release/` or a `hotfix/` branch | `release` |
| Any other pull request | `pull-request` |
| A push to `develop` or `main` | `push` |
| A run dispatched without the input on a `release/` or a `hotfix/` branch | `release` |
| A run dispatched without the input on `develop` or `main` | `push` |
| A run dispatched without the input on any other branch, such as a `feature/` or a `bugfix/` branch, or on a tag | `pull-request` |

The deps workflow dispatches a run on a branch when CI has something new to
check there (see [Third-party dependencies](#third-party-dependencies)).
That is a new pin, a newly published image, or a head whose last run failed
for want of the image. On a `feature/` or a `bugfix/`
branch, that run reports on the head of the branch's pull request. So it
runs what the pull request runs. On `develop` or `main`, it runs what a push
runs.

One expression of `ci.yml` decides the profile: the `profile` output of the
`ci-changes` job. Each job that depends on the profile reads
`needs.ci-changes.outputs.profile`, and tests no event for it.

The `nightly` and `release` profiles run every check, whatever files
changed. `python3 -m forge ci --changes` counts these runs as a change to
every component:

- a scheduled run, and a run dispatched with the `nightly` input;
- a run dispatched on `develop`, `main` or a release branch;
- a release pull request.

The lint jobs then read every file.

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
  `release-branch`.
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
- A nightly run passes when every job of it passed or was skipped.
  `ci-gate` gathers the results of the jobs it needs, as on a pull request.

A scheduled run first decides whether it starts, in the `ci-night` job, with
`python3 -m forge ci --nightly-start` (`forge/nightly.py`):

- It does not start when the last nightly run that completed on `develop`
  passed, and `develop` holds no newer commit, or only commits that change
  documents. A change of documents alone needs only `lint-docs` (see the
  table below), which its pull request ran. The run takes the `idle`
  profile: `ci-night` and `ci-changes` are its only jobs, and it ends in
  success.
- A night after a failed or a cancelled night runs, with or without a new
  commit.
- A nightly run that is dispatched always runs.

A nightly run on `develop` that fails leaves one open issue. The
`ci-night-report` job keeps it, with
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
`release` profiles, `lint-cpp` runs on both architectures. The code only
arm64 compiles, such as its CPU check, is then linted too. Each
architecture keeps its own cache of clang-tidy. Only amd64 checks the target
graph, which is the same on arm64. `ci-conventions` and the other jobs run on
amd64 only.

Every job of the workflows sets `timeout-minutes` to its usual duration,
with margin. The usual duration includes a cold compiler cache. A hang then
ends the job, instead of holding the runner for GitHub's default of six
hours. A hung test ends sooner, at its own time limit (see [Testing
policy](../CONTRIBUTING.md#testing-policy)). A job that calls a reusable
workflow cannot set a timeout. Three jobs are that exception:
`scan-submodules`, the OSV-Scanner job of the vulnerabilities workflow, and
the `fuzz` and `vulnerabilities` jobs of `ci.yml`. The jobs of the
workflows they call set their own.

The rulesets of `develop` and `main` require two checks:

- `ci-gate`, of the `ci` workflow, in place of each of its jobs;
- `ci-title-and-description`, of the `pull-request` workflow.

The ruleset of `main` also requires the jobs of a release pull request that
the release workflow repeats: `release-branch`, and `release-umbra-image`
and `release-penumbra-image` on both architectures.

GitHub reports a matrix job that a pull request does not need under its
unexpanded name. An example is `check-umbra-debug (${{ matrix.arch }})` or
`lint-cpp (${{ matrix.arch }})` on a pull request that changes only
documentation. A ruleset that named `check-umbra-debug (amd64)` or
`lint-cpp (amd64)` would then wait on it forever. `ci-gate` runs on every
pull request, whatever the jobs before it did. It runs after `ci-night`,
`ci-changes`, `ci-conventions`, `image-deps`, `deps-third-party`,
`check-umbra-debug`, the four lint jobs and `check-penumbra`. It also runs after the nightly
jobs and `release-branch`, which only some profiles run.
`python3 -m forge ci --gate` passes when each of them passed or was
skipped. It fails when one failed or was cancelled. So `ci-gate` passes on
a pull request into `develop`, whose sanitizer jobs are skipped. The
ruleset of `main` waits for every job of a release pull request. Only the
`idle` profile skips `ci-gate`.

`ci-title-and-description` checks what the author writes on GitHub. The
title is a Conventional Commit. The description names every reference image
that the pull request changes (see [Pull
requests](../CONTRIBUTING.md#pull-requests)). `ci-conventions`, of the `ci`
workflow, checks the branch name, the commits and the image pin.

- The `pull-request` workflow runs when a pull request opens, reopens, gets
  a push or is edited. The `ci` workflow does not run on an edit.
- So an edit of the title or of the description runs
  `ci-title-and-description` alone. It builds nothing again, and cancels no
  run in progress.
- An edit may also change the base branch. GitHub changes the base of a
  stacked pull request when its base merges. The pull request then merges
  into another branch, and no push comes.
- So the workflow's `ci-dispatch` job dispatches the `ci` workflow on the
  head branch, with `ci --dispatch`. The `ci-dispatch` job alone has
  `actions: write`. A fork's or Dependabot's pull request has a read-only
  token and skips the job.

Each check job keeps its preset's ccache between runs, with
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
- `ci-prune-caches` runs `ci --prune-caches` after the check jobs. For each
  job that passed, it deletes the older ccaches of its preset and
  architecture on the run's ref, whatever image their keys name. The job
  alone has `actions: write`. A failed job deletes nothing, so
  the last good cache stays until the next successful run. A job that the
  profile skips deletes nothing either. So a push to `develop` keeps the
  caches of the presets that only a nightly run builds. A fork's or
  Dependabot's pull request has a read-only token and skips the job.
- When a pull request closes, merged or not, the `ci-drop-caches` job of
  the `caches` workflow runs `ci --drop-caches`. It deletes every cache of
  the pull request's merge ref (`refs/pull/<n>/merge`), since only that
  pull request restores them.

`develop` then holds eleven ccaches, about 1 GB in all: five presets on two
architectures, and `coverage-umbra`'s on amd64. A pull request holds one,
the debug preset's on amd64. clang-tidy's cache sits beside them, under
one key per run. The nightly run saves that of `develop`, which the pull
requests start from. On a machine, it lives in `~/.cache/umbra/clang-tidy`,
under `$XDG_CACHE_HOME` when it is set.

A change runs only the checks of the components it touches
(`forge/changes.py`, which holds the table). A file takes the checks of
every component that names it, and `lint-docs`, whose validators read every
file:

| Component | Paths | Checks |
| --- | --- | --- |
| Versions manifest | `third_party/versions.md` | `deps`, `deps-third-party` |
| Documents | `*.md`, `docs/` | `lint-docs` |
| C++ code | `src/`, `include/`, `apps/umbra/`, `tests/`, `benchmarks/` | `lint-cpp` on what changes, `check-umbra-debug` |
| Build | `CMakeLists.txt`, `cmake/`, `CMakePresets.json`, `sanitizers/` | `lint-cpp` on every file, `check-umbra-debug` |
| C++ lint rules | `.clang-tidy`, `.clang-format` | `lint-cpp` on every file |
| Fuzz targets | `fuzz/`, `.clusterfuzzlite/` | `lint-cpp` on what changes |
| Fuzz runner | `forge/fuzz_code_change.py` | `lint-python` |
| Reference images | `*.exr` | `check-umbra-debug`, `ci-title-and-description` |
| Example scenes | `examples/` | `check-umbra-debug` |
| Release images | `docker/umbra.Dockerfile`, `docker/penumbra.Dockerfile`, their `.dockerignore`, `docker/chisel/` | `lint-docs` |
| Image inputs | the rest of `docker/`, `.devcontainer/` | every check |
| Submodules | `third_party/`, `.gitmodules` | `deps`, `deps-third-party`, `lint-cpp` on every file, `check-umbra-debug` |
| Python that the builds run | forge's command line, the audits, the module check and the compiler caches' upkeep, with every module they import | `lint-python`, `check-umbra-debug` |
| Third-party check | `forge/third_party.py`, with every module it imports | `lint-python`, `deps-third-party` |
| Lint scripts | `checks/lint.py`, `checks/clang_tidy_cache.py`, `checks/affected.py`, the module check `forge/modules.py`, with every module they import | `lint-python`, `lint-cpp` on every file |
| The rest of forge and checks | `forge/`, `checks/`, `.githooks/` | `lint-python` |
| penumbra | `apps/penumbra/`, `forge/penumbra.py` | `lint-python`, `check-penumbra` |
| `ci.yml` | `.github/workflows/ci.yml` | `lint-workflows`, `lint-cpp` on what changes, `check-umbra-debug` |
| Other workflows | `.github/workflows/`, `.github/vulnerabilities/` | `lint-workflows`, `vulnerabilities` |
| Other text files | `LICENSE`, `AUTHORS`, `NOTICE`, `DCO`, `.github/CODEOWNERS`, `.github/ISSUE_TEMPLATE/`, `.vscode/`, `.claude/`, `.editorconfig`, `cliff.toml`, `.out-of-scope/` | `lint-docs` |

- Some components claim their files alone, even under a directory of
  another component: the versions manifest, the documents, the reference
  images and the release images. A document needs `lint-docs` alone,
  wherever it lives.
- A release image's files need `lint-docs` alone. The deps image reads none
  of them, and only the nightly and release runs build the release images
  (`release-umbra-image`, `release-penumbra-image`).
- A file that no component names needs every check, so a gap in the table
  costs minutes, never a missing check.
- A change of comments only needs `lint-docs` alone. That is a modified
  C++, Python or CMake file whose code is the same as before the change:
  the C++ tokens, the Python syntax tree without docstrings, or the CMake
  code without comments, its spacing outside arguments made one space. An added, deleted
  or renamed file keeps the checks of its path.
- `check-umbra-debug` always runs every test. `audit` checks the GPU module
  of the whole build tree, so the build cannot be narrowed.
- `ci-conventions` runs on every pull request, and
  `ci-title-and-description` on every pull request and every edit of one.
- `deps` and `vulnerabilities` start by the `paths` of their own workflows.
  The table names them so that it tells every check a component needs.

A run tells its change from its event:

- A pull request changes the files of the whole pull request, compared with
  the base branch's tip.
- A push changes the files between the commit before the push and its
  head. A push that creates a branch, or that GitHub cannot compare, needs
  every check.
- A dispatched run on a branch changes the files of the branch's open pull
  request, or without one, those of the branch since `develop`. Its
  checkout holds no merge commit, so it tells no comments from code, and
  `lint-cpp` reads every file.
- A change that GitHub may list in part needs every check. That is a
  comparison of 300 files or more, or a pull request of 3000 or more.

The `codeql` workflow analyzes a push only in the languages it changes: a
C++ or a Python file, or a workflow, that changes more than comments. The
weekly analysis, a dispatched run and a pull request into `main` analyze
every language.

No pull request into `develop` runs a sanitizer job. A C++ change may make
a nonblocking function block at run time, and only `check-umbra-rtsan`, the
RTSan build, sees that. The nightly run shows it, as it shows what ASan and
TSan find.

Two of the nightly jobs inform, and fail on no number:

- `coverage-umbra` fails only when the build or a test does. It writes the
  coverage per module to the job's summary. It keeps the HTML report as the
  `coverage-report` artifact of the run.
- `bench-umbra` fails only when a case or the build does, never on a slower
  number (see [Benchmarks](../benchmarks/README.md)).

No pull request into `develop` fuzzes (see [Fuzz
targets](../CONTRIBUTING.md#fuzz-targets)). Every day, `fuzz-daily` fuzzes
`develop` under ASan and keeps the corpus, and `fuzz-daily-undefined` then
fuzzes it under UBSan. The nightly run and a release pull request fuzz
under both, through the `fuzz` job of `ci.yml`. They start from that
corpus.

Every job of the fuzz workflow builds the targets with ClusterFuzzLite's
`build_fuzzers`. `fuzz-daily` and `prune-weekly` then fuzz with its
`run_fuzzers`, which keeps each target's corpus as an artifact of the run.
The other jobs fuzz on the runner, through
`python3 -m forge fuzz --code-change` (`forge/fuzz_code_change.py`). They
are `fuzz-release` and `fuzz-daily-undefined`, the run under UBSan.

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
repository shares the limit of `GITHUB_TOKEN`. So `ci-drop-caches`,
`image-deps-manifest`, `ci-title-and-description` and CodeQL then fail
until it resets.
`forge/fuzz_code_change.py` describes the listing.

Every `build_fuzzers` keeps every target, for the same reason (`keep-unaffected-fuzz-targets`). To drop some, it would search the
artifacts for a coverage report.

The four lint jobs each read one kind of file, and each runs when the
change touches a component it reads:

- `lint-cpp` runs the file validators on the C++ sources and what builds
  them, clang-format, clang-tidy with umbra's rules and the description
  blocks, then checks the target graph. On a pull request whose components
  allow it, clang-tidy analyzes only the translation units that its files
  affect. It analyzes every one when the
  pull request changes what they all depend on. That is the build, the
  image, the submodules, a linter's configuration or rules, or the scripts
  that select the files and run the linters.
- `lint-python` runs the file validators, pyink, isort and pylint on every
  Python file.
- `lint-workflows` runs the file validators, actionlint and the checks of
  the embedded Python on every workflow.
- `lint-docs` runs the file validators on every tracked file, which read
  the documents and the comments of the code, and checks `CLAUDE.md`
  against what it copies. It needs only Python 3, so it runs on the runner,
  without the deps image.

The nightly run and a release pull request run the four on every file. A
push to `develop` or `main` lints nothing.

## Third-party dependencies

- Dependencies are git submodules under `third_party/`, pinned to official
  release tags. They are never patched in-tree. Patches live in a dedicated
  directory, and the build applies them.
- The versions manifest, `third_party/versions.md`, lists the name, path,
  tag, commit and license of each submodule. Update a submodule's row in
  the same commit that moves the submodule. The CI `deps-third-party` job
  checks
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
- The NVIDIA development stack (CUDA, the OptiX headers, the OptiX
  Toolkit) is not a submodule. It is prebuilt downloads, each pinned by
  version and SHA-256 in the `nvidia` stage of
  `docker/toolchain.Dockerfile`. They are listed under "Proprietary
  build-time downloads" in `third_party/versions.md`. A library of NVIDIA's
  that umbra takes up comes in the same way
  (docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md). Nothing
  of the stack is compiled into umbra except the CUDA runtime and the OptiX
  Toolkit's headers, whose license the install ships. The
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
- The images of the PostgreSQL and MariaDB servers that
  `check-penumbra-databases` starts are pinned in `ci.yml`, by tag and
  digest. Nothing we ship holds them, and no bot moves them. For a newer
  release, change both by hand, and the versions that
  `apps/penumbra/README.md` says are tested.
- penumbra's Python packages are pinned in `apps/penumbra/requirements.txt`.
  `third_party/versions.md` lists the license of each. `psycopg-binary`
  contains OpenSSL and other libraries that no scan of the image sees. Watch
  psycopg's releases for their fixes.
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
    the cuRAND and OptiX headers, the OptiX Toolkit), ISPC, and the
    prebuilt tools (git-cliff, git-flow-next, actionlint, ShellCheck, scc,
    ctcache).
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
  - Grype checks the SBOMs of the images, their Ubuntu packages included:
    `scan-umbra-image` that of umbra's image of each architecture, and
    `scan-penumbra-image` that of the penumbra image. For the nightly run
    and a release pull request, the images are the ones that the run
    builds. For a dispatch, they are the latest release's.
  - The NVIDIA downloads are in no open database, and nothing scans them.

  A dispatched run does not fail on a finding. The nightly run and a
  release pull request do: the scan's job fails, and so `ci-gate`. The nightly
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
  the same reason. `python3 -m forge deps --vulnerability-ignores`, the
  workflow's `deps-vulnerability-ignores` job, fails on an entry without
  them.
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
  - A push runs only the analyses of the languages it changes, which its
    `ci-changes` job tells with `ci --changes`. A merge of documents alone
    runs none, and the weekly analysis covers every language.
  - Only a newer analysis of the same language, on the same branch or pull
    request, cancels an analysis. It reads the whole tree, so it covers what
    the older one would find. After several merges in a row, the last one that
    changes a language gets its analysis. Each analysis job has a concurrency
    group of its own for this, and the workflow has none. Of two pushes a few
    seconds apart, the older one's analysis may start last and cancel the
    newer one's. The weekly analysis covers that case.
  - Code scanning also lists an analysis for a cancelled job. It holds the
    error "unsuccessful execution" and no rule, and is no finished analysis.
- The `scorecard` workflow rates the supply-chain practices of the
  repository with OpenSSF Scorecard. It runs every week, when a branch
  protection rule changes, and on demand. No push starts it: a merge seldom
  changes the score. Each finding is a code scanning alert. The results
  published to api.scorecard.dev serve the README badge.
- The deps workflow starts on a push that changes third-party, Docker or
  dependency build inputs, or the module that hashes them into the tag
  (`forge/layer_image.py`) with the modules it imports. Its first job,
  `image-published`, tells which layers miss a published image
  (`python3 -m forge image --missing`), and the run builds only those. It
  builds each image twice, natively, on an amd64 and on an arm64 runner,
  each with its own build cache. It publishes the image as the manifest
  list of the two platform images.
- When the `umbra-deps` tag changes, the deps workflow commits the new pin
  in `.devcontainer/devcontainer.json` to the branch. GitHub signs that
  commit. Pull it before pushing again. The CI `ci-conventions` job fails
  while the pin is stale.
- A commit made by a workflow starts no workflow run. CI for a push that
  changes an image input fails until the deps workflow publishes the image.
  So the deps workflow's last job, `deps-pin-devcontainer`, dispatches the
  ci and pull-request workflows on the branch when CI has something new to
  check. It runs `gh workflow run ci.yml --ref <branch>`, and the same with
  `pull-request.yml`:
  - after committing the pin, when the pin changed;
  - when the run published an image, which CI may have lacked;
  - when the last ci run of the branch's head failed for want of the
    image: its `image-deps` job failed.

  Otherwise it dispatches nothing, since a run of the head is there
  already. The dispatched jobs have the same names as on a pull request.
  They report on the branch's head, which heads the pull request. The
  dispatched `ci-conventions` and `ci-title-and-description` jobs check the
  branch's open pull request (found with `gh pr list --head <branch>`).
  When there is none, `ci-conventions` checks only the image pin. Dispatch
  both workflows the same way whenever a branch's head has no run of them.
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
   bit for bit. CI's `audit-umbra-repeatable` job runs it too, on the pull
   request into `main`. A difference names the files that differ: find
   what the build put into them, such as a date or a path, and fix it
   before the release.
6. Change `examples/showcase.usda` to show what the release adds, and run
   `python3 -m forge release --showcase`. It renders the scene into
   `docs/images/showcase.png`, the README's image. Commit both.
7. Open a pull request into `main`. CI runs it in the `release` profile:
   every job of the `nightly` profile, on both architectures and whatever
   files it changes, and the `release-branch` job (see [Continuous
   integration](#continuous-integration)). `ci-gate` needs them all. These
   jobs check the release:
   1. The CI `release-branch` job checks that the branch version equals
      the CMake project version and git-cliff's bumped version. It checks that
      `vX.Y.Z` is not tagged yet, and that the changelog has a dated
      section for it. It checks that every existing release tag is signed.
   2. The CI `release-umbra-image` jobs, one per architecture, each build
      the release image, `docker/umbra.Dockerfile`, natively, without
      publishing it. The build argument `UMBRA_COMMIT` gives umbra the
      commit, since the image's build has no git checkout.
   3. `python3 -m forge release --image` checks the image. It runs as UID
      65532, which owns `/work`, with no shell and no package manager. It
      has the GPU module on both architectures. The command runs
      `umbra version --build-options`, `umbra devices` and `umbra render`
      in it, without a GPU.
   4. Each job writes what the GitHub Release can carry without
      publishing: its image's SBOM and the release notes. It does so with
      `python3 -m forge release --assets`, and keeps them as the run's
      `release-assets-<arch>` artifact.
   5. The CI `release-penumbra-image` jobs, one per architecture, each
      build penumbra's wheel (`python3 -m forge release --wheel`), and from
      it the penumbra image, `docker/penumbra.Dockerfile`. The wheel records
      the same commit as umbra's image, through `UMBRA_COMMIT`. penumbra
      refuses a job whose image holds umbra of another build.
   6. `python3 -m forge release --penumbra-image` checks the penumbra
      image. It runs as UID 65532 from `/var/lib/penumbra`, and penumbra is
      of the CMake project version. Its one program is Python, with no
      shell, no package manager and no container engine. The engine and
      the agent start in it.
   7. `python3 -m forge release --penumbra-sbom` writes the penumbra
      image's SBOM. The assets keep it with the wheel, as the run's
      `release-penumbra-assets-<arch>` artifact.
   8. The CI `audit-umbra-repeatable` job builds the release preset twice
      and compares the installs, as step 5 does.
   9. The CI `fuzz` job fuzzes every target under ASan and under UBSan.
   10. The CI `vulnerabilities` job scans the submodules, and each image
       through the SBOM that its `release-umbra-image` or
       `release-penumbra-image` job keeps. A finding fails
       the job: fix it or ignore it with its reason (see [Third-party
       dependencies](#third-party-dependencies)).
8. Once CI passes, merge the pull request with **Create a merge commit**.
   Then create the signed annotated tag `vX.Y.Z` on that merge commit of
   `main` (`git tag -s`), and push the tag. The tag need not wait for the
   `ci` run of the merge: the release workflow waits for it.

   Only the run of the push to `main` counts. A release merge may change an
   input of the deps workflow. When that workflow publishes an image, it
   dispatches CI on `main`
   (see [Third-party dependencies](#third-party-dependencies)). The
   dispatched run cancels the push's run, since the newer run of a branch
   cancels the older. The release workflow's `release-tag` job then fails,
   and names the cancelled run. To publish:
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
   nightly job nor `release-branch`.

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
2. The `release-umbra-image` jobs run one per architecture, each on a
   runner of that architecture. Each job:
   1. builds the release image on the pinned deps image;
   2. pushes it to `ghcr.io/<owner>/umbra` by digest, untagged;
   3. checks it with `python3 -m forge release --image`;
   4. writes its SPDX SBOM with `python3 -m forge image --sbom`;
   5. signs it with cosign, keyless, under the workflow's identity;
   6. attests its SLSA build provenance and its SBOM.
3. The `release-umbra-index` job joins the two platform images into a manifest
   list (`python3 -m forge release --index`). It finds them by the digests their
   build provenances attest. It pushes the manifest list by digest, signs it and
   attests its build provenance. Only then does it tag the list `X.Y.Z`, `X.Y`,
   `X` and `latest`. It verifies the signature of each tag and of each platform
   image.
4. Beside them, the `release-penumbra-image` job builds penumbra's wheel, and
   from it the penumbra image for both architectures in one build. The arm64
   image builds under QEMU, since it compiles nothing. The job pushes the
   image's index to `ghcr.io/<owner>/penumbra` by digest, and checks it. It
   writes its SBOM, signs and attests it, and tags it as umbra's.
5. Last, `python3 -m forge release --github` creates the GitHub Release of the
   tag. It runs in `release-github`, the only job that may write the
   repository's contents. The release notes are the version's section of the
   changelog. `python3 -m forge release --assets` gathers the release's assets:
   - the Sigstore bundles of the build provenance and of the signature, of
     the manifest list and of each platform image;
   - the SBOM of each platform image;
   - the penumbra image's SBOM and penumbra's wheel.

The README's [Verify the image](../README.md#verify-the-image) section
shows how to verify them.

Hotfixes follow the same steps from `main` with `hotfix/X.Y.Z`.
