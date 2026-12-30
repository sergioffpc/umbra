# Contributing to Umbra

Thank you for your interest in Umbra. This document describes how umbra is
developed. A tutorial first takes you from a fresh machine to a pull
request. Reference sections then give the rules every change must satisfy.
By participating you agree to follow the
[Code of Conduct](CODE_OF_CONDUCT.md).

Before changing code, read [docs/architecture.md](docs/architecture.md). It
explains how umbra works and how it is built. Read
[GLOSSARY.md](GLOSSARY.md) too: the code and the documents use its terms.

All code, comments, documentation, commit messages, issues and pull requests
are written in English.

## Contents

- [Your first contribution](#your-first-contribution)
- [Repository layout](#repository-layout)
- [Environment](#environment)
  - [GPU hosts](#gpu-hosts)
  - [Apple silicon](#apple-silicon)
  - [Viewing images](#viewing-images)
  - [Clipboard](#clipboard)
  - [Reading movies](#reading-movies)
  - [Playing movies](#playing-movies)
- [Daily commands](#daily-commands)
- [Writing code](#writing-code)
  - [Safety rules](#safety-rules)
  - [Math](#math)
  - [Documentation](#documentation)
  - [Writing](#writing)
  - [Testing policy](#testing-policy)
- [Proposing changes](#proposing-changes)
  - [Git flow](#git-flow)
  - [Commit messages](#commit-messages)
  - [Signed commits and tags](#signed-commits-and-tags)
  - [Developer Certificate of Origin](#developer-certificate-of-origin)
  - [Git hooks](#git-hooks)
  - [Claude Code settings](#claude-code-settings)
  - [Pull requests](#pull-requests)
- [Releases](#releases)
  - [Compatibility policy](#compatibility-policy)
  - [Symbolizing a crash report or the thread stacks](#symbolizing-a-crash-report-or-the-thread-stacks)
- [Reporting issues](#reporting-issues)
- [License](#license)

## Your first contribution

These steps work on any Linux x86-64 host. They also work on a Mac with
Apple M1 or later, through Podman's Linux machine (see
[Apple silicon](#apple-silicon)). A GPU and a display are optional. Each
step links to the reference section that explains it in full.

1. **Install the tools.** Install rootless Podman, and VS Code with the Dev
   Containers extension. In your VS Code user settings, set
   `"dev.containers.dockerPath": "podman"`.

2. **Log in to the GitHub Container Registry.** The devcontainer's image is
   a private package. Log in with a personal access token that has
   `read:packages`, or with the token of a logged-in `gh`
   (see [Environment](#environment)):

   ```sh
   podman login ghcr.io --compat-auth-file ~/.docker/config.json
   ```

3. **Clone and open the devcontainer.** Create `/srv/assets` on the host:
   the devcontainer mounts it, and does not start without it
   (see [Environment](#environment)). Clone the repository, open it in VS
   Code, and run "Dev Containers: Reopen in Container". The first start
   pulls the image and configures the debug build. It also sets up the git
   hooks and commit signing for you.

   ```sh
   sudo install -d -o "$USER" /srv/assets
   git clone https://github.com/sergioffpc/umbra.git
   ```

4. **Build and test.** In the devcontainer's terminal:

   ```sh
   python3 -m forge check
   ```

   It builds the debug preset and runs the tests
   (see [Daily commands](#daily-commands)).

5. **Render the reference scene.**

   ```sh
   build/debug/bin/umbra devices
   build/debug/bin/umbra render examples/cornell_box.usda
   ```

   The render writes `cornell_box.exr` in the repository's root, which git
   ignores. Open it with any OpenEXR viewer on the host.

   > Want to watch renders in tev as they render? Install it on the host:
   > see [Viewing images](#viewing-images).
   >
   > Have an NVIDIA GPU? Set up the host so the devcontainer sees it, and
   > `umbra devices` lists `gpu0`: see [GPU hosts](#gpu-hosts).

6. **Pick an issue and branch.** Choose an issue. For anything beyond a
   small fix, open one first. Then branch from `develop` with a git flow
   name (see [Git flow](#git-flow)):

   ```sh
   git switch -c feature/<issue>-<short-name> origin/develop
   ```

7. **Make your change.** Before writing code, read
   [Writing code](#writing-code). Its safety, math and documentation rules
   apply to every line, and the hooks and CI enforce most of them. Run the
   checks CI runs before you open the pull request:

   ```sh
   python3 -m forge format
   python3 -m forge check --all
   ```

8. **Commit.** Every commit is a Conventional Commit. It is
   cryptographically signed, and signed off under the DCO (see
   [Commit messages](#commit-messages),
   [Signed commits and tags](#signed-commits-and-tags) and
   [Developer Certificate of Origin](#developer-certificate-of-origin)).
   The devcontainer signs for you, and `-s` adds the sign-off:

   ```sh
   git commit -s -m "fix(core): <what the change does>"
   ```

9. **Push and open the pull request.** Push the branch and open the pull
   request against `develop`. Give it a Conventional Commit as its title,
   and fill in the template (see [Pull requests](#pull-requests)):

   ```sh
   git push -u origin feature/<issue>-<short-name>
   gh pr create --base develop
   ```

10. **Read CI.** Every required job must pass before the pull request is
    squash-merged. When a job fails, its log names the check and the file.
    Fix it and push again.

## Repository layout

A directory under `src/` is a group of modules, and `movie` is a module of
its own. A module's public headers are under
`include/umbra/<group>/<module>/`, and its README states its responsibility.
[docs/architecture.md](docs/architecture.md#5-building-block-view)
describes the modules and how they fit together. The rest of the
repository:

| Path | Contents |
| --- | --- |
| `apps/umbra/` | The `umbra` executable. `main.cc` holds the global options and the dispatch to a command. `command_line.{h,cc}` is the parser. `commands/` has one file per command, with its options and its run. `render` has its request (`render_request`) and its plan (`run_plan`) beside it. Beside them are the parts the commands share: devices, report, tev, movies and the render node's stage. The run directory belongs to the module `directory` (`src/coordinator/directory/`), and the checkpoint file to `checkpoint` (`src/coordinator/checkpoint/`) |
| `apps/penumbra/` | penumbra, umbra's render farm manager. It is a Python project (`pyproject.toml`) with its package `penumbra/`. Its dependencies are pinned by hash (`requirements.txt`). Its tests are in `tests/`, as unittest modules `*_test.py`. CMake does not configure it, and the C++ checks leave it out |
| `tests/<group>/<module>/` | GoogleTest tests, mirroring the module tree of `src/`. The test doubles and helpers they share live here too, never in `src/`, `include/` or `apps/` (see [Testing policy](#testing-policy)). Most bridges of `src/base/bridge/` have no tests of their own: the tests of the modules that call them exercise them. Code of a bridge that two modules share is tested under `tests/base/bridge/<dependency>/`, such as the OpenUSD bridge's render settings reader. `tests/references/` holds the reference scenes, their reference images and the tests that compare them |
| `examples/` | Example USD scenes to render |
| `fuzz/` | libFuzzer targets of umbra's own parsers, with their seed corpora |
| `bench/<group>/<module>/` | Google Benchmark benchmarks, informative only, mirroring the module tree. `bench/fixtures/` holds their synthetic scenes. `bench/README.md` says how they are run and compared |
| `cmake/` | CMake modules (compiler, warnings, safety, sanitizers, hardening, build info) |
| `checks/` | Validators shared by the git hooks and CI, and the drivers of the linters |
| `forge/` | Developer and CI commands over the CMake presets and the checks |
| `sanitizers/` | Sanitizer suppressions and default options |
| `third_party/` | Submodules, dependency build, patches and the versions manifest |
| `docker/` | Container image definitions |
| `docs/` | The architecture and the ADRs (`docs/adr/`). How the repository is maintained (`docs/maintaining.md`: CI, dependencies, releases). The security requirements and assurance case (`docs/security.md`). The rendering references (`docs/references.md`). The architecture review and the property reviews (`docs/reviews/`) and the agents' instructions (`docs/agents/`) |
| `.devcontainer/` | Devcontainer configuration |
| `.githooks/` | Python git hooks |
| `.clusterfuzzlite/` | The ClusterFuzzLite build of the fuzz targets |
| `.github/` | Workflows, issue forms and repository metadata |
| `.claude/` | Claude Code's project settings, and the skills of the architecture review and the property review (see [Claude Code settings](#claude-code-settings)) |
| `.vscode/` | VS Code's settings, tasks and launch configurations |
| `.out-of-scope/` | The requests decided against, one file each, with the reason |

## Environment

**The devcontainer is the only supported environment.** Builds outside it are
not supported. Issues that cannot be reproduced inside it are closed.

umbra targets Linux on x86-64 and on arm64. Each is built natively, never
cross-compiled or emulated
([ADR 0029](docs/adr/0029-linux-arm64-is-a-native-target.md)). The build
machine's processor chooses `UMBRA_ARCH`: `x86-64-v3` on x86-64 and
`armv8.2-a+fp16+dotprod+rcpc` on arm64. The build gives it to `-march`, for
umbra and every dependency layer
([ADR 0060](docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md)).

ISPC compiles Open Image Denoise's CPU kernels, and does not see that flag.
On arm64 it gets its own CPU, `--cpu=cortex-a78`, the core with the
baseline's features (`third_party/config/oidn.cmake`).

Neither the baseline nor the Apple M1 has SVE, but GitHub's arm64 runners
do. So CI fails when a library of the arm64 deps image uses SVE outside the
functions it selects at run time after detecting it
(`python3 -m forge audit --no-sve`).

An NVIDIA GPU is optional, on x86-64 and arm64; see [GPU hosts](#gpu-hosts).
[Your first contribution](#your-first-contribution) walks through setting
it up.

The devcontainer pulls a prebuilt image, pinned by content hash in
`.devcontainer/`. Every machine and every CI run thus uses the same LLVM
toolchain (clang, libc++, compiler-rt, libunwind, lld, lldb). Its version
is the tag of the `llvm-project` row of `third_party/versions.md`. They
also use the same third-party libraries. You never compile the toolchain
locally. The image's build tools are CMake, Ninja, ccache and
pkg-config. `PKG_CONFIG_PATH` points pkg-config at the `.pc` files of
`/opt/umbra`, so `pkg-config --cflags --libs OpenImageIO` gives a
library's flags. The pinned tag is a manifest list of two images,
`linux/amd64` and `linux/arm64`. The deps workflow builds each natively,
and Podman pulls the one of your machine's architecture.

Nothing depends on a GCC runtime. CI fails when any binary of the
toolchain, of the dependencies or of an umbra build tree needs libstdc++,
libgcc_s or GCC's libatomic (`python3 -m forge audit --no-gcc-runtime`).

The image also carries the NVIDIA development stack under `/opt/cuda`, on
both architectures: CUDA 13.5 (nvcc, cudart, CCCL), the OptiX 9.1
headers and the OptiX Toolkit's shader utilities. They come from NVIDIA's
`linux-x86_64` archives on amd64 and `linux-sbsa` on arm64
([ADR 0062](docs/adr/0062-gpu-devices-on-both-architectures.md)). nvcc
compiles device code only, with clang as its host compiler. The GPU
backend is a module, `libumbra-gpu.so`, that umbra loads at run time. CI
fails when any binary other than such a module needs the CUDA driver,
`libcuda.so.1` (`python3 -m forge audit --no-libcuda`).

Those NVIDIA tools are not redistributable, so the image is a **private**
package. Log in to the GitHub Container Registry before opening the
devcontainer, with a personal access token that has `read:packages`:

```sh
podman login ghcr.io --compat-auth-file ~/.docker/config.json
```

If the host's `gh` is logged in with the `read:packages` (or `write:packages`)
scope, its token works too:

```sh
gh auth token | podman login ghcr.io --username "$(gh api user --jq .login)" \
    --password-stdin --compat-auth-file ~/.docker/config.json
```

The Dev Containers extension reads only `~/.docker/config.json`. It never
reads Podman's own login file, which lives in `$XDG_RUNTIME_DIR` and is
gone after a reboot. Podman reads `~/.docker/config.json` too.

The devcontainer is set up for VS Code Dev Containers on rootless Podman.
It maps your host user onto the container's non-root `dev` user (keep-id
user namespace), so workspace files keep your ownership. It allows ptrace
with an unconfined seccomp profile, so that lldb and the sanitizers work.
It lifts Podman's default limit of 2048 processes and threads per container
(`--pids-limit=-1`). On a host of many CPUs, the tests of a parallel run
start more threads than that.
When it is created it:

- installs the git hooks (`git config core.hooksPath .githooks`);
- enables SSH commit and tag signing in the repository's local configuration
  (`gpg.format ssh`, `commit.gpgsign`, `tag.gpgsign`);
- configures the debug CMake preset;
- installs the GitHub CLI (`gh`, a release pinned by version and SHA-256, in
  `~/.local/bin`) and Claude Code (Anthropic's native installer), with the
  `mattpocock-skills` plugin that `.claude/settings.json` enables. These
  developer tools are never part of the CI images.

Your Claude Code and `gh` logins live in the named volumes `umbra-claude` and
`umbra-gh`, so they survive rebuilds.

The devcontainer mounts the host's `/srv/assets` at the same path, for
reading and writing. It is the place for the scenes and textures kept
outside the repository: a path under it names the same file on the host and
in the container. The directory must exist on the host. Without it, the
devcontainer stops before it starts, and says how to create it.

umbra requires `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`. Without it,
OpenUSD may name a stage's native instance prototypes differently in each
process. The render nodes of a cluster then disagree on them. umbra's
working commands stop with a usage error when the variable is not set
(`apps/umbra/main.cc`).

umbra cannot set the variable from `main`. OpenUSD reads each of its
settings once, as its libraries load, before `main`, and keeps the value.
A `TfSetenv` in `main` thus reaches neither the process nor the child of
its fork. The variable is therefore set where umbra is started:

- the devcontainer's `containerEnv`;
- the deps and release images (`ENV`);
- every test, through `umbra_add_test` (CTest's `ENVIRONMENT`,
  `cmake/UmbraModules.cmake`);
- the macro benchmarks (`forge/bench_macro.py`).

A shell outside them needs
`export USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`. See Determinism in
[docs/architecture.md](docs/architecture.md#determinism). Beside it, the
devcontainer, the images and the tests set `TF_ENV_SETTING_ALERTS_ENABLED=0`.
It silences the banner OpenUSD prints at every start for a setting the
environment overrides.

VS Code gets clangd (live clang-tidy, background index, no header insertion,
format on save), lldb-dap and CMake Tools. Microsoft's C/C++ extension is
opted out and its IntelliSense disabled. `.clangd` also attaches the static
index of the third-party sources shipped in the image. Go to Definition and
Find References thus reach into the dependencies' implementations.

### GPU hosts

The GPU is optional. The same devcontainer configuration starts on a host
without one, and umbra then reports no GPU executor. A host can have an
NVIDIA GPU of the RTX 5070 Ti class (`sm_120`) or newer. The devcontainer
sees it once the host is set up. This holds on x86-64 and on an arm64
server or workstation alike, such as an Ampere Altra or AmpereOne:

1. Install the NVIDIA driver, R590 or newer, which OptiX 9.1 needs. (An
   R580 driver loads CUDA but not OptiX 9.1.) The driver's OptiX compiles
   the module's programs from the PTX of nvcc 13.5. An R615 driver reads
   that PTX.
2. Install the NVIDIA Container Toolkit, 1.18 or newer. Its
   `nvidia-cdi-refresh` service writes the CDI specification of your GPUs
   to `/var/run/cdi/nvidia.yaml`. It rewrites the file after every driver
   update. Do not also generate one in `/etc/cdi`. That copy goes stale on
   the next driver update, and the container then fails to mount the
   driver's libraries. After a driver update, reboot before rebuilding the
   container, so that the loaded kernel module matches the driver's
   libraries:

   ```sh
   nvidia-smi    # fails with "Driver/library version mismatch" until then
   ```

3. Give your rootless Podman containers the GPUs, in
   `~/.config/containers/containers.conf`:

   ```toml
   [containers]
   devices = ["nvidia.com/gpu=all"]
   ```

   This applies to every container of your user on the host. Never add
   `--device` to the devcontainer's `runArgs`: hosts without a CDI
   specification then fail to start it. The devcontainer's
   `NVIDIA_DRIVER_CAPABILITIES` include `graphics`, which mounts the
   driver's OptiX runtime.

4. Rebuild the devcontainer and check: `nvidia-smi -L` lists the GPU,
   and `build/debug/bin/umbra devices` lists the GPU as `gpu0`.

### Apple silicon

On a Mac with Apple M1 or later, the devcontainer runs the `linux/arm64`
image natively. It runs in the Linux virtual machine of Podman, without
Rosetta or emulation
([ADR 0029](docs/adr/0029-linux-arm64-is-a-native-target.md),
[ADR 0060](docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). The
build compiles the GPU module as on any other machine, but the devices are
CPUs only. Podman's virtual machine has no NVIDIA GPU, and Metal does not
reach a Linux container.

1. Install Podman, and create and start its machine. It runs the containers,
   so give it most of the Mac's cores and memory:

   ```sh
   podman machine init --cpus <cores> --memory <MiB>
   podman machine start
   ```

2. Log in to the GitHub Container Registry, set
   `"dev.containers.dockerPath": "podman"` in VS Code, and open the
   devcontainer as in [Your first contribution](#your-first-contribution).
   Podman pulls the arm64 image of the pinned manifest list.

You never need to build the images: the deps workflow publishes both
architectures. You may build them anyway, for example to try a change to
a Dockerfile or a dependency before the workflow runs. Build them in the
machine, from the repository's root on the Mac, which needs Python 3 and
git-lfs there. Each image is built for the machine's architecture, arm64.
The toolchain image builds LLVM, and the deps image builds every
dependency, so each takes hours on a laptop:

```sh
python3 -m forge deps --checkout-submodules toolchain
python3 -m forge deps --checkout-submodules deps
podman build -f docker/toolchain.Dockerfile --target toolchain \
    -t localhost/umbra-toolchain:local .
podman build -f docker/deps.Dockerfile --target deps \
    --build-arg TOOLCHAIN_IMAGE=localhost/umbra-toolchain:local \
    -t localhost/umbra-deps:local .
```

To open the devcontainer on that image, point the `"image"` line of
`.devcontainer/devcontainer.json` at `localhost/umbra-deps:local`. Then run
"Dev Containers: Rebuild Container". Never commit that line: CI fails
while the pin is not the image of the current inputs.

### Viewing images

The image carries no image viewer
([ADR 0082](docs/adr/0082-viewers-run-on-the-host.md)). If you want one,
install [tev](https://github.com/Tom94/tev) on the host, from its releases
or your system's packages. tev is an HDR image viewer built for comparing
renders. The devcontainer shares the repository with the host, so tev opens
the files of `output/` where they are. `tev image.exr` opens every channel
and layer of an EXR, and `tev a.exr b.exr` lets you diff the two.

umbra in the container streams the frames to a tev on the host while they
render. [Watching a render](apps/umbra/README.md#watching-a-render) says
how to reach the host's tev from a container.

### Clipboard

The terminal has a clipboard through `xclip`, which the image carries. On
an X11 host, VS Code's Dev Containers extension forwards the display. It
copies the X server's cookie into `~/.Xauthority`, so `xclip` works with no
further setup.

### Reading movies

The image carries ffprobe, which reads the movies `umbra encode` writes.
It shows a movie's streams and container: the codec, the size, the rate,
the frame count and the color metadata.

```sh
ffprobe -v error -show_streams -show_format output/shot/final/shot-beauty.mp4
```

ffprobe reads MP4 and AV1 alone, and decodes no frame. The dependency build
makes it with FFmpeg's libraries, as it makes oiiotool with OpenImageIO's
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).

### Playing movies

The image carries no movie player
([ADR 0082](docs/adr/0082-viewers-run-on-the-host.md)). If you want one,
install [mpv](https://mpv.io/installation/) on the host, from your system's
packages. It plays the AV1 movie that `umbra encode` writes, from `output/`
on the host:

```sh
mpv --loop-file=inf output/shot/final/shot-beauty.mp4
```

These keys and options help judge a path-traced movie:

- `i` shows the stats: the codec, the pixel format, the primaries and the
  transfer, the rate and the dropped frames.
- `.` and `,` step one frame forward and back. `--pause --start=<time>`
  opens on one frame. Noise that a denoiser leaves then shows as it crawls
  from frame to frame.
- `--loop-file=inf` replays a short shot.

On an SDR display, mpv tone-maps the movie's HDR10 to the display.

## Daily commands

`forge` runs the CMake presets and the shared checks, as
`python3 -m forge <command>` from the repository root:

```sh
python3 -m forge build                # debug build
python3 -m forge check                # build and run the tests
python3 -m forge check --label gpu    # the tests that need a GPU
python3 -m forge check --filter PixelFilter   # the tests whose name matches
python3 -m forge check --since develop        # the tests a change needs
python3 -m forge build --preset release
python3 -m forge check --preset asan  # the tests under ASan + UBSan
python3 -m forge fuzz                 # fuzz umbra's own parsers, 60 s each
python3 -m forge bench                # run the benchmarks, file the results
python3 -m forge bench --compare HEAD~1 HEAD   # compare two commits' results
python3 -m forge format               # format the C++ and Python sources
python3 -m forge stats                # count the lines of the sources
python3 -m forge check --penumbra     # penumbra's tests
python3 -m forge check --references   # rewrite the reference images
python3 -m forge check --all          # everything to run before a pull request
python3 -m forge lint --json lint.json        # the failures as JSON records too
python3 -m forge check --junit junit.xml      # the tests' JUnit report too
```

A build ends with ccache's report of its own compiles: the hits, the misses
and the hit rate. The report leaves out the builds of the other worktrees,
which share the cache.

forge has one command per domain. Each way to run a command is one of its
flavors, selected by an option:

- `check --preset asan` builds and tests the ASan preset;
- `bench --compare` compares two runs instead of running the benchmarks;
- `clean --all` removes the build trees instead of cleaning them.

Two flavors are a usage error, which exits 2. So is a flavor with an
option it does not take, such as `check --all --preset asan`.

`check --filter REGEX` and `check --since BASE` narrow a run. They combine
with any preset and label, and with each other. They build only the test
executables they run.

- `--filter` runs the tests whose CTest name matches, and fails when none
  does.
- `--since` runs the tests that the files changed since the commit `BASE`,
  in the working tree, can affect (`forge/test_selection.py`). A change
  reaches a test through the includes, through the targets that compile a
  changed file, and through the targets that link them or are built after
  them.

A change to the build configuration or the image runs every test. So does
a change to a file the graphs cannot place, such as a scene a test reads.
A change that reaches no test runs none, and says so. A narrowed run is
the fast loop while writing, never the gate: the git hooks and CI run
every test.

`check` runs the tests in parallel, one per CPU that the process may use.
forge passes that count to ctest, so the hooks, CI and every preset run
the same way. A bare `ctest --preset debug` runs one test at a time; add
`-j` to run them in parallel.

`python3 -m forge help` lists the commands, each with its flavors. So do
`--help` and no command at all. The list marks `(CI)` the flavors only CI
runs. `python3 -m forge help <command>` (or `<command> --help`) says what
each flavor does and derives, with its options and an example.

The checks print their failures for a person. On request, they write them
for a program too. `lint --json FILE` (`-` for stdout) writes every failure
of the lint as a JSON array of records, whichever check found it. The array
is empty when nothing failed. lint stops at the first of its checks that
fails, so the records are those of the checks that ran. A record has four
fields:

- `file`: the path from the repository root, or `null`;
- `line`: the line, from 1, or `null`;
- `rule`: the validator's or the check's own name. It is one of:
  - a validator's module name, such as `spdx`, `nolint`, `branch_name` or
    `commit_message`;
  - `formatting`;
  - a clang-tidy check, such as `bugprone-unused-return-value`;
  - one of umbra's rules, a custom check of clang-tidy, such as
    `custom-umbra-bool-parameter`;
  - a pylint symbol or an actionlint rule;
  - the name of a tool that failed without a finding, such as `clang-tidy`;
- `message`: what is wrong.

A failure about no file or no line has `null` there. Examples are a branch
name, a commit message, or a whole kind of sources not formatted. The
option changes neither what is printed on stderr nor the exit status. With
`-`, stdout holds the records alone, and what the tools print there goes to
stderr.

A validator run alone takes the same option and writes the same records:
`python3 -m checks.<validator> --json FILE`. `checks.conventions` runs
every file validator. `check --junit FILE` has ctest write its JUnit report
of the run. The report has one result per test, with its output, a test
that timed out or crashed included. `lint --summary FILE` and
`check --summary FILE` turn the records or the report into a Markdown table
of the failures. Each row has its file and line. The table goes in a CI
job's summary, or is printed.

`python3 -m forge completion bash` prints the bash script that completes
`python3 -m forge` and the alias `forge`. It completes the commands, their
flavors and options. It also completes the values of the options with a
fixed set: the presets, the CTest labels, the bench suites and the shell.
The devcontainer installs the script, with the alias, in `~/.bashrc`.
Elsewhere, write the script from the repository root and source it from
`~/.bashrc`:

```sh
python3 -m forge completion bash > ~/.local/share/forge/forge.bash
echo 'alias forge="python3 -m forge"' >> ~/.bashrc
echo 'source ~/.local/share/forge/forge.bash' >> ~/.bashrc
```

The alias, like `python3 -m forge`, runs from the repository root.

The devcontainer completes umbra in bash too. `~/.bashrc` sources a loader.
The first time a shell completes `umbra`, the loader asks that umbra for
its script, `umbra completion bash`. That umbra is `build/debug/bin/umbra`,
or any other build. A new shell picks up the options of the umbra built
last.

Every preset compiles through ccache, which the image carries, when the
build finds it (`cmake/UmbraCompiler.cmake`). A file compiled before with
the same source, flags and compiler is taken from the cache instead of
compiled again. Switching branches or presets thus rebuilds only what
differs. The devcontainer sets ccache's base directory to `/workspaces`,
so ccache keys an object by paths relative to its build tree. A new
worktree then takes the objects another tree compiled. The compiler sees
those relative paths too. Its errors name `../../src/...` from the build
tree, while the debug info and the logs name `src/...` from the root.
clang-tidy's cache strips the tree's root the same way. `ccache
--show-stats` shows its hits and size. The devcontainer gives the cache
30 GB, room for the builds of several worktrees and presets.

Every preset also loads the standard library's headers precompiled
(`cmake/UmbraPrecompiledHeaders.cmake`). The build parses them once, and
each compile loads the result instead of parsing them again: a debug build
from nothing takes about a third less time. A source still includes every
header it uses. The compiler does not notice a missing `#include` of the
standard library, but clang-tidy's misc-include-cleaner does, since the
linters read the commands without the precompiled headers.
`-DUMBRA_PRECOMPILE_HEADERS=OFF` builds without them.

CI runs through forge too: every step of the workflows that runs a command
is one forge command.
[Continuous integration](docs/maintaining.md#continuous-integration) lists
its jobs, the architectures each runs on, their caches and the jobs a pull
request runs.

## Writing code

### Safety rules

Umbra aims for as many safety guarantees as C++ allows: memory, thread,
lifetime, nullability, integer and conversion safety, and explicit
ownership. Compiler errors, clang-tidy, the hooks and CI enforce these
rules.

#### Errors and language features

- C++23 with compiler extensions off.
- Exceptions and RTTI are disabled. Errors are returned as
  `std::expected<T, Error>` with the project's `[[nodiscard]]` error type
  (or another error type where one fits).
- Results are must-use. Discarding any `std::expected` fails lint
  (`bugprone-unused-return-value`), and a cast to `void` does not silence
  it.
- Only two kinds of module are built with RTTI and exceptions:
  - the bridges, `umbra::base::bridge::<dep>` (under `src/base/bridge/` and
    `include/umbra/base/bridge/`);
  - the modules of the render frontend that include OpenUSD: `delegate`,
    `ies`, `commit` and `session` (under `src/render/frontend/`).
- A file whose includes reach oneTBB, directly or through umbra's own
  headers or OpenUSD's, keeps the default visibility in Release. Its `CMakeLists.txt`
  marks it with `umbra_keep_default_visibility(<target> <file>...)`.
  - Release compiles umbra with hidden visibility and whole-program
    vtables. Under them, `tbb::task_group::wait` returns before its tasks
    have run. `cmake/UmbraCompiler.cmake` says why.
  - The two kinds of module above keep the default visibility for every
    file, and need no mark.
  - `checks/default_visibility.py`, among the shared validators, fails a
    file that reaches oneTBB and is not marked, and a mark that is not
    needed. `python3 -m forge lint --only visibility` runs it alone. Pull
    requests build Debug alone, where a missing mark does not show.
- docs/adr/0032-a-bridge-is-not-a-gateway.md decides who may call a
  dependency. docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md
  decides what a bridge holds. `src/base/bridge/README.md` describes the bridges
  and their rules. Review checks them.

#### Memory and ownership

- `-Wunsafe-buffer-usage` is an error: no pointer arithmetic or raw
  indexing. Unsafe buffer access is allowed only between the unsafe-buffer
  begin/end macros of the safety header (`include/umbra/base/core/safety.h`).
  The region is **immediately preceded by a `// SAFETY:` comment**, which
  explains why the access is sound. The hooks and CI verify the comment.
- No raw `new`/`delete`/`malloc`/`free`, no C arrays.
- Follow the rule of five, and initialize everything. Mark
  single-argument constructors `explicit`.
- Make locals `const` by default. That includes a pointer that is never
  made to point elsewhere (`T* const`).
- Use-after-move is detected.
- An opaque handle of a C library, a typedef of a pointer that is never
  reseated, is `const` too. A `NOLINT(misc-misplaced-const)` says so.

#### Lifetimes

- A function that returns a reference, pointer, span or view derived from
  `this` or from a parameter **must** carry the lifetimebound macro. A
  function that stores a reference carries the lifetime-capture-by macro.
- Owner and pointer types use the gsl Owner/Pointer annotation macros. All
  safety macros live in the safety header and are prefixed `UMBRA_`.
- `-Wdangling` and the experimental lifetime-safety analysis are errors.
  The experimental and beta analyses sit behind the
  `UMBRA_EXPERIMENTAL_SAFETY` CMake option (ON). Turn it off only to work
  around a noisy compiler release.

#### Thread safety

- Shared mutable state is guarded by a capability, atomic, or `const`.
- Clang Thread Safety Analysis is an error. Annotate locks and guarded data
  with the capability, guarded-by, requires, excludes and acquire/release
  macros. ThreadSanitizer in CI is the runtime backstop.
- A field that a lock guards says so with the guarded-by macro. A function
  that needs the lock held carries the requires macro, and one that takes it
  the excludes macro.
- A field that a thread reads or writes without its lock says why that is
  sound, in its comment. Where the analysis sees such an access, the access
  goes through the smallest function that carries the
  no-thread-safety-analysis macro, so the analysis still checks every other
  access.
- Two locks nest when a thread takes one while it holds the other. They have
  a lock order, which the safety header explains, and the lock taken first
  says it. When one class or one header holds both locks, the lock declares
  the order with the acquired-before macro, and the analysis checks every
  function that takes both. Otherwise the lock's comment says which locks
  come after it. The comment names the file of each, or of the interface
  that hides it. The analysis reads one function at a time, so it does not
  check a call that takes the other lock inside. ThreadSanitizer reports two
  locks that the tests take in both orders.
- ThreadSanitizer targets umbra's own code. `sanitizers/tsan.supp`
  suppresses only reports from uninstrumented dependencies proven to cause
  false positives (`called_from_lib`). A comment before each entry
  justifies it.
- Call the core floating-point configuration function (FTZ/DAZ) first on
  every thread, tests included.

#### Nullability

- Every header wraps its declarations in the assume-nonnull begin/end
  macros, and the hooks and CI verify it. Pointers are non-null by default.
  The nullable macro marks nullable pointers.
- Nullability warnings are errors, and the clang analyzer nullability
  checks run. Test builds run the nullability sanitizer.

#### Integers, conversions and booleans

- Implicit narrowing, sign, 64-to-32, int, float and double-promotion
  conversions are errors: write an explicit `static_cast`.
- Test builds abort on signed and unsigned overflow, implicit conversion,
  shift, divide-by-zero and float-cast overflow. Intentional overflow (RNG,
  hashing) uses the wrapping arithmetic helpers of
  `include/umbra/base/quantity/wrapping.h` only.
- `bool` parameters and `bool` members are forbidden. So are
  `std::optional<bool>`, `std::vector<bool>` and `std::bitset` used as
  flags. Use an `enum class` with an explicit underlying type.
- `bool` is allowed only as a predicate return type, a local variable, or
  `std::atomic<bool>` for inter-thread signaling. Predicates start with
  `Is`, `Has`, `Can`, `Should`, `Contains` or `Equals`.
- Implicit conversions to `bool` are errors: compare explicitly.
- A value with a unit or an identity is typed by it
  (`docs/adr/0069-quantities-carry-their-unit.md`):
  - a quantity is a `quantity::Quantity<Unit, Rep>`
    (`include/umbra/base/quantity/quantity.h`);
  - an index or a count is an `Index<Tag>` or a `Count<Tag>`
    (`include/umbra/base/quantity/index.h`). The tags of a run's frames,
    products, passes and samples, of a render node's devices, and of what
    other components share, are in `include/umbra/base/quantity/numbered.h`.
    A tag that one module counts lives beside its concept, in that module;
  - a share is a `Fraction` (`include/umbra/base/quantity/fraction.h`);
  - a uniform number, the sampler's draw that an inversion turns into a
    choice, is a `UniformNumber`
    (`include/umbra/base/quantity/uniform_number.h`). It is not a share;
  - a duration of the host is a `std::chrono` duration. `.count()` appears
    only at a boundary;
  - a time of the devices' code is a `ShutterFraction` or a `FrameOffset`
    (`include/umbra/base/quantity/shutter_time.h`);
  - a USD time code is a `TimeCode`
    (`include/umbra/base/quantity/time_code.h`);
  - an identity is an `enum class`. A render node's id, a NUMA node and a
    CUDA ordinal are in `include/umbra/base/identity/identity.h`;
  - an exact ratio is a `Rational`
    (`include/umbra/base/quantity/rational.h`);
  - an IPv4 address, a port and a host's name are an `Ipv4Address`, a
    `Port` and a `HostName` (`include/umbra/base/identity/network.h`);
  - a version and a commit travel together as a `Build`
    (`include/umbra/base/core/build.h`).
- A raw integer that subscripts a container is a position, as
  `Index::Position` gives it, and is named so.
- A raw number or string stands only as a local, at a boundary, or where
  the value has no dimension by nature. A boundary is a dependency, or the
  encoders of the wire and of the files.
- A dependency with a bridge is fed typed values, which the bridge
  converts. No module but the bridges calls `.Value()` for it.
- umbra's unit rules, custom checks of clang-tidy, warn of a raw member,
  parameter or return type whose name says a unit or a role.
  `umbra-unit-geometry` warns of an angle or a length. `umbra-unit-time`
  warns of a duration or a time. `umbra-unit-field`, `umbra-unit-parameter`
  and `umbra-unit-return` warn of the others. They exempt the bridges and
  the encoders. They do not fail `forge lint`, with three exceptions:
  - `umbra-unit-geometry` fails in `math`, the render backend but
    `material`, the render frontend, and the frame render of `pipeline`;
  - `umbra-unit-time` fails in `src/`, `include/umbra/` and `apps/`;
  - `umbra-unit-identity` fails on a raw integer named for a frame, a pass,
    a product, the samples per pixel, an index, an ordinal, a session, a
    render node or a NUMA node. It does so in the `contract` modules but
    `stage_identity` and `stage_digest`, the `coordinator` modules, the devices,
    and the `network` modules but `discovery`.

  An exception is a `NOLINT` with its reason.
- `umbra-raw-arithmetic` fails on every raw arithmetic member or parameter
  of a public header in `include/umbra/`, whatever its name. A raw
  arithmetic type is a builtin number or a reference to one, character
  types included; `bool` has its own rules. The rule exempts the bridges,
  `base/quantity` and the encoders of the wire and of the files. Its other
  exceptions are listed in its query in `.clang-tidy`, each with its
  reason. A `NOLINT` does not suppress it: a new exception is a new entry
  in that list, reviewed with its pull request.

#### Shadowed names

- A name that shadows another is a compile error (`-Wshadow`): a local that
  hides a parameter, an outer local, a field or a global. In device code,
  nvcc's front end makes a local that hides a local or a parameter an
  error, and its host compiler takes `-Wshadow`.
- Fix a shadow by renaming, never with a `#pragma clang diagnostic` or a
  `NOLINT`. An init-capture may move a variable into a lambda under the
  same name (`[frame = std::move(frame)]`). It keeps that name:
  `-Wshadow` does not report it.

#### Silent mistakes

- `-Wimplicit-fallthrough`, `-Wcomma`, `-Wextra-semi`, `-Wformat=2` and
  `-Wmissing-prototypes` are errors (`cmake/UmbraWarnings.cmake`).
- A case that runs into the next one says so with `[[fallthrough]]`.
- A function with external linkage is declared in a header, or moves into
  an anonymous namespace.

#### Floating point

- `-ffast-math` is never applied globally. Fast-math is allowed only in
  local regions using clang floating-point pragmas. Each region is
  **preceded by a `// SAFETY:` comment** that justifies the precision
  trade-off.

#### Interrupted system calls

- A blocking system call that umbra makes itself retries on `EINTR`
  instead of failing.
- SIGUSR1 and SIGQUIT, which ask for the threads' stacks, reach every
  thread of the process. umbra handles SIGINT, SIGTERM and SIGTSTP too.
- `SA_RESTART` resumes `read`, `write`, `send` and `recv` on a blocking
  socket. But `poll`, `epoll_wait`, `select`, `nanosleep` and a socket with
  a timeout return `EINTR` regardless (signal(7), "Interruption of system
  calls and library functions by signal handlers").
- A wait with a timeout may wait again for the whole time, so a signal may
  lengthen it
  ([0033](docs/adr/0033-diagnostic-signals-are-handled-in-process.md)).

#### Invariants

Review checks these rules; no tool does
([0059](docs/adr/0059-invariants-no-type-expresses-are-asserted.md)).

- Some invariants no type expresses, and their violation would corrupt
  state silently. Each gets an
  `UMBRA_ASSERT(condition, "why it always holds")` from the safety header,
  where it lives. The sentence says why the condition holds, not what it
  is.
- A broken assertion writes its line on stderr and aborts, in every build,
  so that the crash report shows it. In a GPU kernel, which has no stderr,
  it traps.
- In practice that means:
  1. invariants between structures: the passes a ledger holds and the
     render nodes that hold them, a film and the write or send that reads
     it;
  2. the transitions of a state machine, such as `Member::State`,
     `FrameFeeds`' `Due` and `FilmRelease`;
  3. what a caller owes a module that the compiler cannot see, such as
     `Members::Begin` before the first `Next`;
  4. the arithmetic of passes and films: zones sorted and disjoint, a
     chunk within its film, counts that add up.
- Assertions are not for input or failures of the system (bytes from the
  network, files, OpenUSD), which stay `std::expected`. They are not for
  every function either, where an assertion would restate the signature.
- The hot path uses `UMBRA_DEBUG_ASSERT`, compiled out of Release builds
  ([0003](docs/adr/0003-no-allocations-on-the-hot-path.md)). It may stand
  in a nonblocking function, and in single-source code.
- An exhaustive `switch` ends with `UMBRA_UNREACHABLE("why")` rather than
  a return no value reaches.

#### Contracts

A wrong value in the rendering code fails nothing: the image is a little
wrong, or one pixel is. So its functions say what they take and what they
give. Review checks these rules; no tool does
([0059](docs/adr/0059-invariants-no-type-expresses-are-asserted.md)).

- A public function of a module of the render backend
  (`src/render/backend/`) states its contract.
  The contract covers what no type expresses, with two macros of the
  safety header:
  - `UMBRA_EXPECTS(condition, "why it holds")`, on entry, for what its
    caller owes it;
  - `UMBRA_ENSURES(condition, "why it holds")`, before it returns, for what
    it owes its caller.

  ```cpp
  // The direction of a sample about +Z, its density proportional to the
  // cosine, at `uniform`.
  math::Directionf<math::Object> SampleCosine(
      const math::Point2f<math::UnitSquare>& uniform) UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    ...
    UMBRA_ENSURES(math::IsUnitLength(direction),
                  "a point of the unit disk lifts onto the unit sphere");
    return direction;
  }
  ```

- It expects:
  1. a pair of uniform numbers within the unit square. A single uniform
     number is a `UniformNumber`, whose constructor expects it within
     [0, 1);
  2. an index within its table: a light's, a material's, an entry of a
     cumulative distribution;
  3. a number that is finite, positive or within a range, where any other
     would give a wrong result that looks like a right one.
- It ensures:
  1. a direction or a normal it computed is of unit length:
     `math::IsUnitLength` (`include/umbra/base/math/direction.h`), which
     owns the tolerance;
  2. the density of a sample it drew is above 0, and finite, unless
     `ToSolidAngle` gave it for a light seen edge on
     ([0068](docs/adr/0068-densities-are-typed-by-their-measure.md));
  3. a throughput, a radiance or a weight is finite and not negative.

  A distance or a depth may be +∞, that of a ray that meets nothing.
- A condition holds for every valid input, rounding included: a uniform of
  exactly 1 where the code takes it, a length a few ulps from 1. A
  condition that a valid input breaks is a bug, of the function or of its
  contract.
- What a type checks as it is made is not checked again. A `Density` is
  never negative nor NaN, a `Probability` lies within [0, 1], and
  `Direction::FromUnit` takes a unit vector. Nor are the functions of a
  module's `_internal` namespaces checked: their callers are the module's
  own.
- Both macros are `UMBRA_DEBUG_ASSERT`. They are checked in the debug and
  sanitizer builds, free in Release, and a trap in a GPU kernel. Their line
  says which side broke the contract, `precondition` or `postcondition`.
- So neither macro replaces a check that Release needs. That check runs
  before the function that expects its result.
- An invariant between structures, or one within a function, stays an
  `UMBRA_ASSERT` or an `UMBRA_DEBUG_ASSERT`.

#### Style and lint

C++ follows the
[Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html)
and Python follows the
[Google Python Style Guide](https://google.github.io/styleguide/pyguide.html).
This document wins where it is stricter: C++23, the safety rules above, the
extra clang-tidy families and the function limits below. It also wins where
it is different: `#pragma once` below.

- Formatting is clang-format with Google style. Pointers bind to the type
  (`int* p`), as in Google style.
- A 4 × 4 matrix written inline has 4 rows of 4 numbers, one row a line.
  Each of its first three rows ends with an empty `//` comment. clang-format
  keeps a line that ends with a comment, so it does not pack the numbers
  again, and it still aligns the columns:

  ```cpp
  const std::array<T, 16> numbers{
      x_factor, T{0},     T{0},     T{0},  //
      T{0},     y_factor, T{0},     T{0},  //
      T{0},     T{0},     z_factor, T{0},  //
      T{0},     T{0},     T{0},     T{1},
  };
  ```

  Where a number is a long expression, a local names it, so that each row
  fits a line. `// clang-format off` is not used for it: the columns and
  the line length would then be kept by hand.
- clang-tidy analyzes umbra's own code: the translation units of `apps/`
  and `src/`, and through them the headers of `include/`. Tests and benchmarks are not linted. The formatters and the
  shared validators still check them.
- clang-tidy runs the google, bugprone, cert, cppcoreguidelines,
  clang-analyzer, concurrency, misc, modernize, performance, portability
  and readability families, all as errors.
- clang-tidy runs umbra's own rules too, in the same parse. Each is a
  custom check of `.clang-tidy`, a query of clang-query's matchers, which
  clang-tidy names `custom-umbra-<rule>`. clang-tidy runs them only with
  `--experimental-custom-checks`, which `checks/clang_tidy_cache.py` adds.
  They fail, except the unit rules that only warn ([Integers, conversions
  and booleans](#integers-conversions-and-booleans)).
  `checks/umbra_rules.py` lists the rules and says where each decision
  lives.
- clang-tidy runs through
  [ctcache](https://github.com/matus-chochlik/ctcache), pinned in the
  devcontainer image. ctcache skips a translation unit whose inputs match
  an earlier run, and prints again what that run printed, warnings
  included. `checks/lint.py` describes what it compares and where the
  cache lives. CI keeps the cache between runs.
- Google naming: `CamelCase` types and functions, `lower_case` variables,
  trailing underscore for class members, `kConstants`, `UMBRA_` macros.
- Every header, device code's `.cuh` included, is included once by
  `#pragma once`, never by an include guard. `#pragma once` is the
  header's first directive, right after the SPDX header and the
  description block.
  - This departs from Google style. A guard's name is one more thing to
    invent, keep unique and rename when the file moves.
  - umbra builds with clang only, nvcc's host compiler too. Its
    `#pragma once` is safe in a tree that never reaches a header by two
    paths.
  - `checks/pragma_once.py`, among the shared validators, fails a header
    without it or with a guard. clang-tidy's
    `portability-avoid-pragma-once` is off.
- Functions are limited to 40 lines, 30 statements, 8 branches, nesting depth
  3, 5 parameters, 12 variables and cognitive complexity 15.
- Files are limited too, by `checks/file_length.py`:
  - 800 lines for a `.cc` or `.cu` of `src/` and `apps/umbra/`;
  - 500 lines for a header of `include/` and `src/`. A `.in` template
    counts as the file a build configures from it;
  - no limit in `tests/`, `bench/` and `fuzz/`.

  Every line counts, comments and blank lines included, since a reader
  takes them all in. A file read in pieces loses the invariants of the
  pieces not read. A file over its limit is split along clean boundaries,
  one concept per file, never cut at a line count. Some files are one
  concept and cannot be cut cleanly, such as a table of data. Each such
  file is an exception, listed with its reason in `EXCEPTIONS` of
  `checks/file_length.py`.
- Every `NOLINT` names the check and gives a reason, for example
  `// NOLINT(bugprone-narrowing-conversions): <reason>`. umbra's rules
  are the custom checks of `.clang-tidy`: `umbra-bool-parameter`,
  `umbra-bool-field`, `umbra-predicate-name`, the unit rules,
  `umbra-unit-*`, and `umbra-raw-arithmetic`. A `NOLINT` names one by
  clang-tidy's name for it, such as
  `// NOLINTNEXTLINE(custom-umbra-bool-parameter): <reason>`.
  `umbra-raw-arithmetic` takes none: its exceptions are listed in its
  query, and `checks/nolint.py` rejects a `NOLINT` that names it.
- Comments and documents say what the code is ([Writing](#writing)).
  `checks/tense.py`, one of the shared validators, checks it. It fails on:
  - an issue number in a C++ or Python comment or docstring;
  - a phrase about the past or the future, from its list `PHRASES`;
  - a marker of work left to do: `TODO`, `FIXME` or `XXX`.

  Text in backticks quotes code, so the validator skips phrases and
  markers there. It skips the ADRs, `CHANGELOG.md`, `ROADMAP.md` and the
  files out of the rules' scope. Some lines must keep their wording, such
  as a comment that quotes a message umbra prints. Such a line goes in
  `ALLOWED` with its reason.
- The namespace matches the directory: `umbra::<group>::<module>` in
  `include/umbra/<group>/<module>/`, `src/<group>/<module>/` and
  `tests/<group>/<module>/`, or a namespace nested in it. A bridge is
  `umbra::base::bridge::<dep>`, and `movie` is `umbra::movie`.
- A qualifier starts at the innermost namespace that the code and the name
  share: `core::Error` inside `base`, and `base::core::Error` outside it.
- Python is enforced like C++. It lives in `checks/`, `forge/`,
  `apps/penumbra/` and the extensionless scripts in `.githooks/`.
  - [Pyink](https://github.com/google/pyink) formats it: 80 columns,
    4-space indent, configured in `pyproject.toml`.
  - isort orders the imports (`profile = "google"`).
  - pylint lints it with Google's unmodified `pylintrc` (`.pylintrc`).

  The devcontainer image pins their versions.
- actionlint lints the workflows, and runs shellcheck on their scripts.
  The devcontainer image pins both.
- Shell follows
  [Google's Shell Style Guide](https://google.github.io/styleguide/shellguide.html),
  in scripts, workflow steps and the `RUN` instructions of the Dockerfiles:
  - bash only, with errexit, nounset and pipefail. A Dockerfile stage sets
    `SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail",
    "-c"]` before its first `RUN`;
  - 2-space indent and 80 columns;
  - `[[ ]]` and `$(...)`;
  - every expansion quoted and braced (`"${name}"`);
  - lowercase variables, `local` in functions, and uppercase `readonly`
    constants and environment variables;
  - a long command broken before its `&&`, `||` or `|`.
- CI logic lives in forge: the workflows' steps run forge commands.
- Python embedded in a workflow is a quoted heredoc read by `python3 -`
  (`python3 - <<'EOF'`). It follows the same Google style: a `main()` and
  the `__main__` guard, no module-level logic. It is checked like a Python
  file. `python3 -m forge lint` and the pre-commit hook extract it, and
  `python3 -m checks.embedded` prints what they find. They fail when pyink
  or isort would change it, or when pylint reports anything. Format it by
  hand.
- Every pylint suppression names the message and gives a reason, for
  example `# pylint: disable=invalid-name` after a comment explaining why.
- The git hooks are the only standing exception to Google's naming and
  import rules. git fixes their file names, and they add the repository
  root to the import path before importing `checks`.
  `forge/__main__.py` also disables `invalid-name`, because Python fixes
  the name of a package's entry point.

#### Modules

- Each module is a static CMake library. It sees its own headers and those
  of the modules it depends on. It links them publicly, so it also sees,
  through them, the headers of their dependencies. Include only its own
  headers and those of the modules it names in `DEPENDS`. A module reached
  only through another is not one of them: name it in `DEPENDS` too.
- A loadable module, such as the GPU module, links no module but its
  `LOADABLE` bridges. It sees the headers of the modules in its `HEADERS`,
  and may compile sources of other modules. Each of those modules is one of
  its dependencies, as a link is.
- A module belongs to a group, a directory of `src/`. Its directory, its
  namespace and its target are one name: `src/render/backend/sampler`,
  `umbra::render::backend::sampler` and `umbra_render_backend_sampler`
  (docs/adr/0075-modules-are-grouped-by-component.md).
- The module graph is acyclic. A module reaches its own group and the
  groups under it: `render/frontend` over `device` over `render/backend`,
  `coordinator` over `network`, and all over `contract` over `base`. No
  module reaches a target that the rules of `docs/architecture.md`
  (*Level 1*) keep it apart from:
  - no Hydra but in `delegate`, `commit` and `session`;
  - no OpenUSD under the render frontend, but in `bridge::usd` and `run`;
  - no bridge under the render backend, `validation`, `memory`, or what a
    device reads of `contract`;
  - nothing of `render` or `device` under `network` and `coordinator`.
- `python3 -m forge lint --only modules` checks all of these, and CI runs
  it. Its tables are `BELOW`, the order of the groups, and `APART`, in
  `forge/modules.py`. It fails on an `#include "umbra/<module>/..."`, in
  `src/<module>/` or `include/umbra/<module>/`, of a module that is neither
  the file's own nor one it depends on directly. It holds the files of
  `apps/umbra/` to the same rule, each by the target that compiles it:
  `umbra`, `umbra_app_diagnostics` or `umbra_app_stats`. A header goes with
  the source file of its name, and a header without one with `umbra`. Those
  targets stand above every group and may reach any module, but each names
  the modules it includes. A rule that names no
  target fails it, and so do `HEADERS` that name no module. It also fails
  when a target other than a test or a benchmark reaches a test-support
  library (see [Testing policy](#testing-policy)).
- Each module has a short README stating its single responsibility.

#### Dependencies

- Where NVIDIA ships a library that does what umbra needs, umbra uses it,
  rather than code of its own. Code of umbra's that such a library covers
  is replaced by it. Before writing GPU code, search the CUDA Toolkit's
  libraries, CCCL, the OptiX SDK and the OptiX Toolkit
  (docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md).
- Such a library comes in as the rest of the NVIDIA stack does: a download
  pinned by version and SHA-256
  (see [Third-party dependencies](docs/maintaining.md#third-party-dependencies)).
  Its license must let umbra ship what umbra compiles from it.
- Its API is called directly, as any dependency's may be, with umbra's
  rules at the call (docs/adr/0032-a-bridge-is-not-a-gateway.md).

#### Licensing

- Every source file starts with an SPDX header identifying the license as
  `Apache-2.0` (`SPDX-License-Identifier: Apache-2.0`). The hooks and CI
  verify it.

- Third-party dependencies use a license on the allow-list:
  Apache-2.0 (including `Apache-2.0 WITH LLVM-exception`), BSD-2-Clause,
  BSD-3-Clause, MIT, ISC, Zlib, BSL-1.0 or Unlicense. CI checks the license
  expressions of the versions manifest (see
  [Third-party dependencies](docs/maintaining.md#third-party-dependencies)).
- `LGPL-2.1-or-later` is allowed for FFmpeg (`third_party/FFmpeg`) only.
  The check refuses it for any other submodule
  (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
- `LGPL-3.0-only` is allowed for psycopg, in penumbra only, with the
  `LGPL-2.1-or-later` libraries that `psycopg-binary` contains
  (docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md).
  penumbra's Python packages are not submodules, so review checks their
  licenses, which `third_party/versions.md` lists.
- No image carries a viewer, whatever its license: tev and mpv run on the
  host (docs/adr/0082-viewers-run-on-the-host.md).

### Math

Review checks these rules; no tool does.

- umbra's code names umbra's math types, `umbra::base::math`
  (`include/umbra/base/math/`). A `Point`, a `Vector`, a `Direction` and a
  `Normal` are typed by their coordinate space and scalar
  (`Pointf<World>`, `Vectord<Object>`). A `Transform<From, To>` maps
  between two spaces.
  - A `Direction` is of unit length. `Normalized` makes one and gives the
    length too. The checked `FromUnit` makes one too.
  - A cosine is `Cosine`, between directions and normals, never a `Dot` of
    vectors.
  - A value of the wrong space, or of the wrong kind, does not compile.
  - Imath is the framework underneath, named only in `umbra::base::math` and in
    the bridges
    (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
- The rest of Imath carries its space too
  (docs/adr/0067-the-rest-of-imath-carries-its-space.md):
  - a 2D value is a `Point2` or a `Vector2` of a plane space (`Screen`,
    `Raster`, `Lens`, `UnitSquare`);
  - a projection to NDC is a `Projection<From>`;
  - a bounding box is a `Box<Space>`;
  - a rotation is a `Rotation<From, To>`;
  - a polar decomposition is `Decompose`'s;
  - `Lerp`, `Clamp` and `IsFinite` are `umbra::base::math`'s.

  A value with a meaning but no space, such as a color or a chromaticity,
  is a type of the module it belongs to (`colorimetry::Color`). A new 2D value,
  box, rotation or projection states its space, with a new tag if none
  fits.
- The conversions to and from Imath are private to `umbra::base::math`. The
  bridges read a value's numbers by name. `checks/imath.py` fails a file
  outside `umbra::base::math` and the bridges that names Imath or
  `imath_internal`. `forge lint` and the pre-commit hook run it.
- Never write a math function or type that Imath already has: dot and
  cross products, normalization, `Imath::lerp`, `Imath::clamp`, transforms
  of points and vectors, inverses, bounds. Every operation of
  `umbra::base::math` forwards to Imath's. A helper Imath lacks is built on
  Imath's types, in `umbra::base::math`.
- OpenUSD's Gf types stay at the Hydra boundary. The render delegate
  converts them to umbra's math types where it reads them from Hydra, a
  quaternion to a `Rotation`. Past that read, it computes only with umbra's
  types (`include/umbra/render/frontend/delegate/gf.h`).
- Imath's throwing parts are not used: `Frustum` and the `exc`/`singExc`
  variants of the matrix functions. umbra checks degenerate input itself
  and returns `std::expected`.
- A device may fix a layout, as Embree and OptiX do. umbra's type then
  keeps that layout around Imath's type, or converts at that crossing
  (docs/adr/0019-imath-is-the-math-framework.md).

### Documentation

umbra's C++ teaches the rendering theory it implements
(docs/adr/0020-code-teaches-rendering-theory.md, revised by
docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md). Review
checks these rules; the `lint-cpp` job checks only that every file has a
description block. How to write the prose is in [Writing](#writing).

- **Reader.** The reader knows modern C++ and the mathematics of secondary
  school: fractions, averages, percentages, angles, distances and
  Pythagoras. They do not know calculus, probability densities, vectors or
  coordinate spaces. They know nothing of computer graphics, and nothing of
  umbra's design. Comments teach the theory (the mathematics, the physics
  of light, the algorithms) and the design, in plain words first (rule 4
  of [Writing](#writing)). They never teach the language: `std::expected`,
  attributes and move semantics are not explained.
- **Scope.** The C++ in `src/`, `include/`, `apps/`, `tests/` and
  `bench/`. Python, CMake, shell, Docker and YAML follow their own
  rules above; `third_party/` and its patches are out.
- **The theory lives in the code.** A file's description holds the full
  theory of what it implements; there is no separate theory document.
- **Owner file.** A concept several files share (the camera model, the
  units of light, the color spaces, ...) has one owner file, usually where
  it is implemented, which explains it in full (rule 6 of
  [Writing](#writing)). Every other file summarizes it in one or two
  sentences, and points at the owner by path
  (`See include/umbra/render/backend/camera/camera_rays.h.`).
- **Header and source.** The `.h` says *what and why*: the theory, the
  module's role in a render, and the contract of every public class,
  function and field. The `.cc` says *how*: the algorithm step by step,
  numerical tricks, and its private functions and fields. Each has its own
  description and does not repeat the other.
- **Syntax.** Plain `//` prose. No Doxygen tags and no generated site.
  Parameters, return values and errors are explained in sentences when they
  carry something the name and type do not. Mathematics, in any comment, is
  written in Unicode: superscripts and subscripts, Greek letters, `·`, `×`,
  `≤`, `√`, `∫`, `π` (`2⁵³`, `θ ≤ π/2`, `√3`), never ASCII stand-ins
  (`2^53`, `theta <= pi/2`, `sqrt(3)`). C++ quoted in backticks stays C++.
- **What gets documented.** Every named declaration outside a function body
  is documented. That covers classes, structs, enums and each enumerator. It
  covers functions and methods: public, private and in anonymous namespaces.
  It covers fields, type aliases, constants, macros and concepts. Exempt:
  local variables, overrides that only fulfill the base's contract (say
  which base when it is not obvious), and special members that do nothing
  special (`= default`). Inside a function, every step of the algorithm that
  is not obvious is commented.
- **Tests, benchmarks, apps.** The same bar. A test's description says which
  property of the algorithm it checks and why that property shows the
  algorithm is right (a white furnace returns exactly the environment's
  radiance). A benchmark says what it measures and why that stands for a
  real render. An app says its role.
- **No restating the name.** The *deletion test*: if deleting a comment
  loses nothing the name and type do not already say, rewrite it. A comment
  adds at least one of: units and coordinate space (meters? world or object
  space? radiance or irradiance?), valid range and invariants, ownership and
  lifetime, physical or mathematical meaning, behavior at the edges, or why
  it exists. An accessor's field carries the full documentation. The
  accessor says what the field does not: whether it may change during a
  render, or whether it is cheap. Otherwise the accessor points at the field
  (`See code_.`).
- **Sources are cited.** When the code implements a published method, the
  owner file cites it at the end of the explanation. The citation names the
  section or equation used (`eq. 14 of Walter et al. 2007`). Where the code
  departs from the source, it says how and why. Textbook theory (Snell's
  law) needs no citation. The citations form a Sources block, the last block
  of the description:
  - it follows a bare `//` line, and opens with `Sources:`, or `Source:`
    for one citation;
  - each citation is a `// - ` item, its continuation lines indented two
    spaces;
  - a citation gives the authors, the title in quotes, the venue, the year,
    and a DOI or stable URL. Then, after `;`, it says what the file uses: a
    section, an equation or an idea;
  - citations come in the order the text uses them.

  ```cpp
  //
  // Sources:
  // - Peter Shirley and Kenneth Chiu, "A Low Distortion Map Between Disk
  //   and Square", Journal of Graphics Tools 2(3), 1997,
  //   doi:10.1080/10867651.1997.10487479; the concentric map.
  // - Robert L. Cook, Thomas Porter and Loren Carpenter, "Distributed Ray
  //   Tracing", Computer Graphics 18(3) (Proceedings of SIGGRAPH 84), 1984,
  //   doi:10.1145/964965.808590; the depth-of-field section.
  ```
- **Terms.** umbra's terms follow `GLOSSARY.md` exactly, its `_Avoid:_`
  lists included, and are not redefined in code. Computer graphics terms
  (radiance, BSDF, PDF, Monte Carlo estimator, tangent space) are defined in
  full in their owner file. Another file defines such a term in one sentence
  where it first uses it, with a pointer to the owner. `GLOSSARY.md` holds
  umbra's domain, what the acronyms of umbra's documents and code stand for,
  and what each concept is, in a sentence or two, with its owner file.
- **Names.** Code names follow `GLOSSARY.md` too, and so do test names.
  A name never uses a term of an `_Avoid:_` list. A pull request that only
  rewrites prose renames nothing. When it finds a name against the
  glossary, its author opens an issue to rename it.
- **File description.** One block that continues the SPDX header's comment
  after a bare `//` line, in prose, without mandatory headings, always in
  this order:
  1. *What it is*: one or two sentences on the file's role in a render.
  2. *Theory*: the full concept if the file owns it, otherwise the summary
     and the pointer. It follows rule 4 of [Writing](#writing): the
     concept in plain words, then the formulas, in Unicode, every symbol
     defined with its units.
  3. *How* (`.cc` only): the algorithm in numbered steps.
  4. *Sources*: the citations, when there are any.

  A file with no theory (`apps/`, the utilities of `base`) keeps only 1 and,
  in a `.cc`, 3.

  A paragraph of the block may open with a run-in heading, on the same
  line as its first sentence:
  - the heading is a noun phrase of 1 to 4 words, capitalized, ending in a
    period;
  - it is never a Markdown heading, and never a line of its own;
  - it is not a sentence. The sentence after it gives the answer (rule 3 of
    [Writing](#writing));
  - it suits a block of three paragraphs or more. It is never mandatory.

  ```cpp
  // Why heartbeats. A machine can vanish with its connections open. TCP
  // says nothing of it until it next sends.
  ```

A file description that teaches, in a header that owns its concept:

```cpp
// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter every device samples its camera rays with: where in a
// pixel each sample lands, so that the pixel's value is the image filtered
// by a Blackman-Harris window rather than a box. ...
//
// Reconstruction. A pixel is a small square of the film, and holds one
// color. But the light that reaches the film changes color inside that
// square. A pixel that averages only its own square draws slanted edges as
// stairs. So each pixel also takes in a little of the light just outside
// its square. It counts the light near its center more than the light far
// from it:
//
//   weight
//     ▲      ▄█▄
//     │    ▄█████▄
//     │ ▁▄▇███████▇▄▁
//     └───────┼───────▶ distance
//          center
//
// The filter is that curve of weights. With L the light reaching the film,
// x a point of the film and c the pixel's center, both in pixels, and f
// the filter, unitless, the pixel's value is
//
//   I = ∫ f(x − c) L(x) dx / ∫ f(x) dx
```

and one that only restates the file name:

```cpp
// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Pixel filter functions.
```

A member comment that passes the deletion test, and one that does not:

```cpp
// The distance from the lens to the plane in focus, in meters along the
// camera's -z axis; points on that plane image to a single point.
double focus_distance = 0.0;

// The focus distance.
double focus_distance = 0.0;
```

### Writing

Every comment and document is plain, easy to read and in the present tense,
and explains each concept in plain words before its formula
(docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md). These
rules cover C++ comments, Python comments and docstrings, and Markdown. They
write for the reader of [Documentation](#documentation): someone who knows
modern C++ and school mathematics, and nothing of graphics or of umbra's
design.

1. **Present tense.** Say what the code is. History lives in git,
   `CHANGELOG.md` and the ADRs. Plans live in issues and `ROADMAP.md`.
   State a limit as a fact: "Volumes are not rendered.", not "not yet".
   Code names no issue numbers.
2. **Easy to read.** A reader who knows nothing of graphics understands each
   paragraph on the first read. Explain the idea before you name it. Let
   sentences be as long as the idea needs, and vary their length. Split a
   sentence when it makes the reader go back, not when it reaches a count.
3. **Answer first.** The first sentence says what the thing is or does.
4. **Plain words first, formula last.** Explain a concept in this order:
   1. what it is, and what problem it solves, in plain words;
   2. how it works, one step at a time, tied to what the code does;
   3. the formula, only when the code computes it, in a block of its own.
      It lets a reader match a line of code to the mathematics. The
      explanation never depends on it;
   4. an example with numbers, when it helps.

   Explain a concept as to someone who has never met it and skips nothing.
   Write every step, even one that seems too plain to write. Bring in one
   new idea at a time, and use it before the next one arrives. Never write
   "obviously", "simply", "just" or "it is easy to see": what is plain to
   the writer is the step the reader is missing.
5. **Name the subject, in the active voice.** "The coordinator node sends the
   block." Not "the block is let go". Repeat the noun rather than chain "it"
   and "its".
6. **One owner per concept.** The owner file defines the concept in full.
   `GLOSSARY.md` defines it in a sentence or two, and names the owner. Other
   files define it in one sentence, and point at the owner.
7. **Draw what has a shape.** A concept with a shape in space, in time or
   in a distribution gets a small drawing in plain text next to its
   explanation: a grid of samples, a ray striking a surface, a timeline of
   passes. Use numbered steps and tables for sequences and comparisons,
   and diagrams for state machines. A drawing may use box-drawing and
   block characters. It fits on a screen without scrolling, and never
   replaces the words.
8. **Concise is not compressed.** Cut filler and repetition. Keep the
   articles, verbs and subjects that make a sentence parse.

Words for state at run time are present tense too. "The render node no
longer holds the pass" says what happens as the program runs. It does not
say what the code used to do.

**Shapes and details.**

- **Pronouns.** "It" and "its" are fine when the sentence, or the one
  before, has one noun they can mean. In a short comment on a member, that
  noun is often the member's class.
- **Members.** A comment on a function may open with its verb: "Starts
  each product frame." The function is the subject.
- **Lists.** A list item is a sentence or a fragment. Fragments may end
  with a semicolon, and the last with a period. That is a list, not a chain
  of clauses. A long list of parameters is a list too, one fragment per
  parameter.
- **Lists in comments.** Start a list item or a numbered step at the `//`:
  `// 1.` or `// -`. An indented block after a blank `//` line is a
  formula.
- **Lists in a member's comment.** The list sits at the comment's
  indentation:
  - the sentence that introduces it ends with `:`. The list follows with no
    blank `//` line;
  - items are `// - `, and steps are `// 1.`. Continuation lines are
    indented two spaces past the marker;
  - fragments end in `;`, and the last one in `.`;
  - a list of one item is written as a sentence.

  ```cpp
    // The figures of the frame that FinishFrame finished last, as the
    // stage measured them:
    // - the frame's sync;
    // - its commit, and each device's commit with its fit;
    // - each product's render, with the passes, the time and the waits of
    //   each device.
    virtual contract::metric::FrameStatistics FrameFigures() const;
  ```
- **Sub-steps.** Letter the sub-steps of a numbered step: a, b, c. Other
  comments can then cite "step 2b". When a step's number changes, every
  comment that cites the step changes with it.
- **Formulas, tables, diagrams and output.** In a comment, give each its
  own lines, after a blank `//` line and indented by two spaces. A sample
  of a program's output takes the same shape. A sentence built around a
  long formula names it, and the formula follows on its own lines.
- **Rates.** A rate says "per": "539 ms per frame", "3.6 rays per
  sample", "once per second". It never says "539 ms a frame". "A" stays an
  article, as in "the passes a device loses", and in a duration, as in "a
  second or more".
- **Line breaks.** Keep a short expression, an interval, or a number and
  its unit on one line: "[0, 1)", "256 × 256", "2 m". A `//` line never
  ends with `\`, which splices the next line into the comment.
- **Tests.** Every test has its own comment. It says first the property
  the test checks, then the case that shows it.
- **Groups of constants.** A group of constants may share one comment
  when they are of one quantity and differ only in value:
  - the comment sits right above the group, and the group has no blank
    line inside;
  - the comment says what the group is, and what tells each constant
    apart. It names the constants when their names do not;
  - a constant with a role of its own keeps its own comment.

  ```cpp
  // The edge of the square images the benchmark renders, in pixels: a
  // small, a medium and a large one.
  inline constexpr int kSmallEdge = 256;
  inline constexpr int kMediumEdge = 512;
  inline constexpr int kLargeEdge = 1024;
  ```
- **ADRs.** A comment, in C++ or Python, cites an ADR by its full path,
  `docs/adr/NNNN-<slug>.md`. Markdown cites it with a link whose text is
  "ADR NNNN": `[ADR 0002](docs/adr/0002-cli-diagnostics-on-stderr.md)`.
- **Columns.** A line has at most 80 columns, counted as they show, not by
  bytes. A box-drawing character, a Greek letter or a math symbol is one
  column: `─`, `θ` and `≤` each take one. Comments hold no double-width
  characters, such as emoji or CJK.

**Exemptions.**

- ADRs, `CHANGELOG.md` and `ROADMAP.md` record the past or plan the
  future. Rule 1 does not bind them. Rules 2 to 8 do.
- `third_party/` is out of scope.
- `CODE_OF_CONDUCT.md` is out of scope. It is the Contributor Covenant's
  text.
- `docs/reviews/` is out of scope. It holds dated records that their own
  skill writes.
- String literals are code, such as the messages of logs, errors and
  asserts. A pull request that only rewrites prose leaves them as they are.
- Comments in CMake, shell, Docker and YAML follow their own rules above.
  Of these, the comment-only guard accepts a change to CMake comments alone.

**Checks.**

| Command | What it does | Fails |
|---|---|---|
| `python3 -m forge lint --only tense` | Finds issue numbers in code, phrases about the past or the future, and `TODO` markers ([Style and lint](#style-and-lint)). The pre-commit hook and CI run it too. | Yes |
| `python3 -m forge lint --only comment-only --since origin/develop` | Compares the branch with its merge base. Any change to code fails it: a C++ file's tokens, a Python file's syntax tree without its docstrings, or a CMake file's code without its comments. So does a change to any other file but Markdown. | Yes |

A pull request that only rewrites prose runs the comment-only guard. Its
description lists each concept it explains, with its drawing if it has one.

Review judges whether prose is easy to read, with one question: does a
newcomer understand each concept on the first read, without the formula?
No tool reports a score.

One step of an algorithm, compressed into one sentence of about 70 words:

```cpp
// 2. A film: a film ready is let go once its product film is started
//    and no film of the product is granted; its header begins it, its
//    chunks fold into it, and once whole its passes are no more its render
//    node's to hold, the render node is measured from it, the next film is
//    let go, and the product frame ends once every pass of it is folded,
//    which an empty zone tells every render node.
```

and the same step, plain:

```cpp
// 2. Folding a film. A render node sends its passes back as a partial
//    film. The coordinator node receives one film of a product at a time:
//    a. A film waits until the product film is started and no other film
//       of the product is granted. Then the coordinator node grants it.
//    b. The film's header starts the fold. Each chunk that follows is
//       added into the product film.
//    c. After the last chunk, the render node no longer holds those
//       passes. The coordinator node measures the render node's rate from the
//       film, and grants the next film.
//    d. When every pass of the product is folded, the product frame ends.
//       The coordinator node sends every render node an empty zone to say so.
```

### Testing policy

- Tests use GoogleTest through CTest and exercise the **public interface** of
  a module only, never generated headers or internal plumbing.
- **No code in `src/`, `include/` or `apps/` exists only to support the
  tests.**
  - A test double, a fixture or a helper the tests share lives under
    `tests/`.
  - A function or type that no production code calls is either called by
    production code, or deleted with its tests.
  - Production may compute something another way than such a function. If
    the function duplicates it, production calls the function. Otherwise
    the tests check the way production computes it. Production never
    changes its behavior only to give a function a caller.
  - Test support that the tests of several modules or the benchmarks share
    is a static library of `tests/<group>/<module>/`,
    `umbra_<group>_<module>_test_support`
    (`umbra_add_test_support` in `cmake/UmbraModules.cmake`). The test and
    benchmark targets that need it link it. An example is the
    transport in memory (`tests/network/transport/in_memory_transport.h`).
  - Support that one test executable compiles in stays beside its tests,
    such as `tests/render/frontend/session/stage_render.h`.
  - `python3 -m forge lint --only modules` fails when any other target
    reaches a test-support library.
- A pull request that adds major new functionality adds tests of it to the
  automated suite, in the same pull request. This holds whatever the
  module: rendering, the network, the command line or files. A smaller
  change adds tests when the maintainer asks for them. Third-party
  dependencies are never tested.
- No rule asks for a test of every source file, and there is no coverage
  gate. Coverage informs, with no minimum to meet.
  - The coverage preset is `python3 -m forge coverage`: clang source-based
    coverage, merged with llvm-profdata.
  - It writes llvm-cov reports of every source file of `src/` to
    `build/coverage/report/` (`summary.txt` and `html/index.html`). A file
    no test reaches is listed at 0%.
  - The tests and the bridges to the dependencies (`src/base/bridge/`) are left
    out. The GPU module, which needs a GPU, is reported apart
    (`gpu-summary.txt`).
  - `python3 -m forge coverage --summary` prints the coverage per module.
  - CI's `coverage-umbra` job runs both in the nightly run on `develop`,
    for information only.
- A tested source file gets one test file under `tests/<group>/<module>/`,
  mirroring the module tree. A module's tests build into one executable,
  `build/<preset>/tests/<group>/<module>/umbra_<group>_<module>_tests`, such
  as `tests/render/backend/light/umbra_render_backend_light_tests`. Run one
  test of it
  with `--gtest_filter=<Suite>.<Test>`.
- A property test states once what holds for every input of a domain. An
  example is "`WrappingMul` is the product modulo 2ᴺ"
  (`tests/base/quantity/wrapping_test.cc`).
  - FuzzTest generates the inputs it checks. The test is a `FUZZ_TEST` in a
    test file, in an executable that `umbra_add_test(... FUZZTEST ...)`
    links to FuzzTest. Its `main()` (`tests/main.cc`) registers each one as
    a GoogleTest test.
  - It runs in FuzzTest's unit-test mode only, about a second of inputs,
    never in its fuzzing mode. It runs under CTest with the other tests,
    and in every preset.
  - The inputs come from a seed that CTest sets for every test,
    `FUZZTEST_PRNG_SEED` (`cmake/UmbraModules.cmake`). The seed is the same
    on every run. Every run thus draws the same sequence of inputs, so a
    failure is never a flake. A slower run checks less of the sequence.
  - A failure prints the input that broke the property, a regression test
    of it, and the seed. Set another seed in the environment to check other
    inputs.
  - FuzzTest, and RE2, which it links, are libraries of the deps image that
    only tests link. `python3 -m forge lint --only modules` fails when any
    other target reaches either.
- A rendering algorithm is checked by the physical property that shows it
  right. The test support of `tests/render/backend/integrator/`
  (`umbra_render_backend_integrator_test_support`) has one entry point per
  property:
  - a sampling routine's density integrates to 1, and its samples follow
    it, by a chi-square test (`chi_square.h`);
  - a white furnace renders the environment's radiance at every pixel,
    within a tolerance derived from the sample count (`white_furnace.h`);
  - a BSDF is reciprocal (`reciprocity.h`);
  - the CPU and the GPU render the same films (`device_agreement.h`).

  The significance levels and tolerances are stated once, there. The
  statistical tests draw from a fixed seed (`seeded_uniforms.h`), so that a
  failure is never a flake.
- Tests are not linted, so the function limits do not bind a test's body.
  The formatters and the shared validators still check them (see
  [Style and lint](#style-and-lint)).
- Tests cover the libraries of `src/`. The umbra program of `apps/umbra/`
  glues what they offer together. Logic with rules of its own, such as the
  parse of an option, the choice of devices or the plan of a movie, lives
  in the module of `src/` that owns its subject, and is tested there. So
  the program has no benchmarks of its own parts. It has unit tests only of
  the parts it owns beyond the glue:
  - how it presents the diagnostics the libraries report through `diagnostic`
    (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md). Its
    log and progress outputs on stderr are built as the library
    `umbra_app_diagnostics`, and tested in `tests/umbra/`
    (`umbra_app_tests`);
  - its CPU check. `tests/cpu_check/` (`umbra_cpu_check_tests`) checks it
    on the features of CPUs other than the host's, which no run of the
    executable can reach.

  A library's test that checks what it logs or reports installs the sinks of
  `tests/base/diagnostic/diagnostics_capture.h`, since `diagnostic` writes
  nothing without a sink.

  `tests/end_to_end/` (`umbra_end_to_end_tests`) tests what only the glue
  does, against the built executable. That is the fork of `umbra render`'s
  render node, the signals, the command line, and a cluster's processes
  finding each other. Each test starts `bin/umbra` in processes of its own.
  It gives them the environment umbra requires, which CTest sets for every
  test (`USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`). It then reads back the
  files they wrote. A test that needs mDNS takes the first interface with
  IPv4 multicast but loopback, or `UMBRA_TEST_INTERFACE`. It skips without
  one.
- The reference image tests, `tests/references/` (`umbra_reference_tests`),
  are end-to-end tests too.
  - Each scene there, `<scene>.usda`, is rendered by the built `umbra` on
    the CPU device. The test compares the render, pixel by pixel, with the
    scene's reference image, `<scene>.exr` beside it, which the repository
    keeps.
  - A pixel fails when, in any channel, |rendered − reference| > absolute
    tolerance + relative tolerance × |reference|. The test fails when any
    pixel does. It also fails when the two differ in a channel, the
    resolution or the data window.
  - The tolerances are stated once, in
    `tests/references/reference_image.h`, with the measurement that
    justifies them. They cover the rounding that another architecture or
    preset changes, not a change of what is rendered.
  - The release preset renders the reference images, on the CPU. One
    reference image serves amd64 and arm64 and every preset. The GPU is
    compared with the CPU, not with a reference image.
  - A failure says how many pixels failed, the greatest error and its
    pixel. It writes the render, the reference image and their difference
    under the build tree, in `build/<preset>/reference-failures/<scene>/`:
    `rendered.exr`, `reference.exr`, and `difference.exr` when the two have
    the same channels and windows. Open them with `tev` (see
    [Viewing images](#viewing-images)). In CI they are an artifact of the
    job, `reference-failures-<preset>-<arch>`.
  - `python3 -m forge check --references` renders every scene again with
    the release preset, and rewrites its reference image. Nothing else
    writes one, no test and no hook. The same commit on the same machine
    writes the same bytes.
  - A scene renders one frame of one product, small, about 64×64 pixels,
    with one sample per pixel. A frame of several sample passes folds them
    as running means in films whose passes depend on the run's timing. Its
    last bits then vary from run to run, and its reference image would
    change at every rewrite.
  - A feature that moves pixels adds a scene of its own, with its reference
    image.
  - The reference images' budget is 64 KiB per file and 1 MiB in all.
    `checks/reference_budget.py` validates it, among the shared validators.
- penumbra (`apps/penumbra/`) is an application of its own, in Python, and
  has tests of its own. They are unittest modules `*_test.py` in
  `apps/penumbra/tests/`. `python3 -m forge check --penumbra` runs them
  against penumbra's pinned dependencies, installed in
  `build/penumbra/site-packages`. CI's `check-penumbra` job runs them on
  every pull request that changes penumbra, and in the nightly run.

  They run on SQLite, which needs no server. To run them on PostgreSQL or
  MariaDB, name an empty database of a server in `PENUMBRA_TEST_DATABASE`.
  Each test deletes every table of that database, so its name has to have
  `test` in it:

  ```sh
  PENUMBRA_TEST_DATABASE=postgresql+psycopg://penumbra:secret@localhost/penumbra_test \
    python3 -m forge check --penumbra
  PENUMBRA_TEST_DATABASE=mariadb+pymysql://penumbra:secret@localhost/penumbra_test \
    python3 -m forge check --penumbra
  ```

  In the nightly run, and for a release, the `check-penumbra-databases` job
  does both.
- Infrastructure (hooks, checks, forge, workflows, CMake, Dockerfiles) has
  no tests: use validates it. The validators of `checks/` are infrastructure
  too.
- Tests run in the debug, release, asan, tsan and rtsan presets, both
  locally and in CI, but for the labeled ones below.
- Tests that need a GPU carry the CTest label `gpu`
  (`umbra_add_test(... LABELS gpu)`). CI runners have no GPU, so the test
  presets leave them out (`ctest -LE gpu`). Run them on a GPU host with
  `python3 -m forge check --label gpu` (`ctest -L gpu`). CI still builds
  them, and the GPU module.
- A test has a time limit, so that a hang fails it instead of waiting
  forever.
  - The limit is the `execution.timeout` of its test preset in
    `CMakePresets.json`. It is 300 seconds in debug, release and coverage.
    It is 900 under the sanitizers, which run the tests several times
    slower.
  - A test executable whose tests legitimately need more sets its own,
    with a comment saying why: `umbra_add_test(... TIMEOUT <seconds>)`.
  - A test over its limit fails as `(Timeout)` with its name. Its output,
    which CTest shows, ends with the backtrace of every thread of the
    process. CTest sends the test SIGUSR1. The test's `main()`
    (`tests/main.cc`) then has `lldb` attach to it and print the stacks
    before CTest kills it.
  - This works wherever the tests run, locally or in CI, with
    `forge check` or `ctest`, in every preset. The stacks are in the job's
    log under the failed test.
- Tests run in parallel, each in a process of its own. A test shares no
  file, port or device with a test that runs beside it.
  - A test writes its files under a directory whose name holds its
    process ID, so that tests running at once never meet.
  - A test listens on a port that the system picks. A test that needs a
    fixed port, such as tev's, skips when another process holds it.
  - Tests that share something else, such as a file or a device, lock it:
    `umbra_add_test(... RESOURCE_LOCK <name>)`. Tests that lock the same
    name run one at a time. An executable names one lock at most. The `gpu`
    tests lock `gpu`, and name no other.
  - Tests that must run alone, such as those that time the machine, take
    `umbra_add_test(... RUN_SERIAL)`. ctest then runs nothing beside them.
  - Either applies to every test of the executable, and comes with a
    comment saying why.

#### Benchmarks

The Google Benchmark cases of `bench/` measure umbra's
performance-critical paths. They are informative only, as coverage is: no
number has a threshold. A crash or an error fails a run, but a slower
number never does. `python3 -m forge bench` runs them.
[bench/README.md](bench/README.md) says how they are laid out,
run, compared and kept as a baseline.

#### Fuzz targets

umbra's own parsers of bytes that come from outside its build have libFuzzer
targets in `fuzz/`. Three parse bytes from the network, which any machine on
the link can reach:

- `mdns_records_fuzzer`: the mDNS records decoder;
- `cluster_connection_fuzzer`: the framing and handshake of a cluster
  connection;
- `remote_protocol_fuzzer`: the decoders of the messages of a run that cross
  that connection, the `Read*` functions of
  `include/umbra/network/protocol/protocol.h`.

Three parse files, which come with a scene's assets or outlive the build that
wrote them:

- `ies_profile_fuzzer`: the photometry of an IES profile
  (`include/umbra/render/frontend/ies/ies_photometry.h`), through OpenUSD's
  pxrIES;
- `ies_tilt_fuzzer`: its TILT line and TILT files
  (`include/umbra/render/frontend/ies/ies_tilt.h`);
- `checkpoint_fuzzer`: what `checkpoint::ReadCheckpoint` makes of the parts of a
  checkpoint. The parts come from a file in memory behind the OpenImageIO
  bridge's functions (`fuzz/memory_exr.h`). So the decoding of OpenEXR,
  which is OpenImageIO's and OpenEXR's, is not fuzzed here.

These targets are the one exception to the rules above, granted for these
parsers only. They are added unrequested. They call each parser through the
entry point umbra calls it through, even where that is a private header of
its module (`src/network/transport/handshake.h`,
`include/umbra/render/frontend/ies/ies_photometry.h`). No other fuzz target
is added, and no other parser gets unit tests. `fuzz/fuzz.h` explains what a
target checks.

A `FUZZ_TEST` of the tests is not a fuzz target. It is a property test, run
in FuzzTest's unit-test mode from a fixed seed (see
[Testing policy](#testing-policy)), and never fuzzed. These rules do not
limit it.

- The targets build only in the `fuzz` preset (`UMBRA_FUZZ`, with the asan
  preset's sanitizers), which builds nothing else. The other presets and
  `check` never build them.
- `python3 -m forge fuzz [TARGET] [--seconds N]` builds them and fuzzes each
  one, or the one named, for 60 seconds or N.
  - A target starts from its seed corpus, `fuzz/corpus/<target>/`, and from
    what earlier runs kept in `build/fuzz/corpus/<target>/`.
  - A crash stops the command and leaves its input in `build/fuzz/`, named
    after the target. Run the target on that file
    (`build/fuzz/fuzz/<target> <file>`) to reproduce it.
- `fuzz/seeds.cc` writes the seed corpora. The encoders the parsers answer
  write the messages and the checkpoints. The IES files are written out,
  since umbra writes none. When an encoder changes, rewrite the corpora
  with `cmake --build --preset fuzz-seeds` and commit them.
- ClusterFuzzLite runs the targets in CI (`.github/workflows/fuzz.yml`):
  - an hour every day on `develop`, under ASan, which keeps the corpus the
    next runs start from;
  - half an hour under UBSan, after that hour and from its corpus;
  - a weekly pruning of that corpus;
  - ten minutes under ASan and ten under UBSan, in the nightly run on
    `develop` and on a release or hotfix pull request into `main`, whatever
    changed.

  No pull request into `develop` fuzzes. A crash fails the daily run, the
  nightly run or the release pull request.

  It builds them in its own image, `.clusterfuzzlite/Dockerfile`, on
  OSS-Fuzz's builder rather than umbra's toolchain image. The batch and
  pruning runs fuzz them in OSS-Fuzz's runner image, whose C library is
  older than the toolchain image's. The other jobs fuzz them on the CI
  runner, through `python3 -m forge fuzz --code-change` (see [Continuous
  integration](docs/maintaining.md#continuous-integration)). A crash fails
  the job, and its input is an artifact of the run.
- ClusterFuzzLite's build runs `.clusterfuzzlite/build.sh`, which runs
  `python3 -m forge fuzz --oss-fuzz` in that image.
  - It builds Imath, mdns and the header-only OpenQMC from their
    submodules' sources. The run's messages reach OpenQMC through the
    films' sampler.
  - It then builds the targets, with the IES parser of OpenUSD's submodule.
    It uses the compiler, flags and fuzzing engine that ClusterFuzzLite
    sets.
  - It puts each target in `OUT` with its seed corpus, zipped as
    `<target>_seed_corpus.zip`.
  - It needs the variables ClusterFuzzLite sets (`CXX`, `CXXFLAGS`,
    `LIB_FUZZING_ENGINE`, `SRC`, `WORK`, `OUT`), and fails when one is not
    set.

  The targets are listed once, in `FUZZ_TARGETS` of `forge/commands.py`.
  The builder's Python is 3.11, so forge's command line and what it imports
  keep to Python 3.11.


## Proposing changes

### Git flow

Umbra follows git flow:

| Branch | Purpose | Branches from | Merges into |
| --- | --- | --- | --- |
| `main` | Released code; every merge is tagged `vX.Y.Z` | | |
| `develop` | Integration of the next release | `main` | |
| `feature/<name>` | New work | `develop` | `develop` (squash) |
| `bugfix/<name>` | Fixes for unreleased code | `develop` | `develop` (squash) |
| `release/X.Y.Z` | Release preparation | `develop` | `main` and `develop` (merge commit) |
| `hotfix/X.Y.Z` | Urgent fixes for a release | `main` | `main` and `develop` (merge commit) |

- Disposable branches hold research and prototyping work: `research/<name>`
  and `prototype/<name>`.
  - They may be committed to and pushed. They never get a pull request,
    are never merged, and may be deleted at any time.
  - Their outcome, findings or a prototype, is posted as a comment on the
    issue that asked for it. Deleting the branch thus loses nothing.
  - Only the git flow branches in the table above are opened as pull
    requests.
- Branch names are kebab-case, for example `feature/wrapping-arithmetic`.
  The pre-push hook rejects other names. CI also rejects `research/` and
  `prototype/` as pull request branches. Only Dependabot's own
  `dependabot/...` branches are exempt in CI.
- Every change reaches `main` and `develop` through a pull request, merged
  on GitHub once its required checks pass. The repository's rulesets apply
  to administrators too. Nobody pushes to `main` or `develop` directly. A
  push to a pull request's branch dismisses the reviews it had.
- The ruleset of `main` requires a pull request to be up to date with it
  before it merges. That of `develop` does not, so that a merge does not
  send every other open pull request through a rebase and its CI again.
  The squash merge keeps `develop` linear. The CI of the push to `develop`
  checks what the merges made, in the debug build on both architectures.
  The nightly run checks the rest. When either fails, fix or revert the
  merge that broke it at once.
- Features and bugfixes are **squash-merged** into `develop`.
  - The ruleset of `main` allows only merge commits.
  - The ruleset of `develop` allows both squash and merge commits, since a
    release or hotfix is merged into it too.
  - GitHub cannot limit a method to a branch. So choose
    **Squash and merge** for every feature and bugfix pull request.
  - Rebase merging is disabled.
- The squash commit takes the pull request title as its header, so the
  title is a valid Conventional Commit, which CI checks. The commit body
  joins the messages of the branch's commits.
- Releases and hotfixes are merged into `main` and into `develop` with
  **Create a merge commit**. These are the `--no-ff` merges of git flow,
  which GitHub signs. The release is tagged `vX.Y.Z` on `main`; see
  [Versioning and releases](docs/maintaining.md#versioning-and-releases).
- git-flow-next is available in the devcontainer as an optional helper.

### Commit messages

Commits follow [Conventional Commits 1.0.0](https://www.conventionalcommits.org/en/v1.0.0/).
The commit-msg hook checks every commit, and CI checks every commit of a pull
request.

```text
<type>[(<scope>)][!]: <description>

[body]

[footers]
```

- **Types**: `feat`, `fix`, `perf`, `refactor`, `docs`, `test`, `build`, `ci`,
  `style`, `chore`, `revert`.
- **Scope** is optional. When present it is the name of an existing
  group or module (a directory of `src/`; `bridge` for a bridge), or one of:
  - `deps`, `ci`, `devcontainer` and `lint`;
  - `penumbra` (`apps/penumbra/`);
  - `release` (the release's images and assets).
- **Description**: English (ASCII only), imperative mood, starting in
  lowercase, no trailing period.
- **Header** at most 72 characters, followed by a blank line when there is a
  body.
- **Breaking changes** are marked with `!` after the type or scope, or with a
  `BREAKING CHANGE:` footer.
- The commit-msg hook accepts `fixup!`, `squash!` and `amend!` commits, but
  CI rejects them. Squash them locally (`git rebase --autosquash`) before
  opening or updating a pull request.
- Pull request history is linear: rebase instead of merging.
  - Only release and hotfix pull requests may contain merge commits: the
    merge commit of `main` that the branch carries into `develop`.
  - Neither the commit-msg hook (on a release or hotfix branch) nor CI
    checks those merge commits as Conventional Commits.
  - In a release or hotfix pull request into `main`, CI checks only the
    commits that are not on `develop`. The others passed the checks in
    their own pull requests.

Examples:

```text
feat(core): add wrapping multiply helper
fix: report the dirty flag when only untracked files changed
build(deps): bump googletest to v1.18.0
```

### Signed commits and tags

Every commit and release tag must be cryptographically signed.

- Signing uses SSH (`gpg.format ssh`) with your existing signing key, kept in
  the host's ssh-agent. The devcontainer forwards the agent and your host
  git configuration, so signing needs no key of its own in the container.
- The devcontainer also mounts the host's `~/.ssh` read-only, for ssh's
  configuration and known hosts. The private key files there are readable
  inside the container (`.devcontainer/devcontainer.json`).
- The pre-push hook rejects pushes that contain unsigned commits.
- CI requires every pull request commit to be reported as verified by
  GitHub. The `release-branch` job verifies that release tags are signed.
  Add your signing key to your GitHub account as a **signing key** so your
  commits verify.
- GitHub signs squash merges, Dependabot commits and automation commits
  (the devcontainer image pin update and the submodule bumps).

### Developer Certificate of Origin

Every commit must be signed off under the
[Developer Certificate of Origin 1.1](DCO). You sign off by adding a
`Signed-off-by: Name <email>` trailer. With it you certify that you wrote
the change, or otherwise have the right to submit it under the project's
license. You also certify that the record of your contribution, sign-off
included, is public. The sign-off is a statement, not a cryptographic
signature; commits need both.

- Commit with `git commit -s`, which adds the trailer from your `user.name`
  and `user.email`. The sign-off carries the email of the commit author.
  Commits from VS Code's Source Control view are signed off automatically
  (`git.alwaysSignOff` in `.vscode/settings.json`).
- Sign off with your real name. Nobody signs off on someone else's behalf.
  When you submit work written by others, keep their sign-off and add
  yours.
- To add a forgotten sign-off, amend the last commit
  (`git commit --amend --no-edit -s`) or rebase the branch
  (`git rebase --signoff develop`), then force-push it.
- The commit-msg hook and CI reject commits without a sign-off matching the
  author. Merge commits and commits authored by bots (Dependabot and the
  automation workflows) are exempt.

### Git hooks

The hooks in `.githooks/` are Python 3 standard-library executables. They
share their validators (in `checks/`) with CI, so local feedback matches CI:

- **pre-commit** checks staged files only:
  - formatting (git-clang-format, pyink, isort);
  - the shared validators;
  - the staged `CLAUDE.md` against what it copies;
  - clang-tidy in parallel, with umbra's rules, on the affected
    translation units, those that include a staged file;
  - pylint on staged Python files;
  - actionlint and the embedded Python checks on staged workflows.
- **commit-msg** validates the Conventional Commit format and the
  Developer Certificate of Origin sign-off, except on merge commits of a
  release or hotfix branch.
- **pre-push** validates branch names and rejects unsigned commits. It then
  checks what the new commits change, those on no branch of the remote
  yet. Each file takes the checks of the components that name its path, as
  in CI (see [Continuous
  integration](docs/maintaining.md#continuous-integration)):
  - the shared validators, on every changed file;
  - pylint on every Python file, when one needs `lint-python`;
  - actionlint on every workflow, when one needs `lint-workflows`;
  - a debug build and every test (`python3 -m forge check`), when one needs
    `check-umbra-debug`.

  The build is skipped when no changed file needs it, such as documents,
  most of `forge/` and `checks/`, or workflows other than `ci.yml`. It is
  also skipped when the tree of every pushed commit passed it already. A
  build and test that pass on a clean working tree record the tree of HEAD
  in `.git/umbra-checked-trees`. A clean tree has nothing changed, staged or
  untracked. Pushing the same tree again then builds nothing. A rebase
  changes the tree, even when it keeps the patch, so a rebased branch is
  built again. Each check skipped is printed with why.

The hooks use LLVM's own tools (git-clang-format, run-clang-tidy,
clang-tidy) rather than reimplementations.

The hooks check the working tree git runs them in, with that tree's
`build/debug`. A commit from a git worktree is checked against the worktree's
files, even when `core.hooksPath` names another checkout's `.githooks`.

### Claude Code settings

`.claude/settings.json` holds the project settings of Claude Code. It gives
an agent the pre-commit hook's feedback on each file as the agent edits
it. It also lets the agent run its daily commands without asking.

After each edit by the `Write` or `Edit` tool, a hook runs
`python3 -m checks.edited_file` on the file just written:

- It formats the file in place with the formatters of
  `python3 -m forge format`: clang-format for C++, isort and pyink for
  Python. It tells the agent when that changed the file, so that the agent
  reads the file again. A formatter may be missing from `PATH`, as on a
  host outside the devcontainer. The agent is then told once in a session,
  and the file is left as it is.
- It runs the shared file validators on the file. They check SPDX,
  `NOLINT`, `SAFETY`, assume-nonnull, `#pragma once` and namespaces. They
  also check the names of Imath, the limits of lines, the tense of the
  prose and the description block. It hands their messages to the agent
  unchanged. They rewrite nothing: the fix is the agent's.

Some files pass untouched: a file no formatter or validator covers, and a
file outside the checkout, in a submodule or ignored by git. A file of
another checkout, such as a git worktree, is checked by that checkout's own
copy of the module. The hook builds nothing and runs no static analysis, so
it answers within about a second. `python3 -m forge lint --since` remains
the way to clang-tidy and umbra's rules.

The allow list names the flavors an agent may run without a prompt, never a
whole program:

- `python3 -m forge` `build`, `check`, `lint`, `format`, `bench`,
  `coverage`, `fuzz`, `audit`, `stats`, `help` and `completion`. Of `deps`, only
  `--third-party`, `--vulnerability-ignores` and `--check-downloads`. The
  CI flavors of those commands, `bench --baseline` and
  `coverage --summary`, are ask rules;
- `ctest`, `cmake --build` and `cmake --preset`;
- the `gh` commands that only read: `issue view`, `issue list`, `pr view`,
  `pr list`, `pr diff`, `pr checks`, `run view` and `run list`.

Everything else still asks. That includes `forge clean`, `release`,
`image`, `ci` and `deps --pin`. It also includes `gh api`, every `gh`
command that writes, and every git command. The settings hold no deny
rule. A developer may widen the list in their own
`.claude/settings.local.json`, which is never committed.

### Pull requests

1. Open an issue first for anything beyond a small fix.
2. Branch from `develop` following the git flow naming rules.
3. Keep commits small, themed and signed. Major new functionality comes
   with its tests; see [Testing policy](#testing-policy).
4. Run `python3 -m forge check --all` inside the devcontainer: lint, the
   description check, every test preset and penumbra's tests. CI runs no
   sanitizer on a pull request into `develop`, so this run is the one that
   does before the merge.
5. Open the pull request against `develop` and fill in the template. Its title
   is a Conventional Commit.

A pull request keeps the documents in step with the code it changes:

- When it changes the modules, the flow of a render, a boundary between
  modules or the deployment, it updates
  [docs/architecture.md](docs/architecture.md) in the same pull request. So
  does a pull request that adds an ADR changing the solution strategy.
- When it changes what a user sees, it updates the [README](README.md) or
  the README of the command it changes. What a user sees is a command, an
  option, a message, or what umbra renders. The command READMEs are:
  - [apps/umbra/README.md](apps/umbra/README.md), for how umbra is used;
  - [apps/umbra/diagnostics.md](apps/umbra/diagnostics.md), for its
    messages, its stats report, its hints and its crash reports;
  - [apps/penumbra/README.md](apps/penumbra/README.md), for penumbra.
- When it changes how umbra is developed (a forge command, a hook, a
  rule), it updates this document.
- When it changes a CI job, how a dependency is kept or how a release is
  made, it updates [docs/maintaining.md](docs/maintaining.md).
- When it changes how the benchmarks run, it updates
  [bench/README.md](bench/README.md).
- A module's README follows its module.
- `CLAUDE.md` is the agents' page for the daily work. It holds the daily
  commands, the rules that most often fail the build, and the ADRs that
  govern each module.
  - It copies from this document, `.clang-tidy`, forge and `docs/adr/`,
    and owns none of it. A rule changes where it is owned, and the copy
    follows.
  - `checks/claude_md.py` checks the copies. `python3 -m forge lint` and
    the pre-commit hook run it. It fails when a function limit differs
    from `.clang-tidy`, or when a forge command line it cites is one forge
    refuses. It also fails when an ADR it cites does not exist or has
    another title, and when an ADR is in no entry of its index. And it
    fails when an entry's "revised by" note names other ADRs than the
    header of that ADR names.
  - A pull request that adds an ADR adds it to the index, under each
    module it governs.
  - An ADR that revises another says so in the header of the other:
    "Revised by docs/adr/<file>.md", and what changes. Each entry of the
    other in the index then names it: "NNNN *Title*, revised by MMMM".
- When it changes a reference image (`tests/references/*.exr`; see
  [Testing policy](#testing-policy)), its description names each one by
  its path and says why it changed. The old image, the new one and their
  difference are attached as PNG, since GitHub shows no EXR.
  - Rewrite the reference images with
    `python3 -m forge check --references`, and look at each before
    committing it.
  - The `ci-title-and-description` check fails a pull request that changes a
    reference image its description does not name. It fails a title that
    is not a Conventional Commit too.
  - Editing the title or the description runs that check again, and no
    other. The builds neither run again nor stop.

Every pull request must pass the checks the rulesets require: `ci-gate`
and `ci-title-and-description`. `ci-gate` passes only when the jobs the
pull request needs passed or were skipped. `ci-conventions` is one of them,
and checks the branch name, the commits and the image pin (see
[Continuous integration](docs/maintaining.md#continuous-integration)).

A change runs only the checks of the components it touches, and
`lint-docs` (`forge/changes.py` holds the table, and
[Continuous integration](docs/maintaining.md#continuous-integration) shows
it):

- documents, and comments alone: `lint-docs` only;
- C++ code: `lint-cpp` on what changes, and `check-umbra-debug`;
- fuzz targets: `lint-cpp` on what changes;
- the build, the submodules and the C++ lint rules: `lint-cpp` on every
  file, and the build for the first two;
- reference images: `check-umbra-debug` and `ci-title-and-description`;
- example scenes: `check-umbra-debug`;
- Python: `lint-python`, and `check-umbra-debug` for the Python the build
  runs;
- penumbra: `lint-python` and `check-penumbra`;
- workflows: `lint-workflows`, and `check-umbra-debug` for `ci.yml`;
- the image inputs, and any file no component names: every check.

CI runs these checks, by event:

- **A pull request into `develop`** needs the lint jobs of the kinds of
  file it changes (`lint-cpp`, `lint-python`, `lint-workflows` and
  `lint-docs`), penumbra's tests, and the debug build with every test. They
  run on amd64, on what the pull request changes. No sanitizer runs.
- **A push to `develop` or `main`** runs the debug build with every test,
  on amd64 and arm64, when the merge changes a component that needs it.
- **The nightly run on `develop`** runs every check, on a night when
  `develop` holds more than documents since the last night that passed. On
  both architectures, it runs every test in the debug build, in the release
  build and under ASan, TSan and RTSan. It lints every file, and builds the
  release images. It also runs penumbra's tests on each database, coverage,
  bench, the repeatable build, fuzz and vulnerabilities. A night that fails
  opens an issue labelled `nightly`. The issue names the failed jobs and the
  commits since the last night that passed.
- **A release or hotfix pull request into `main`** needs every job of CI:
  `ci-gate` then waits for the checks of the nightly run and for
  `release-branch`. Its ruleset requires `release-branch`, and
  `release-umbra-image` and `release-penumbra-image` on both architectures,
  by name too.

## Releases

[Versioning and releases](docs/maintaining.md#versioning-and-releases)
says how a release is versioned, prepared and published.

### Compatibility policy

Umbra is pre-1.0. **The API may break in any release before 1.0.0.** Until
then, breaking changes bump the minor version; see
[Versioning and releases](docs/maintaining.md#versioning-and-releases).

The protocol between a coordinator node and its render nodes is internal to a
build of umbra. Every machine of a cluster runs the same build, since two
builds may compute a sample pass differently
([ADR 0031](docs/adr/0031-a-cluster-runs-one-build-of-umbra.md)). The
protocol has no version of its own: the handshake compares the two ends'
builds alone
([ADR 0057](docs/adr/0057-the-protocol-has-no-version-of-its-own.md)). A
change to its messages or payloads is therefore not a breaking change,
before 1.0.0 or after. It takes nothing but a new build.

A few formats outlive a build, read by another build or by another
program. They are listed in
[docs/architecture.md](docs/architecture.md#formats-that-outlive-a-build).

- The greeting's layout, the mDNS service type and the TXT keys do not
  change without an ADR of their own.
- The stats file and the results of `python3 -m forge bench` carry a
  `schema` field. Every schema is 1 while umbra's version is 0.X.Y. A change
  that adds, renames or removes a field, or changes what it holds, keeps it
  at 1, and is a breaking change. From 1.0, adding a field keeps the schema,
  and any other change bumps it and is breaking.
- The line of `umbra render --dry-run` carries no schema. umbra and
  penumbra ship from one release, and penumbra refuses a line of another
  build than its own.
- The run directory's file names change only with penumbra, which reads
  them, in the same pull request.


### Symbolizing a crash report or the thread stacks

A crash report gives each frame as `(<object>+<offset>)`, followed by the
function (see
[When umbra crashes](apps/umbra/diagnostics.md#when-umbra-crashes)). So do
the thread stacks of SIGUSR1 and Ctrl-\ (see
[Where umbra is working](apps/umbra/diagnostics.md#where-umbra-is-working)).
The offset is in the object's own addresses. umbra reads the function from
the object's symbol table as it writes the report
(`docs/adr/0034-stack-reports-name-their-functions.md`), without its
parameters or template arguments.

`llvm-symbolizer` adds the file and line, and the whole signature. It reads
them from the debug info of the very build that wrote the report. That
build's ID is in the report's `objects:` list
(`llvm-readelf -n <object>` prints a binary's). Save the report to a file.
Then, in the devcontainer, from the build tree that wrote it:

```sh
sed -n 's/^ *#[0-9]* [^ ]* (\(.*\)+\(0x[0-9a-f]*\)).*/\1 \2/p' crash.txt |
  llvm-symbolizer --pretty-print
```

Each frame comes out with its function, file and line, in the report's
order. For the thread stacks, the threads' frames come one after the other,
each thread's from `#0`. Every frame but the first of a stack is the call
still running, so its line is the call's.

The release image has no `llvm-symbolizer`. Its build has a symbol table
but no debug info, and the report already names its functions. To have
their whole signatures, copy the `umbra` of the report's version out of its
image. Then name it in place of `/opt/umbra/bin/umbra`. Its frames get no
lines:

```sh
podman create --name crashed ghcr.io/sergioffpc/umbra:X.Y.Z
podman cp crashed:/opt/umbra/bin/umbra umbra-X.Y.Z
podman rm crashed
sed -n 's/^ *#[0-9]* [^ ]* (\(.*\)+\(0x[0-9a-f]*\)).*/\1 \2/p' crash.txt |
  sed 's#^/opt/umbra/bin/umbra #umbra-X.Y.Z #' | llvm-symbolizer
```

## Reporting issues

Use the issue forms for bugs and feature requests. Report security
vulnerabilities and Code of Conduct violations privately, as described in
[SECURITY.md](SECURITY.md).

## License

By contributing, you agree that your contributions are licensed under the
[Apache License, Version 2.0](LICENSE), and that copyright notices read
"Copyright The Umbra Authors".
