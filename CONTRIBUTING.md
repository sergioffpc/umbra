# Contributing to Umbra

Thank you for your interest in Umbra. This document describes how umbra is
developed: a tutorial that takes you from a fresh machine to a pull request,
then the rules every change must satisfy, as reference sections. By
participating you agree to follow the [Code of Conduct](CODE_OF_CONDUCT.md).

Before changing code, read [docs/architecture.md](docs/architecture.md),
which explains how umbra works and how it is built, and
[GLOSSARY.md](GLOSSARY.md), whose terms the code and the documents use.

All code, comments, documentation, commit messages, issues and pull requests
are written in English.

## Contents

- [Your first contribution](#your-first-contribution)
- [Repository layout](#repository-layout)
- [Environment](#environment)
  - [GPU hosts](#gpu-hosts)
  - [Apple silicon](#apple-silicon)
  - [Viewing images](#viewing-images)
- [Daily commands](#daily-commands)
- [Writing code](#writing-code)
  - [Safety rules](#safety-rules)
  - [Math](#math)
  - [Documentation](#documentation)
  - [Testing policy](#testing-policy)
- [Third-party dependencies](#third-party-dependencies)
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
  - [Versioning and releases](#versioning-and-releases)
  - [Symbolizing a crash report or the thread stacks](#symbolizing-a-crash-report-or-the-thread-stacks)
- [Reporting issues](#reporting-issues)
- [License](#license)

## Your first contribution

These steps work on any Linux x86-64 host, and on a Mac with Apple M1 or
later through Podman's Linux machine (see [Apple silicon](#apple-silicon));
a GPU and a display are optional. Each step links to the reference section
that explains it in full.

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

3. **Clone and open the devcontainer.** Clone the repository, open it in VS
   Code, and run "Dev Containers: Reopen in Container". The first start
   pulls the image and configures the debug build; the git hooks and commit
   signing are set up for you.

   ```sh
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

   > Want to watch renders in tev, inside the devcontainer? Give it your
   > display: see [Viewing images](#viewing-images).
   >
   > Have an NVIDIA GPU? Set up the host so the devcontainer sees it, and
   > `umbra devices` lists `gpu0`: see [GPU hosts](#gpu-hosts).

6. **Pick an issue and branch.** Choose an issue (open one first for
   anything beyond a small fix), then branch from `develop` with a git flow
   name (see [Git flow](#git-flow)):

   ```sh
   git switch -c feature/<issue>-<short-name> origin/develop
   ```

7. **Make your change.** Before writing code, read
   [Writing code](#writing-code): the safety rules, math and documentation
   rules apply to every line, and the hooks and CI enforce most of them.
   Run the checks CI runs before you open the pull request:

   ```sh
   python3 -m forge format
   python3 -m forge check --all
   ```

8. **Commit.** Every commit is a Conventional Commit, cryptographically
   signed and signed off under the DCO (see
   [Commit messages](#commit-messages),
   [Signed commits and tags](#signed-commits-and-tags) and
   [Developer Certificate of Origin](#developer-certificate-of-origin)).
   The devcontainer signs for you; `-s` adds the sign-off:

   ```sh
   git commit -s -m "fix(core): <what the change does>"
   ```

9. **Push and open the pull request.** Push the branch and open the pull
   request against `develop`, with a Conventional Commit as its title, and
   fill in the template (see [Pull requests](#pull-requests)):

   ```sh
   git push -u origin feature/<issue>-<short-name>
   gh pr create --base develop
   ```

10. **Read CI.** Every required job must pass before the pull request is
    squash-merged. When a job fails, its log names the check and the file;
    fix it and push again.

## Repository layout

Each directory under `src/` is a module, with its public headers under
`include/umbra/<module>/` and a README stating its responsibility; the
modules, and how they fit together, are described in
[docs/architecture.md](docs/architecture.md#5-building-block-view). The rest
of the repository:

| Path | Contents |
| --- | --- |
| `apps/umbra/` | The `umbra` executable: `main.cc` with the global options and the dispatch to a command, `command_line.{h,cc}` the parser, `commands/` one file per command with its options and its run, `render` with its request (`render_request`) and its plan (`run_plan`) beside it, and beside them the parts the commands share (devices, frames, report, tev, movies, the render node's stage); the run directory and the checkpoint file are the module `resume` (`src/resume/`) |
| `apps/penumbra/` | penumbra, umbra's render farm manager: a Python project (`pyproject.toml`), its package `penumbra/`, its dependencies pinned by hash (`requirements.txt`) and its tests (`tests/`, unittest modules `*_test.py`). CMake does not configure it, and the C++ checks leave it out |
| `tests/<module>/` | GoogleTest tests, mirroring the module tree of `src/`, and the test doubles and helpers they share, which never live in `src/`, `include/` or `apps/` (see [Testing policy](#testing-policy)). Most bridges of `src/ext/` have no tests of their own: the tests of the modules that call them exercise them. A bridge's code that two modules share, such as the OpenUSD bridge's render settings reader, is tested under `tests/ext/<dependency>/`. `tests/references/` holds the reference scenes, their reference images and the tests that compare them |
| `examples/` | Example USD scenes to render |
| `fuzz/` | libFuzzer targets of the network parsers, with their seed corpora |
| `benchmarks/<module>/` | Google Benchmark benchmarks, informative only, mirroring the module tree; `benchmarks/fixtures/` holds their synthetic scenes |
| `cmake/` | CMake modules (compiler, warnings, safety, sanitizers, hardening, build info) |
| `checks/` | Validators shared by the git hooks and CI, and clang-query rules |
| `forge/` | Developer and CI commands over the CMake presets and the checks |
| `sanitizers/` | Sanitizer suppressions and default options |
| `third_party/` | Submodules, dependency build, patches and the versions manifest |
| `docker/` | Container image definitions |
| `docs/` | The architecture, the ADRs (`docs/adr/`), the security requirements and assurance case (`docs/security.md`), the rendering references, the research notes (`docs/research/`), the architecture review (`docs/reviews/`) and the agents' instructions (`docs/agents/`) |
| `.devcontainer/` | Devcontainer configuration |
| `.githooks/` | Python git hooks |
| `.clusterfuzzlite/` | The ClusterFuzzLite build of the fuzz targets |
| `.github/` | Workflows, issue forms and repository metadata |
| `.claude/` | Claude Code's project settings and the architecture review's skill (see [Claude Code settings](#claude-code-settings)) |
| `.vscode/` | VS Code's settings, tasks and launch configurations |
| `.out-of-scope/` | The requests decided against, one file each, with the reason |

## Environment

**The devcontainer is the only supported environment.** Builds outside it are
not supported, and issues that cannot be reproduced inside it are closed.
Linux on x86-64 and on arm64 are targeted, each built natively, never
cross-compiled or emulated
([ADR 0029](docs/adr/0029-linux-arm64-is-a-native-target.md)): the build
machine's processor chooses `UMBRA_ARCH`, `x86-64-v3` on x86-64 and
`armv8.2-a+fp16+dotprod+rcpc` on arm64, both given to `-march`, for umbra
and every dependency layer
([ADR 0060](docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). ISPC,
which compiles Open Image Denoise's CPU kernels, does not see that flag and
gets its own CPU on arm64, `--cpu=cortex-a78`, the core with the baseline's
features (`third_party/config/oidn.cmake`). Neither the baseline nor the
Apple M1 has SVE while GitHub's arm64 runners do, so CI fails when a
library of the arm64 deps image uses SVE outside the functions it selects
at run time after detecting it (`python3 -m forge audit --no-sve`).
An NVIDIA GPU is optional, on x86-64 and arm64; see [GPU hosts](#gpu-hosts).

[Your first contribution](#your-first-contribution) walks through setting
it up.

The devcontainer pulls a prebuilt image pinned by content hash in
`.devcontainer/`, so every machine and every CI run uses the same LLVM 23.1.6
toolchain (clang, libc++, compiler-rt, libunwind, lld, lldb) and the same
third-party libraries; you never compile the toolchain locally. The pinned
tag is a manifest list of two images, `linux/amd64` and `linux/arm64`, each
built natively by the deps workflow, and Podman pulls the one of your
machine's architecture.

Nothing depends on a GCC runtime: CI fails when any binary of the toolchain,
of the dependencies or of an umbra build tree needs libstdc++, libgcc_s or
GCC's libatomic (`python3 -m forge audit --no-gcc-runtime`). The prebuilt tools of
the image, such as tev in `/opt/tev`, are outside that rule: umbra does not
use them (docs/adr/0018-prebuilt-tools-of-the-deps-image.md).

The image also carries the NVIDIA development stack under `/opt/cuda`, on
both architectures: CUDA 13.5 (nvcc, cudart, CCCL) and the OptiX 9.1
headers, from NVIDIA's `linux-x86_64` archives on amd64 and `linux-sbsa` on
arm64 ([ADR 0062](docs/adr/0062-gpu-devices-on-both-architectures.md)).
nvcc compiles device code only, with
clang as its host compiler; the GPU backend is a module, `libumbra-gpu.so`,
that umbra loads at run time.
CI fails when any binary other than such a module needs the CUDA driver,
`libcuda.so.1` (`python3 -m forge audit --no-libcuda`). Those NVIDIA tools are not
redistributable, so the image is a **private** package: log in to the GitHub
Container Registry before opening the devcontainer, with a personal access
token that has `read:packages`:

```sh
podman login ghcr.io --compat-auth-file ~/.docker/config.json
```

If the host's `gh` is logged in with the `read:packages` (or `write:packages`)
scope, its token works too:

```sh
gh auth token | podman login ghcr.io --username "$(gh api user --jq .login)" \
    --password-stdin --compat-auth-file ~/.docker/config.json
```

The Dev Containers extension reads only `~/.docker/config.json`, never
Podman's own login file, which lives in `$XDG_RUNTIME_DIR` and is gone after a
reboot; Podman reads `~/.docker/config.json` too.

The devcontainer is set up for VS Code Dev Containers on rootless Podman.
It maps your host user onto the container's non-root `dev` user (keep-id user
namespace), so workspace files keep your ownership, and allows ptrace with an
unconfined seccomp profile so that lldb and the sanitizers work. When it is
created it:

- installs the git hooks (`git config core.hooksPath .githooks`);
- enables SSH commit and tag signing in the repository's local configuration
  (`gpg.format ssh`, `commit.gpgsign`, `tag.gpgsign`);
- configures the debug CMake preset;
- installs the GitHub CLI (`gh`, pinned devcontainer feature) and Claude Code
  (Anthropic's native installer), with the `mattpocock-skills` plugin that
  `.claude/settings.json` enables. These developer tools are never part of
  the CI images.

Your Claude Code and `gh` logins live in the named volumes `umbra-claude` and
`umbra-gh`, so they survive rebuilds.

umbra requires `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`, without which
OpenUSD may name a stage's native instance prototypes differently in each
process and the render nodes of a cluster disagree on them; its working
commands stop with a usage error otherwise (`apps/umbra/main.cc`). umbra
cannot set it from `main`: OpenUSD reads each of its settings once, as its
libraries load, before `main`, and keeps the value, so a `TfSetenv` there
reaches neither the process nor the child of its fork. The variable is
therefore set where umbra is started: the devcontainer's `containerEnv`, the
deps and release images (`ENV`), every test through `umbra_add_test`
(CTest's `ENVIRONMENT`, `cmake/UmbraModules.cmake`) and the macro benchmarks
(`forge/bench_macro.py`). A shell outside them needs
`export USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`. See Determinism in
[docs/architecture.md](docs/architecture.md#determinism). Beside it, the
devcontainer, the images and the tests set `TF_ENV_SETTING_ALERTS_ENABLED=0`,
which silences the banner OpenUSD prints at every start for a setting the
environment overrides.

VS Code gets clangd (live clang-tidy, background index, no header insertion,
format on save), lldb-dap and CMake Tools; Microsoft's C/C++ extension is
opted out and its IntelliSense disabled. `.clangd` also attaches the static
index of the third-party sources shipped in the image, so Go to Definition and
Find References reach into the dependencies' implementations.

### GPU hosts

The GPU is optional: the same devcontainer configuration starts on a host
without one, and umbra then reports no GPU executor. On a host with an NVIDIA
GPU (RTX 5070 Ti class, `sm_120`, or newer), the devcontainer sees it once
the host is set up, on x86-64 and on an arm64 server or workstation alike
(such as an Ampere Altra or AmpereOne):

1. Install the NVIDIA driver, R590 or newer; OptiX 9.1 needs it. (An R580
   driver loads CUDA but not OptiX 9.1.) The driver's OptiX compiles the
   module's programs from the PTX of nvcc 13.5, which R615 reads.
2. Install the NVIDIA Container Toolkit, 1.18 or newer. Its
   `nvidia-cdi-refresh` service writes the CDI specification of your GPUs to
   `/var/run/cdi/nvidia.yaml` and rewrites it after every driver update. Do
   not also generate one in `/etc/cdi`: that copy goes stale on the next
   driver update, and the container then fails to mount the driver's
   libraries. After a driver update, reboot before rebuilding the container,
   so that the loaded kernel module matches the driver's libraries:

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
image natively, in the Linux virtual machine of Podman, without Rosetta or
emulation ([ADR 0029](docs/adr/0029-linux-arm64-is-a-native-target.md),
[ADR 0060](docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). The
build compiles the GPU module as on any other machine, but the devices are
CPUs only: Podman's virtual machine has no NVIDIA GPU, and Metal does not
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
architectures. To build them anyway, for example to try a change to a
Dockerfile or a dependency before the workflow runs, build them in the
machine from the repository's root on the Mac, which needs Python 3 and
git-lfs there. Each is built for the machine's architecture, arm64; the
toolchain builds LLVM and the deps image every dependency, so each takes
hours on a laptop:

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
`.devcontainer/devcontainer.json` at `localhost/umbra-deps:local` and run
"Dev Containers: Rebuild Container". Never commit that line: CI fails
while the pin is not the image of the current inputs.

### Viewing images

The image carries tev, an HDR image viewer built for comparing renders:
`tev image.exr` opens every channel and layer of an EXR, and `tev a.exr
b.exr` lets you diff the two. A program in the container can also stream
images into a running tev over its TCP protocol (port 14158).

tev opens a window on the host's display. On an X11 host, VS Code's Dev
Containers extension forwards the display on its own: it sets `DISPLAY` and
copies the X server's cookie into `~/.Xauthority`, so tev opens with no
further setup. The same display gives the terminal a clipboard, through
`xclip`.

On a Wayland session, give tev the Wayland display. The extension forwards
XWayland's display too, but copies the cookie of `$DISPLAY` alone, and
GNOME's XWayland writes its cookie with no display number, which that does
not match: the container has no `~/.Xauthority`, and tev fails with
"Authorization required" and "Could not initialize GLFW".

For a Wayland session, or X11 without the extension's forwarding, the
devcontainer does not mount the display: the mount would stop it from
starting on a host without one. Give your rootless Podman containers your
display in `~/.config/containers/containers.conf`, next to the GPU's
`devices` if you have them. For a Wayland session, replace `1000` with your
uid (`id -u`) and `wayland-0` with your `$WAYLAND_DISPLAY`:

```toml
[containers]
volumes = ["/run/user/1000/wayland-0:/run/user/1000/wayland-0"]
env = ["XDG_RUNTIME_DIR=/run/user/1000", "WAYLAND_DISPLAY=wayland-0"]
```

tev then warns that it cannot create its lock file, and that file dialogs
will not work: the container's runtime directory holds the display's socket
alone, and no portal answers there. Open images from the command line.

For an X11 session, mount the X server's sockets and name the display
(your `$DISPLAY`):

```toml
[containers]
volumes = ["/tmp/.X11-unix:/tmp/.X11-unix"]
env = ["DISPLAY=:0"]
```

The container's `dev` user is your host user, so the display accepts it
when it accepts you; with this mount, an X server that checks clients by
user needs `xhost +SI:localuser:$USER` on the host. Like the GPU's devices,
these apply to every container of your user. Rebuild the devcontainer
afterwards.

tev draws with Mesa's software renderer, which the devcontainer selects
with `__GLX_VENDOR_LIBRARY_NAME=mesa` and `LIBGL_ALWAYS_SOFTWARE=1`: on a
GPU host, the NVIDIA driver's OpenGL hangs creating tev's window.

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
python3 -m forge fuzz                 # fuzz the network parsers, 60 s each
python3 -m forge bench                # run the benchmarks, file the results
python3 -m forge bench --compare HEAD~1 HEAD   # compare two commits' results
python3 -m forge format               # format the C++ and Python sources
python3 -m forge check --penumbra     # penumbra's tests
python3 -m forge check --references   # rewrite the reference images
python3 -m forge check --all          # everything to run before a pull request
python3 -m forge lint --json lint.json        # the failures as JSON records too
python3 -m forge check --junit junit.xml      # the tests' JUnit report too
```

forge has one command per domain, and each way to run a command is one of
its flavors, selected by an option: `check --preset asan` builds and tests
the ASan preset, `bench --compare` compares two runs instead of running the
benchmarks, `clean --all` removes the build trees instead of cleaning them.
Two flavors, or a flavor with an option it does not take, such as
`check --all --preset asan`, are a usage error, which exits 2.

`check --filter REGEX` and `check --since BASE` narrow a run, with any
preset and label and with each other, and build only the test executables
they run. `--filter` runs the tests whose CTest name matches, and fails when
none does. `--since` runs the tests that the files changed since the commit
`BASE`, in the working tree, can affect: through the includes, the targets
that compile a changed file, and the targets that link them or are built
after them (`forge/test_selection.py`). A change to the build configuration,
the image or a file the graphs cannot place, such as a scene a test reads,
runs every test; one that reaches no test runs none, and says so. A narrowed
run is the fast loop while writing, never the gate: the git hooks and CI run
every test.

`python3 -m forge help` (or `--help`, or no command at all) lists the
commands, each with its flavors, those only CI runs marked `(CI)`, and
`python3 -m forge help <command>` (or `<command> --help`) says what each
flavor does and derives, with its options and an example.

The checks print their failures for a person, and on request write them for
a program too. `lint --json FILE` (`-` for stdout) writes every failure of
the lint, whichever check found it, as a JSON array of records, empty when
nothing failed; lint stops at the first of its checks that fails, so the
records are those of the checks that ran. A record has four fields:

- `file`: the path from the repository root, or `null`;
- `line`: the line, from 1, or `null`;
- `rule`: the validator's or the check's own name: a validator's module
  name, such as `spdx`, `nolint`, `branch_name` or `commit_message`,
  `formatting`, a clang-tidy check such as `bugprone-unused-return-value`, a
  clang-query rule such as `umbra-bool-parameter`, a pylint symbol or an
  actionlint rule; a tool that failed without a finding is named by the
  tool, such as `clang-tidy` or `unittest`;
- `message`: what is wrong.

A failure about no file or no line, such as a branch name, a commit message
or a whole kind of sources not formatted, has `null` there. What is printed
on stderr, and the exit status, are the same with and without the option;
with `-`, stdout holds the records alone, and what the tools print there
goes to stderr. A validator run alone takes the same option and writes the
same records: `python3 -m checks.<validator> --json FILE`, and
`checks.conventions` for every file validator. `check --junit FILE` has
ctest write its JUnit report of the run: one result per test, with its
output, a test that timed out or crashed included. `lint --summary FILE` and
`check --summary FILE` turn the records or the report into a Markdown table
of the failures, each with its file and line, in a CI job's summary or
printed.

`python3 -m forge completion bash` prints the bash script that completes
the commands, their flavors and options, and the values of the options with
a fixed set (the presets, the CTest labels, the bench suites, the shell),
for `python3 -m forge` and for the alias `forge`. The devcontainer installs
it, with the alias, in `~/.bashrc`. Elsewhere, write the script from the
repository root and source it from `~/.bashrc`:

```sh
python3 -m forge completion bash > ~/.local/share/forge/forge.bash
echo 'alias forge="python3 -m forge"' >> ~/.bashrc
echo 'source ~/.local/share/forge/forge.bash' >> ~/.bashrc
```

The alias, like `python3 -m forge`, runs from the repository root.

The devcontainer completes umbra in bash too: `~/.bashrc` sources a loader
that, the first time a shell completes `umbra`, asks the umbra being
completed (`build/debug/bin/umbra`, or any other build) for its script,
`umbra completion bash`. A new shell picks up the options of the umbra
built last.

Every preset compiles through ccache, which the image carries, when the
build finds it (`cmake/UmbraCompiler.cmake`): a file
compiled before with the same source, flags and compiler is taken from the
cache instead of compiled again, so switching branches or presets rebuilds
only what differs. `ccache --show-stats` shows its hits and size.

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
([ADR 0029](docs/adr/0029-linux-arm64-is-a-native-target.md)): each is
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
policy](#testing-policy)). A job that calls a reusable workflow cannot set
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
same events (see [Benchmarks](#benchmarks)). A pull request that changes a
network parser, its fuzz targets or their build also runs the `fuzz`
workflow (see [Fuzz targets](#fuzz-targets)).

On a pull request, `lint` analyzes only what it changes: clang-tidy and the
clang-query rules the translation units its files affect, pylint every
Python file when it changes one, actionlint every workflow when it changes
one. It lints every file when the pull request changes what they all depend
on: a `CMakeLists.txt`, `cmake/`, `CMakePresets.json`, the image
(`docker/`, `.devcontainer/`, `third_party/`), a linter's configuration or
rules, or the scripts that select the files and run the linters. A push to `develop` or `main` runs every
job over every file.

## Writing code

### Safety rules

Umbra aims for as many safety guarantees as C++ allows: memory, thread,
lifetime, nullability, integer and conversion safety, and explicit
ownership. These rules are enforced by compiler errors, clang-tidy,
clang-query, the hooks and CI.

#### Errors and language features

- C++23 with compiler extensions off.
- Exceptions and RTTI are disabled. Errors are returned as
  `std::expected<T, Error>` with the project's `[[nodiscard]]` error type
  (or another error type where one fits).
- Results are must-use: discarding any `std::expected` fails
  lint (`bugprone-unused-return-value`), and a cast to `void` does not
  silence it.
- Only the `umbra::ext::<dep>` bridge modules (under `src/ext/` and
  `include/umbra/ext/`) and the render delegate, `umbra::delegate` (under
  `src/delegate/` and `include/umbra/delegate/`), are built with RTTI and
  exceptions.
- Who may call a dependency is decided in
  docs/adr/0032-a-bridge-is-not-a-gateway.md, and what a bridge holds in
  docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md; the bridges
  and their rules are described in `src/ext/README.md`. Review checks
  them.

#### Memory and ownership

- `-Wunsafe-buffer-usage` is an error: no pointer arithmetic or raw indexing.
  Unsafe buffer access is allowed only between the unsafe-buffer begin/end
  macros of the safety header (`include/umbra/core/safety.h`),
  **immediately preceded by a `// SAFETY:` comment** that explains why the
  access is sound. The hooks and CI verify the comment.
- No raw `new`/`delete`/`malloc`/`free`, no C arrays. Follow the rule of
  five, make locals `const` by default, a pointer that is never made to
  point elsewhere included (`T* const`), initialize everything, and mark
  single-argument constructors `explicit`. Use-after-move is detected. An
  opaque handle of a C library, a typedef of a pointer that is never
  reseated, is `const` too, with a `NOLINT(misc-misplaced-const)` saying so.

#### Lifetimes

- Functions that return references, pointers, spans or views derived from
  `this` or from a parameter **must** be marked with the lifetimebound macro
  (or the lifetime-capture-by macro when storing a reference). Owner and
  pointer types use the gsl Owner/Pointer annotation macros. All safety
  macros live in the safety header and are prefixed `UMBRA_`.
- `-Wdangling` and the experimental lifetime-safety analysis are errors.
  The experimental and beta analyses sit behind the `UMBRA_EXPERIMENTAL_SAFETY`
  CMake option (ON); turn it off only to work around a noisy compiler release.

#### Thread safety

- Shared mutable state must be guarded by a capability, atomic, or `const`.
- Clang Thread Safety Analysis is an error. Annotate locks and guarded data
  with the capability, guarded-by, requires, excludes and acquire/release
  macros. ThreadSanitizer in CI is the runtime backstop.
- ThreadSanitizer targets umbra's own code. `sanitizers/tsan.supp` may only
  suppress reports from uninstrumented dependencies proven to cause false
  positives (`called_from_lib`), each entry preceded by a comment that
  justifies it.
- Call the core floating-point configuration function (FTZ/DAZ) first on
  every thread, tests included.

#### Nullability

- Every header wraps its declarations in the assume-nonnull begin/end macros;
  the hooks and CI verify it. Pointers are non-null by default, and nullable
  pointers are marked with the nullable macro.
- Nullability warnings are errors, the clang analyzer nullability checks run,
  and test builds run the nullability sanitizer.

#### Integers, conversions and booleans

- Implicit narrowing, sign, 64-to-32, int, float and double-promotion
  conversions are errors: write an explicit `static_cast`.
- Test builds abort on signed and unsigned overflow, implicit conversion,
  shift, divide-by-zero and float-cast overflow. Intentional overflow (RNG,
  hashing) uses the wrapping arithmetic helpers of
  `include/umbra/core/wrapping.h` only.
- `bool` parameters and `bool` members are forbidden (including
  `std::optional<bool>`, `std::vector<bool>` and `std::bitset` used as flags).
  Use an `enum class` with an explicit underlying type.
- `bool` is allowed only as a predicate return type, a local variable, or
  `std::atomic<bool>` for inter-thread signaling. Predicates start with
  `Is`, `Has`, `Can`, `Should`, `Contains` or `Equals`.
- Implicit conversions to `bool` are errors: compare explicitly.

#### Shadowed names

- A name that shadows another is a compile error (`-Wshadow`): a local that
  hides a parameter, an outer local, a field or a global. In device code
  nvcc's front end makes a local that hides a local or a parameter an
  error, and its host compiler takes `-Wshadow`.
- Fix a shadow by renaming, never with a `#pragma clang diagnostic` or a
  `NOLINT`. An init-capture that moves a variable into a lambda under the
  same name (`[frame = std::move(frame)]`) keeps that name: `-Wshadow`
  does not report it.

#### Floating point

- `-ffast-math` is never applied globally. Fast-math is allowed only in local
  regions using clang floating-point pragmas, **preceded by a `// SAFETY:`
  comment** that justifies the precision trade-off.

#### Interrupted system calls

- A blocking system call that umbra makes itself retries on `EINTR`
  instead of failing. SIGUSR1 and SIGQUIT, which ask for the threads'
  stacks, reach every thread of the process, and SIGINT, SIGTERM and SIGTSTP
  are handled too; `SA_RESTART` resumes `read`, `write`, `send` and `recv`
  on a blocking socket, but `poll`, `epoll_wait`, `select`, `nanosleep`
  and a socket with a timeout return `EINTR` regardless
  (signal(7), "Interruption of system calls and library functions by
  signal handlers"). A wait with a timeout may wait again for the whole
  time, so a signal may lengthen it
  ([0033](docs/adr/0033-diagnostic-signals-are-handled-in-process.md)).

#### Invariants

Review checks these rules; no tool does
([0059](docs/adr/0059-invariants-no-type-expresses-are-asserted.md)).

- An invariant that no type expresses, and whose violation would corrupt
  state silently, gets an `UMBRA_ASSERT(condition, "why it always holds")`
  from the safety header, where it lives: the sentence says why the
  condition holds, not what it is. A broken one writes its line on stderr
  and aborts, in every build, so that the crash report shows it; in a GPU
  kernel, which has no stderr, it traps.
- In practice that means:
  1. invariants between structures: the passes a ledger holds and the
     render nodes that hold them, a film and the write or send that reads
     it;
  2. the transitions of a state machine, such as `Member::State`,
     `FrameFeeds`' `Due` and `FilmRelease`;
  3. what a caller owes a module that the compiler cannot see, such as
     `Members::Begin` before the first `Next`;
  4. the arithmetic of passes and films: ranges sorted and disjoint, a
     chunk within its film, counts that add up.
- Not for input or failures of the system (bytes from the network, files,
  OpenUSD), which stay `std::expected`, and not on every function, where
  an assertion would restate the signature.
- The hot path uses `UMBRA_DEBUG_ASSERT`, compiled out of Release builds
  ([0003](docs/adr/0003-no-allocations-on-the-hot-path.md)); it may stand
  in a nonblocking function, and in single-source code.
- An exhaustive `switch` ends with `UMBRA_UNREACHABLE("why")` rather than
  a return no value reaches.

#### Style and lint

C++ follows the
[Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html)
and Python follows the
[Google Python Style Guide](https://google.github.io/styleguide/pyguide.html).
Where this document is stricter (C++23, the safety rules above, the extra
clang-tidy families and the function limits below) or different
(`#pragma once` below), this document wins.

- Formatting is clang-format with Google style; pointers bind to the type
  (`int* p`), as in Google style.
- clang-tidy and the clang-query rules analyze umbra's own code: the
  translation units of `apps/` and `src/`, and through them the headers of
  `include/`. Tests and benchmarks are not linted; they are still formatted
  and checked by the shared validators.
- clang-tidy runs the google, bugprone, cert, cppcoreguidelines,
  clang-analyzer, concurrency, misc, modernize, performance, portability and
  readability families, all as errors. It runs through
  [ctcache](https://github.com/matus-chochlik/ctcache), pinned in the
  devcontainer image, which skips a translation unit whose inputs match an
  earlier clean run; `checks/lint.py` describes what it compares and where
  the cache lives, and CI keeps it between runs.
- Google naming: `CamelCase` types and functions, `lower_case` variables,
  trailing underscore for class members, `kConstants`, `UMBRA_` macros.
- Every header, device code's `.cuh` included, is included once by
  `#pragma once`, its first directive, right after the SPDX header and the
  description block; never by an include guard. This departs from Google
  style: a guard's name is one more thing to invent, keep unique and rename
  when the file moves, and umbra builds with clang only (nvcc's host
  compiler too), whose `#pragma once` is safe in a tree that never reaches
  a header by two paths. `checks/pragma_once.py`, among the shared
  validators, fails a header without it or with a guard, and clang-tidy's
  `portability-avoid-pragma-once` is off.
- Functions are limited to 40 lines, 30 statements, 8 branches, nesting depth
  3, 5 parameters, 12 variables and cognitive complexity 15.
- Files are limited too: 800 lines for a `.cc` or `.cu` of `src/` and
  `apps/umbra/`, 500 lines for a header of `include/` and `src/` (a `.in`
  template counts as the file a build configures from it), and no
  limit in `tests/`, `benchmarks/` and `fuzz/`. Every line counts, comments
  and blank lines included, since a reader takes them all in; a file read in
  pieces loses the invariants of the pieces not read. A file over its limit
  is split along clean boundaries, one concept per file, never cut at a line
  count. A file that is one concept and cannot be cut cleanly, such as a
  table of data, is an exception, listed with its reason in `EXCEPTIONS` of
  `checks/file_length.py`, the validator that enforces the limits.
- Every `NOLINT` names the check and gives a reason, for example
  `// NOLINT(bugprone-narrowing-conversions): <reason>`. The clang-query
  rules (`checks/queries/`: `umbra-bool-parameter`, `umbra-bool-field`,
  `umbra-predicate-name`) honor `NOLINT(umbra-<rule>)` on the line, or
  `NOLINTNEXTLINE(umbra-<rule>)` on the line above, only when it carries a
  reason.
- The namespace matches the directory: `umbra::<module>` in
  `include/umbra/<module>/`, `src/<module>/` and `tests/<module>/`
  (`umbra::ext::<dep>` for bridges), or a namespace nested in it.
- Python (`checks/`, `forge/`, `apps/penumbra/` and the extensionless
  scripts in `.githooks/`) is enforced like C++: [Pyink](https://github.com/google/pyink)
  formats it (80 columns, 4-space indent, configured in `pyproject.toml`),
  isort orders the imports (`profile = "google"`), and pylint lints it with
  Google's unmodified `pylintrc` (`.pylintrc`). The versions are pinned in
  the devcontainer image.
- Workflows are linted with actionlint, which runs shellcheck on their
  scripts; both are pinned in the devcontainer image.
- Shell, in scripts, workflow steps and the `RUN` instructions of the
  Dockerfiles, follows
  [Google's Shell Style Guide](https://google.github.io/styleguide/shellguide.html):
  bash only, with errexit, nounset and pipefail (a Dockerfile stage sets
  `SHELL ["/bin/bash", "-o", "errexit", "-o", "nounset", "-o", "pipefail", "-c"]`
  before its first `RUN`); 2-space indent and 80 columns; `[[ ]]` and
  `$(...)`; every expansion quoted and braced (`"${name}"`); lowercase
  variables, `local` in functions, and uppercase `readonly` constants and
  environment variables; a long command broken before its `&&`, `||` or `|`.
- CI logic lives in forge: the workflows' steps run forge commands.
  Python embedded in a workflow is written as a quoted heredoc read
  by `python3 -` (`python3 - <<'EOF'`), follows the same Google style (a
  `main()` and the `__main__` guard, no module-level logic) and is checked
  like a Python file: `python3 -m forge lint` and the pre-commit hook extract
  it (`python3 -m checks.embedded` prints what they find) and fail when pyink
  or isort would change it or pylint reports anything. Format it by hand.
- Every pylint suppression names the message and gives a reason, for example
  `# pylint: disable=invalid-name` after a comment explaining why. The git
  hooks are the only standing exception to Google's naming and import rules:
  git fixes their file names, and they add the repository root to the import
  path before importing `checks`. `forge/__main__.py` also disables
  `invalid-name`, because Python fixes the name of a package's entry point.

#### Modules

- Each module is a static CMake library that sees its own headers and those
  of the modules it depends on. It links them publicly, so it also sees,
  through them, the headers of their dependencies; include only the headers
  of the modules it names in `DEPENDS`, which review checks.
- The module graph must be acyclic, and no module may reach a target the
  rules of `docs/architecture.md` (*Level 1*) keep it apart from: no
  OpenUSD below the render delegate, no bridge under `device`, no Hydra in
  the coordinator, `remote` or `resume`, and no edge between `delegate` and
  `remote`. `python3 -m forge lint --only modules` checks both, and
  CI runs it; its table of rules is `APART` in `forge/modules.py`. It also
  fails when a target other than a test or a benchmark reaches a
  test-support library (see [Testing policy](#testing-policy)).
- Each module has a short README stating its single responsibility.

#### Licensing

- Every source file starts with an SPDX header identifying the license as
  `Apache-2.0` (`SPDX-License-Identifier: Apache-2.0`); the hooks and CI
  verify it.

- Third-party dependencies must use a license on the allow-list:
  Apache-2.0 (including `Apache-2.0 WITH LLVM-exception`), BSD-2-Clause,
  BSD-3-Clause, MIT, ISC, Zlib, BSL-1.0 or Unlicense. CI checks the license
  expressions of the versions manifest.
- `LGPL-2.1-or-later` is allowed for FFmpeg (`third_party/FFmpeg`) only,
  and the check refuses it for any other submodule
  (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
- A tool of the deps image, a program that umbra neither links nor loads
  nor runs, such as tev, may instead be taken prebuilt from its release,
  pinned by version and SHA-256, into `/opt/<tool>`. It may then have a
  copyleft license, is listed under **Prebuilt tools** in the versions
  manifest, and never enters a release image
  (docs/adr/0018-prebuilt-tools-of-the-deps-image.md).

### Math

Review checks these rules; no tool does.

- umbra's code names umbra's math types, `umbra::math`
  (`include/umbra/math/`): a `Point`, a `Vector`, a `Direction` and a
  `Normal` typed by their coordinate space and scalar (`Pointf<World>`,
  `Vectord<Object>`), and a `Transform<From, To>` between two spaces. A
  `Direction` is of unit length: made by `Normalized`, which gives the
  length too, or by the checked `FromUnit`; a cosine is `Cosine`, between
  directions and normals, never a `Dot` of vectors. A value of the wrong
  space, or of the wrong kind, does not compile; never escape that with a
  conversion to Imath and back. Imath is the framework underneath, named
  only in `umbra::math` and in the bridges
  (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
- The migration is in stages: the device's interface (render data, the
  film, the light shapes, the camera rays), its single-source code, the
  CPU and GPU devices and the render delegate use `umbra::math` today, and
  the rest of the code still names Imath's types. Where migrated code meets
  code that is not, `FromImath` and `ToImath` mark the crossing. New code
  for points, vectors, directions, normals and transforms uses
  `umbra::math`; Imath's other types (2D vectors, 3×3 matrices, colors,
  boxes, quaternions) stay until the last stage.
- Never write a math function or type that Imath already has: dot and
  cross products, normalization, `Imath::lerp`, `Imath::clamp`, transforms
  of points and vectors, inverses, bounds. Every operation of
  `umbra::math` forwards to Imath's; a helper Imath lacks is built on
  Imath's types, in `umbra::math`.
- OpenUSD's Gf types stay at the Hydra boundary: the render delegate
  converts them to umbra's math types where it reads them from Hydra, a
  quaternion to Imath's, and computes only with those past that read
  (`src/delegate/gf.h`).
- Imath's throwing parts are not used: `Frustum` and the `exc`/`singExc`
  variants of the matrix functions. umbra checks degenerate input itself and
  returns `std::expected`.
- Where a device fixes a layout (Embree's, OptiX's), umbra's type keeps it
  around Imath's type, or converts at that crossing
  (docs/adr/0019-imath-is-the-math-framework.md).

### Documentation

umbra's C++ teaches the rendering theory it implements
(docs/adr/0020-code-teaches-rendering-theory.md). Review checks these rules;
the `descriptions` job checks only that every file has a description block.

- **Reader.** The reader knows modern C++ and is learning computer graphics.
  Comments teach the theory (the mathematics, the physics of light, the
  algorithms), never the language: `std::expected`, attributes and move
  semantics are not explained.
- **Scope.** The C++ in `src/`, `include/`, `apps/`, `tests/` and
  `benchmarks/`. Python, CMake, shell, Docker and YAML follow their own
  rules above; `third_party/` and its patches are out.
- **The theory lives in the code.** A file's description holds the full
  theory of what it implements; there is no separate theory document.
- **Owner file.** A concept several files share (the camera model, the
  units of light, the color spaces, ...) has one owner file, usually where
  it is implemented, which explains it in full. Every other file summarizes
  it in one or two sentences and points at the owner by path
  (`See include/umbra/device/camera_rays.h.`).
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
- **What gets documented.** Every named declaration outside a function body:
  classes, structs, enums and each enumerator, functions and methods
  (public, private and in anonymous namespaces), fields, type aliases,
  constants, macros and concepts. Exempt: local variables, overrides that
  only fulfill the base's contract (say which base when it is not obvious),
  and special members that do nothing special (`= default`). Inside a
  function, every step of the algorithm that is not obvious is commented.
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
  it exists. An accessor's field carries the full documentation; the
  accessor says what the field does not (whether it may change during a
  render, whether it is cheap), or else points at the field
  (`See code_.`).
- **Sources are cited.** When the code implements a published method, the
  owner file cites it at the end of the explanation: authors, title, year,
  venue, DOI or stable URL, and the section or equation used
  (`eq. 14 of Walter et al. 2007`). Where the code departs from the source,
  it says how and why. Textbook theory (Snell's law) needs no citation.
- **Terms.** umbra's terms follow `GLOSSARY.md` exactly, its `_Avoid:_`
  lists included, and are not redefined in code. Computer graphics terms
  (radiance, BSDF, PDF, Monte Carlo estimator, tangent space) are defined in
  full in their owner file, and in one sentence with a pointer to the owner
  where another file first uses them. `GLOSSARY.md` holds umbra's domain,
  and what the acronyms of umbra's documents and code stand for.
- **File description.** One block that continues the SPDX header's comment
  after a bare `//` line, in prose, without mandatory headings, always in
  this order:
  1. *What it is*: one or two sentences on the file's role in a render.
  2. *Theory*: the full concept if the file owns it, otherwise the summary
     and the pointer. Formulas in Unicode, every symbol defined with its
     units.
  3. *How* (`.cc` only): the algorithm in numbered steps.
  4. *Sources*: the citations, when there are any.

  A file with no theory (`apps/`, the utilities of `core`) keeps only 1 and,
  in a `.cc`, 3.

A file description that teaches, in a header that owns its concept:

```cpp
// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter every device samples its camera rays with: where in a
// pixel each sample lands, so that the pixel's value is the image filtered
// by a Blackman-Harris window rather than a box. ...
//
// Reconstruction. The radiance L reaching the film is a continuous image;
// a pixel is one value of it. ... A pixel's value is instead a weighted
// average of L around its center,
//
//   I = ∫ f(x − c) L(x) dx / ∫ f(x) dx
//
// with x a point of the film and c the pixel's center, both in pixels, and
// f the filter, unitless, which falls to 0 a little way from the center.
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

### Testing policy

- Tests use GoogleTest through CTest and exercise the **public interface** of
  a module only, never generated headers or internal plumbing.
- **No code in `src/`, `include/` or `apps/` exists only to support the
  tests.** A test double, a fixture or a helper the tests share lives under
  `tests/`; a function or type that no production code calls is either
  called by production code, or deleted with its tests. When production
  computes something another way than such a function, production calls
  the function if it duplicates it, and otherwise the tests check the way
  production computes it; production never changes its behavior only to
  give a function a caller.
  Test support that the tests of several modules or the benchmarks share is
  a static library of `tests/<module>/`, `umbra_<module>_test_support`
  (`umbra_add_test_support` in `cmake/UmbraModules.cmake`), linked by the
  test and benchmark targets that need it, such as cluster's transport in
  memory (`tests/cluster/in_memory_transport.h`); support that one test
  executable compiles in, such as `tests/delegate/stage_render.h`, stays
  beside its tests. `python3 -m forge lint --only modules` fails when any
  other target reaches a test-support library.
- A pull request that adds major new functionality adds tests of it to the
  automated suite, in the same pull request, whatever the module: rendering,
  the network, the command line or files. A smaller change adds tests when
  the maintainers ask for them. Third-party dependencies are never tested.
- No rule asks for a test of every source file, and there is no coverage
  gate: coverage informs, with no minimum to meet. The coverage preset
  (`python3 -m forge coverage`: clang source-based coverage, merged with
  llvm-profdata) writes llvm-cov reports of every source file of `src/` to
  `build/coverage/report/`
  (`summary.txt` and `html/index.html`): a file no test reaches is listed at
  0%. The tests and the bridges to the dependencies (`src/ext/`) are left
  out, and the GPU module, which needs a GPU, is reported apart
  (`gpu-summary.txt`). `python3 -m forge coverage --summary` prints the
  coverage per module. CI's `coverage` job runs both on every push to
  `develop`, for information only.
- A tested source file gets one test file under `tests/<module>/`, mirroring
  the module tree. A module's tests build into one executable,
  `build/<preset>/tests/<module>/umbra_<module>_tests`; run one test of it
  with `--gtest_filter=<Suite>.<Test>`.
- A property test states once what holds for every input of a domain, such
  as "`WrappingMul` is the product modulo 2ᴺ" (`tests/core/wrapping_test.cc`),
  and checks it on inputs that FuzzTest generates: a `FUZZ_TEST` in a test
  file, in an executable that `umbra_add_test(... FUZZTEST ...)` links to
  FuzzTest, whose `main()` (`tests/main.cc`) registers each one as a
  GoogleTest test. It runs in FuzzTest's unit-test mode only, about a second
  of inputs, under CTest with the other tests and in every preset; never in
  its fuzzing mode. The inputs come from a seed that CTest sets for every
  test, `FUZZTEST_PRNG_SEED` (`cmake/UmbraModules.cmake`), the same on every
  run: every run draws the same sequence of inputs, a slower one checking
  less of it, so that a failure is never a flake; a failure prints the input that
  broke the property, a regression test of it, and the seed. Set another
  seed in the environment to check other inputs. FuzzTest, and RE2, which
  it links, are libraries of the deps image that only tests link:
  `python3 -m forge lint --only modules` fails when any other target
  reaches either.
- Tests are not linted, so the function limits do not bind a test's body;
  they are formatted and checked by the shared validators (see
  [Style and lint](#style-and-lint)).
- Tests cover the libraries of `src/`. The umbra program of `apps/umbra/`
  mostly glues what they offer together, so it has no benchmarks of its own
  parts, and unit tests only of the parts it owns beyond the glue: how it
  presents the diagnostics the libraries report through `core`
  (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md), its
  log and progress outputs on stderr, built as the library
  `umbra_app_diagnostics` and tested in `tests/umbra/`
  (`umbra_app_tests`), and its CPU check, which `tests/cpu_check/`
  (`umbra_cpu_check_tests`) checks on the features of CPUs other than the
  host's, which no run of the executable can reach. A library's test that
  checks what it logs or reports installs the sinks of
  `tests/core/diagnostics_capture.h`, since `core` writes nothing without a
  sink.
  What only the glue does, the fork of
  `umbra render`'s render node, the signals, the command line and a
  cluster's processes finding each other, is tested end to end, against
  the built executable, by `tests/end_to_end/` (`umbra_end_to_end_tests`):
  each test starts `bin/umbra` in processes of its own, with the
  environment umbra requires, which CTest sets for every test
  (`USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1`), and reads back the files it
  wrote. A test that needs mDNS takes the first interface with IPv4
  multicast but loopback, or `UMBRA_TEST_INTERFACE`, and skips without one.
- The reference image tests, `tests/references/` (`umbra_reference_tests`),
  are end-to-end tests too: each scene there, `<scene>.usda`, is rendered
  by the built `umbra` on the CPU device and compared, pixel by pixel, with
  its reference image, `<scene>.exr` beside it, which the repository keeps. A
  pixel fails when, in any channel, |rendered − reference| > absolute
  tolerance + relative tolerance × |reference|, and the test fails when any
  pixel does, or when the two differ in a channel, the resolution or the
  data window. The tolerances are stated once, in
  `tests/references/reference_image.h`, with the measurement that justifies
  them; they cover the rounding that another architecture or preset
  changes, not a change of what is rendered. The reference images are
  rendered by the release preset, on the CPU, and one reference image
  serves amd64 and arm64 and every preset; the GPU is compared with the
  CPU, not with a reference image. A failure says how many pixels failed,
  the greatest error and its pixel, and writes the render, the reference
  image and their difference under the build tree,
  `build/<preset>/reference-failures/<scene>/`
  (`rendered.exr`, `reference.exr`, and `difference.exr` when the two have
  the same channels and windows): open them with
  `tev` (see [Viewing images](#viewing-images)). In CI they are an artifact
  of the job, `reference-failures-<preset>-<arch>`.
  `python3 -m forge check --references` renders every scene again with the
  release preset and rewrites its reference image; nothing else writes one, no
  test and no hook, and the same commit on the same machine writes the same
  bytes. A scene renders one frame of one product, small, about 64×64
  pixels, and with one sample per pixel: a frame of several sample passes
  folds them as running means in films whose passes depend on the run's
  timing, so its last bits vary from run to run, and its reference image
  would change at every rewrite. A feature that moves pixels adds a scene
  of its own, with its reference image. The reference images' budget, which
  `checks/reference_budget.py` validates among the shared validators, is
  64 KiB a file and 1 MiB in all.
- penumbra (`apps/penumbra/`) is an application of its own, in Python, and
  has tests of its own: unittest modules `*_test.py` in
  `apps/penumbra/tests/`, which `python3 -m forge check --penumbra` runs
  against its pinned dependencies, installed in
  `build/penumbra/site-packages`, and CI's `penumbra` job runs on every
  pull request that changes it.
- Infrastructure (hooks, checks, forge, workflows, CMake, Dockerfiles) has
  no tests; it is validated by use. The exception is a validator of
  `checks/` whose rule a test pins down: its unittest module sits beside
  it, `checks/<validator>_test.py`, and `python3 -m forge lint` runs every
  such module.
- Tests run in the debug, release, asan, tsan and rtsan presets, both
  locally and in CI, but for the labeled ones below.
- Tests that need a GPU carry the CTest label `gpu` (`umbra_add_test(...
  LABELS gpu)`). CI runners have no GPU, so the test presets leave them out
  (`ctest -LE gpu`); run them on a GPU host with
  `python3 -m forge check --label gpu` (`ctest -L gpu`). CI still builds
  them, and the GPU module.
- A test has a time limit, so that a hang fails it instead of waiting
  forever: the `execution.timeout` of its test preset in
  `CMakePresets.json`, 300 seconds in debug, release and coverage and 900
  under the sanitizers, which run the tests several times slower. A test
  executable whose tests legitimately need more sets its own, with a comment
  saying why: `umbra_add_test(... TIMEOUT <seconds>)`. A test over its limit
  fails as `(Timeout)` with its name, and its output, which CTest shows,
  ends with the backtrace of every thread of the process: CTest sends it
  SIGUSR1, and the test's `main()` (`tests/main.cc`) has `lldb` attach to it
  and print them before CTest kills it. This works wherever the tests run,
  locally or in CI, with `forge check` or `ctest`, in every preset; the
  stacks are in the job's log under the failed test.

#### Benchmarks

The Google Benchmark cases of `benchmarks/` measure umbra's
performance-critical paths. They are informative only, as coverage is: no
threshold, no gate and no required check. A crash or an error fails a run; a
slower number never does.

- One directory per module, mirroring `src/` as `tests/` does, and one
  executable each, in `bin/` of the build tree: `umbra_cluster_benchmarks`,
  `umbra_delegate_benchmarks`,
  `umbra_device_benchmarks` and, with the
  GPU module, `umbra_gpu_benchmarks` (`benchmarks/device/gpu/`).
- `UMBRA_BENCHMARKS` builds them. The debug and release presets keep it on,
  so that they keep compiling; the asan, tsan, rtsan, coverage and fuzz
  presets turn it off. Numbers count only from the release preset.
- A case times a public seam, as a test does, and leaves the hot path as it
  is (docs/adr/0003-no-allocations-on-the-hot-path.md): it allocates and
  commits before its timed loop, and times around `Commit`, `Render` or
  `TakeFilms`. Its file opens with a description that says what it
  measures and why that stands for a real render.
- `benchmarks/fixtures/scenes.h` (`umbra::fixtures`) builds seeded
  synthetic scenes, each a change set with a camera: a plane, a cloud of
  triangles and an instanced cloud. `benchmarks/fixtures/films.h` lays out
  the films a merge case folds together, 1080p to 8K with 1 or 4 vars, and
  reports a merge's rate as a share of a memcpy of the same films, its
  roofline. `benchmarks/micro.h` (`umbra::bench`) gives a case the micro
  defaults, with `BENCHMARK(BM_Case)->Apply(bench::Micro)`: an `iqr`
  aggregate beside the mean, median, standard deviation and coefficient of
  variation.
- Every run warms each case up for 0.5 s, repeats it 5 times and interleaves
  the repetitions in a random order; a flag on the command line overrides
  each default. Its context, the header of the console output and the
  `context` object of `--benchmark_format=json`, records umbra's version,
  commit and build type, the integrator, the CPU, NUMA nodes and frequency
  governor, the GPUs and their driver, the transparent huge page mode, and
  the file system of `build/bench/tmp/`, where the cases that write files
  write them.
  Each case also reports its allocations per iteration (`allocs_per_iter`),
  counted on every thread; `bench::AllocationCount` counts those of one
  piece of a case's work.
- A case whose buffers do not fit in half the available memory, as an 8K
  merge of dozens of films, is skipped with a message, never failed
  (`fixtures::Affordable`).
- `benchmarks/device/render_throughput.h` holds the `BM_Render` cases the
  CPU and the GPU devices share: `Device::Render` of the plane and the
  cloud, committed once, over windows, passes and vars, in samples per
  second, with a warm-up of 1 s that covers the OptiX JIT.
  `umbra_gpu_benchmarks` skips them without a usable GPU.
- `BM_PassTail` (`benchmarks/device/device_benchmark.cc`) has 2 to 64
  simulated devices of different speeds, threads that sleep for each
  batch, take a product's passes from one `PassCounter`, and reports their
  occupancy: the share of the product's wall time the devices spent on
  batches, which the tail, the devices waiting for the last batches, lowers.
  A ratio of times, it stays stable on a shared CI runner.

```sh
cmake --build build/release
build/release/bin/umbra_device_benchmarks --benchmark_format=json
```

Add a case to the file of its module's source (`cpu_device_benchmark.cc`
for `src/device/cpu/cpu_device.cc`), or a new file listed in the
directory's `CMakeLists.txt`.

`python3 -m forge bench` builds the release preset, runs the benchmark
executables and files every case of the run in
`build/bench/results/<date>-<commit>-<machine>.json`:

- `--suite quick` (the default) keeps the defaults; `--suite full` repeats
  each case 10 times and adds the larger sizes, which a case registers only
  when `bench::FullSuite()` holds; `--suite smoke` runs every quick case
  once, without warm-up, to catch a case that crashes. The suite reaches the
  cases as the environment variable `UMBRA_BENCH_SUITE`.
- `--label gpu` runs only the cases that need a GPU
  (`umbra_gpu_benchmarks`, and the macro renders on the GPUs), which are
  otherwise left out; `--tier micro` only the Google Benchmark cases;
  `--tier macro` only the macro cases, below; `--filter REGEX` only the
  cases whose name matches.
- The machine is a hash of the CPU's model, its cores, the GPUs and the
  architecture the build targets, so that the runs of two machines, or of
  x86-64 and arm64, never mix. A build type other than Release is refused,
  and a CPU frequency governor other than `performance` is warned about.
- A results file keeps, per case, its executable, the time of an iteration
  in each repetition, their median and quartiles, and the median of each
  counter, beside the run's suite, label and context.

The macro cases (`forge/bench_macro.py`) render whole scenes with
`umbra render` and read the phases' figures from its
`stats.<frame>.json` files (docs/adr/0023-phases-are-timed-and-reported.md);
they add no timer.

- The scenes are generated by `forge/bench_scenes.py`, seeded, into
  `build/bench/scenes/`: `cloud` (a million triangles of one mesh),
  `forest` (ten thousand instanced trees), `subdiv` (Catmull-Clark tori,
  diced in the sync), `animated` (8 frames of moving transforms and
  points) and `cornell_box` (`examples/cornell_box.usda` as a sublayer).
  Each has the settings `/Render/bench`, which the phases' cases render,
  `/Render/open` and `/Render/denoise`. Each is written as `.usda` and converted by OpenUSD's `usdcat`
  to `.usdc`, and made again only when the generator or its parameters
  change. `BM_SessionOpen` (`benchmarks/delegate/`) opens the same scenes
  in one process, to time their load and sync without umbra's start-up.
- Production scenes come only from the paths in `UMBRA_BENCH_SCENES`,
  separated by `:`, each a USD file or a directory of them, rendered with
  their own settings and frames. They are never fetched or committed.
- Each scene renders once, whose figures are dropped, then 3 times (quick)
  or 7 (full); smoke renders it once. It renders on the CPU devices, or on
  the GPUs with `--label gpu`, in a run directory under `build/bench/tmp/`
  deleted after it.
- A scene's cases are `macro/<scene>/<cpu|gpu>/<phase>`
  (`macro/external/<scene>/...` for a production scene): `load`, `sync`,
  `commit`, `render`, `denoise` (when a product denoises),
  `write` and `frame`, each phase's seconds summed over the frames of a
  run. Their counters are the millions of triangles a second of the sync
  and the commit, the bytes the devices hold after the last commit, the
  time blocked on IO and the major faults of the load and the writes, and
  the peak RSS.
- The denoise's cases render frames 1 to 5 of `/Render/denoise` of the
  Cornell box and the forest, 1920 x 1080 (1536 x 1536 for the box) at 1
  sample per pixel, denoised on the CPU, or on the GPU with `--label gpu`:
  `macro/<scene>/<cpu|gpu>/denoise/cold` is the first frame's denoise,
  which sets the denoiser up, and `.../denoise/warm` the mean of the later
  frames', with the millions of pixels denoised a second.
- A scene of several frames also has a `steady` case: the seconds a frame
  takes after the first, from the first frame's end to the last's
  (`end_seconds` of the report), and the devices' occupancy, the seconds
  they rendered over the devices times that wall time.
- Without a label, `animated` also renders on a cluster on this machine,
  as `macro/animated/cluster/...` (`forge/bench_cluster.py`): a
  coordinator with no render node of its own (`--devices=none`) and four
  render nodes (`umbra join`), each on a CPU device pinned to a CPU set of its
  own. It runs in a network namespace of
  its own (`forge/cluster_network.py`), with a veth pair for mDNS, which
  needs unprivileged user namespaces or CAP_SYS_ADMIN and CAP_NET_ADMIN as
  root.

`python3 -m forge bench --compare BASE NEW` compares two runs, each a results
file or a commit, whose newest results file it takes, smoke runs left out,
preferring for the base one of the new run's machine, suite and label. It
matches the cases by machine, executable and name, since the CPU's and the
GPU's executables register the same names, and prints the two medians,
their ratio (none against a median of 0), the two interquartile ranges and
a verdict: within noise when the IQR bands overlap or the medians differ by
less than 2 %, faster or slower otherwise.
`--markdown FILE` also appends the table to FILE, such as a CI job's
summary. It exits 0 whatever the verdicts, and 1 only when a run cannot be
read. `forge clean` keeps the results; `forge clean --all` removes them with
the build trees.

CI's `bench` job runs on every push to `develop` and on dispatched runs,
never on pull requests, and is required by no ruleset. It runs
the smoke suite, which catches a case that crashes, then the quick suite, and keeps `build/bench/results/` as the
`bench-results` artifact of the run for 90 days: that is the history.
`forge bench --baseline` downloads the results of the last successful
`develop` runs, newest first, until one ran on the same machine (GitHub's
runners are not all one), else takes the newest, and `forge bench --compare`
writes the table against it to the job's summary. The job fails only when a
case or the build does, never on a slower number. The cases that
need a GPU never run in CI.

The cluster's transfers are timed in one process, in memory and over TCP on
the loopback: `umbra_cluster_benchmarks` times a connection's throughput and
round trip for messages of 64 B to 1 MiB, the largest a message carries.
Its loopback cases are named and labeled `loopback`: no packet leaves the
machine, so they time the kernel's TCP path, not a network. To measure a
real link, render on two machines with umbra itself:

1. On the coordinator, `umbra render scene.usda --cluster=bench
   --devices=none`, so that every pass is the render node's and every byte
   crosses the link.
2. On the render node, `umbra join --cluster=bench`, on the same
   network.
3. Read the `stats.<frame>.json` files in the run directory:
   `render_nodes[]` gives the
   films' `received_bytes` and the render node's `film_wait_seconds`, the
   time its devices waited for a film still being sent, which a faster
   link shortens. Note both machines and the link (`ethtool <interface>`)
   beside the numbers.

#### Fuzz targets

The three parsers of bytes from the network, which any machine on the link
can reach, have libFuzzer targets in `fuzz/`: the mDNS records
decoder (`mdns_records_fuzzer`), the framing and handshake of a cluster
connection (`cluster_connection_fuzzer`), and the decoders of the messages
of a run that cross that connection, the `Read*` functions of
`include/umbra/remote/protocol.h` (`remote_protocol_fuzzer`). They are the
one exception to the rules above, granted for these parsers only: they are
added unrequested, and they call each parser through its decoding entry
point even where that is a private header of its module
(`src/cluster/handshake.h`). No other fuzz
target is added, and no other parser gets unit tests. `fuzz/fuzz.h` explains
what a target checks. A `FUZZ_TEST` of the tests is not a fuzz target: it is
a property test, run in FuzzTest's unit-test mode from a fixed seed (see
[Testing policy](#testing-policy)), never fuzzed, and these rules do not
limit it.

- They build only in the `fuzz` preset (`UMBRA_FUZZ`, with the asan
  preset's sanitizers), which builds nothing else; the other presets and
  `check` never build them.
- `python3 -m forge fuzz [TARGET] [--seconds N]` builds them and fuzzes each
  one, or the one named, for 60 seconds or N. A target starts from its seed
  corpus, `fuzz/corpus/<target>/`, and from what earlier runs kept in
  `build/fuzz/corpus/<target>/`. A crash stops the command and leaves its
  input in `build/fuzz/`, named after the target; run the target on that file
  (`build/fuzz/fuzz/<target> <file>`) to reproduce it.
- The seed corpora are written by the encoders the parsers answer: when an
  encoder changes, rewrite them with
  `cmake --build --preset fuzz-seeds` and commit them.
- ClusterFuzzLite runs them in CI (`.github/workflows/fuzz.yml`): two
  minutes in all under ASan and two under UBSan on a pull request that
  changes a parser, its targets or their build, an hour every day on
  `develop`, under ASan, which keeps the corpus the pull requests start
  from, and a weekly pruning of that corpus.
  It builds them in its own image, `.clusterfuzzlite/Dockerfile`, on
  OSS-Fuzz's builder rather than umbra's toolchain image: it runs them in
  OSS-Fuzz's runner image, whose C library is older than the toolchain
  image's. A crash fails the job; its input is an artifact of the run.
- ClusterFuzzLite's build runs `.clusterfuzzlite/build.sh`, which runs
  `python3 -m forge fuzz --oss-fuzz` in that image: it builds Imath, mdns
  and the header-only OpenQMC, which the run's messages reach through the
  films' sampler, from their submodules' sources, then the targets with the
  compiler,
  flags and fuzzing engine that ClusterFuzzLite sets, and puts each target
  in `OUT` with its seed corpus, zipped as `<target>_seed_corpus.zip`. It
  needs the variables ClusterFuzzLite sets (`CXX`, `CXXFLAGS`,
  `LIB_FUZZING_ENGINE`, `SRC`, `WORK`, `OUT`) and fails when one is not set.
  The targets are listed once, in `FUZZ_TARGETS` of `forge/commands.py`.
  The builder's Python is 3.11, so forge's command line and what it imports
  keep to Python 3.11.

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
  and `prototype/<name>`. They may be committed to and pushed, but they never
  get a pull request, are never merged, and may be deleted at any time. Their
  outcome, findings or a prototype, is posted as a comment on the issue that
  asked for it, so deleting the branch loses nothing. Only the git flow
  branches in the table above are opened as pull requests.
- Branch names are kebab-case, for example `feature/wrapping-arithmetic`.
  The pre-push hook rejects other names, and CI also rejects `research/` and
  `prototype/` as pull request branches; only Dependabot's own
  `dependabot/...` branches are exempt in CI.
- Every change reaches `main` and `develop` through a pull request, merged
  on GitHub once its required checks pass. The repository's rulesets apply
  to administrators too: nobody pushes to `main` or `develop` directly, and
  a push to a pull request's branch dismisses the reviews it had.
- The ruleset of `main` requires a pull request to be up to date with it
  before it merges; that of `develop` does not, so that a merge does not
  send every other open pull request through a rebase and its CI again.
  The squash merge keeps `develop` linear, and the CI of the push to
  `develop` checks what the merges made: when it fails, fix or revert the
  merge that broke it at once.
- Features and bugfixes are **squash-merged** into `develop`. The ruleset of
  `main` allows only merge commits, and that of `develop` both squash and
  merge commits, since a release or hotfix is merged into it too. GitHub
  cannot limit a method to a branch, so choose **Squash and merge** for every
  feature and bugfix pull request. Rebase merging is disabled.
- The squash commit takes the pull request title as its header, so the title
  must be a valid Conventional Commit; CI checks it. The commit body joins
  the messages of the branch's commits.
- Releases and hotfixes are merged into `main` and into `develop` with
  **Create a merge commit**, the `--no-ff` merges of git flow, which GitHub
  signs, and tagged `vX.Y.Z` on `main`; see
  [Versioning and releases](#versioning-and-releases).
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
- **Scope** is optional. When present it must be the name of an existing
  module (a directory directly under `src/`) or one of `deps`, `ci`,
  `devcontainer`, `lint`, `penumbra` (`apps/penumbra/`) and `release` (the
  release's images and assets).
- **Description**: English (ASCII only), imperative mood, starting in
  lowercase, no trailing period.
- **Header** at most 72 characters, followed by a blank line when there is a
  body.
- **Breaking changes** are marked with `!` after the type or scope, or with a
  `BREAKING CHANGE:` footer.
- `fixup!`, `squash!` and `amend!` commits are accepted by the commit-msg
  hook but rejected by CI; squash them locally (`git rebase --autosquash`)
  before opening or updating a pull request.
- Pull request history is linear: rebase instead of merging. Only release and
  hotfix pull requests may contain merge commits (the merge commit of `main`
  that the branch carries into `develop`), and neither the commit-msg hook
  (on a release or hotfix branch) nor CI checks those as Conventional
  Commits. CI checks only the commits of a release or hotfix pull request
  into `main` that are not on `develop`; the others passed the checks in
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
  the host's ssh-agent. The devcontainer forwards the agent and your host git
  configuration, so signing needs no key of its own in the container. It
  also mounts the host's `~/.ssh` read-only, for ssh's configuration and
  known hosts: the private key files there are readable inside the
  container (`.devcontainer/devcontainer.json`).
- The pre-push hook rejects pushes that contain unsigned commits.
- CI requires every pull request commit to be reported as verified by GitHub,
  and the release job verifies that release tags are signed. Add your signing
  key to your GitHub account as a **signing key** so your commits verify.
- Squash merges, Dependabot commits and automation commits (the devcontainer
  image pin update and the submodule bumps) are signed by GitHub.

### Developer Certificate of Origin

Every commit must be signed off under the
[Developer Certificate of Origin 1.1](DCO): by adding a
`Signed-off-by: Name <email>` trailer, you certify that you wrote the change,
or otherwise have the right to submit it under the project's license, and
that the record of your contribution, sign-off included, is public. The
sign-off is a statement, not a cryptographic signature; commits need both.

- Commit with `git commit -s`, which adds the trailer from your `user.name`
  and `user.email`. The sign-off must carry the email of the commit author.
  Commits from VS Code's Source Control view are signed off automatically
  (`git.alwaysSignOff` in `.vscode/settings.json`).
- Sign off with your real name. A sign-off cannot be made on someone else's
  behalf: when you submit work written by others, keep their sign-off and add
  yours.
- To add a forgotten sign-off, amend the last commit
  (`git commit --amend --no-edit -s`) or rebase the branch
  (`git rebase --signoff develop`), then force-push it.
- The commit-msg hook and CI reject commits without a sign-off matching the
  author. Merge commits and commits authored by bots (Dependabot and the
  automation workflows) are exempt.

### Git hooks

The hooks in `.githooks/` are Python 3 standard-library executables that
share their validators (in `checks/`) with CI, so local feedback matches CI:

- **pre-commit** checks staged files only: formatting (git-clang-format,
  pyink, isort), the shared validators, the staged `CLAUDE.md` against
  what it copies, clang-tidy in parallel and the clang-query rules on the
  affected translation units (those that include a staged file), pylint on staged Python files, and actionlint and the
  embedded Python checks on staged workflows.
- **commit-msg** validates the Conventional Commit format and the
  Developer Certificate of Origin sign-off, except on merge commits of a
  release or hotfix branch.
- **pre-push** validates branch names, rejects unsigned commits, then checks
  what the new commits change, those on no branch of the remote yet, by the
  kinds `python3 -m forge ci --changes` gives their files: the shared validators
  on every changed file, pylint on every Python file when one is `python`,
  actionlint on every workflow when one is `workflows`, and a debug build
  and every test (`python3 -m forge check`) when one is `cpp`. The build is
  skipped when the commits change only documentation, Python or workflows,
  and when the tree of every pushed commit passed it already: a build and
  test that pass on a working tree with nothing changed, staged or
  untracked record the tree of HEAD in `.git/umbra-checked-trees`, so
  pushing the same tree again builds nothing. A rebase changes the tree,
  even when it keeps the patch, so a rebased branch is built again. Each
  check skipped is printed with why.

The hooks use LLVM's own tools (git-clang-format, run-clang-tidy,
clang-query) rather than reimplementations.

The hooks check the working tree git runs them in, with that tree's
`build/debug`. A commit from a git worktree is checked against the worktree's
files, even when `core.hooksPath` names another checkout's `.githooks`.

### Claude Code settings

`.claude/settings.json`, the project settings of Claude Code, gives an agent
the pre-commit hook's feedback on each file as it edits it, and lets it run
its daily commands without asking.

After each edit by the `Write` or `Edit` tool, a hook runs
`python3 -m checks.edited_file` on the file just written:

- it formats the file in place with the formatters of
  `python3 -m forge format` (clang-format for C++, isort and pyink for
  Python), and tells the agent when that changed the file, so that it reads
  the file again. Where a formatter is not on `PATH`, as on a host outside
  the devcontainer, the agent is told once in a session and the file is left
  as it is;
- it runs the shared file validators (SPDX, `NOLINT`, `SAFETY`,
  assume-nonnull, `#pragma once`, namespaces, the limits of lines and the
  description block) on the file, and hands their messages to the agent
  unchanged. They rewrite nothing: the fix is the agent's.

A file no formatter or validator covers, a file outside the checkout, in a
submodule or ignored by git passes untouched; a file of another checkout,
such as a git worktree, is checked by that checkout's own copy of the module.
The hook builds nothing and runs no static analysis, so it answers within
about a second; `python3 -m forge lint --since` remains the way to
clang-tidy and the clang-query rules.

The allow list names the flavors an agent may run without a prompt, never a
whole program:

- `python3 -m forge` `build`, `check`, `lint`, `format`, `bench`, `coverage`,
  `fuzz`, `audit`, `help`, `completion`, and of `deps` only `--third-party`,
  `--vulnerability-ignores` and `--check-downloads`; the CI flavors of those
  commands, `bench --baseline` and `coverage --summary`, are ask rules;
- `ctest`, `cmake --build` and `cmake --preset`;
- the `gh` commands that only read: `issue view`, `issue list`, `pr view`,
  `pr list`, `pr diff`, `pr checks`, `run view` and `run list`.

Everything else still asks, among it `forge clean`, `release`, `image`, `ci`
and `deps --pin`, `gh api` and every `gh` command that writes, and every git
command. The settings hold no deny rule: a developer may widen the list in
their own `.claude/settings.local.json`, which is never committed.

### Pull requests

1. Open an issue first for anything beyond a small fix.
2. Branch from `develop` following the git flow naming rules.
3. Keep commits small, themed and signed. Major new functionality comes
   with its tests; see [Testing policy](#testing-policy).
4. Run `python3 -m forge check --all` inside the devcontainer: lint, the
   description check, every test preset and penumbra's tests.
5. Open the pull request against `develop` and fill in the template. Its title
   must be a Conventional Commit.

A pull request keeps the documents in step with the code it changes:

- When it changes the modules, the flow of a render, a boundary between
  modules or the deployment, it updates
  [docs/architecture.md](docs/architecture.md) in the same pull request. So
  does a pull request that adds an ADR changing the solution strategy.
- When it changes what a user sees (a command, an option, a message, what
  umbra renders), it updates the [README](README.md), or the README of
  the command it changes: [apps/umbra/README.md](apps/umbra/README.md)
  for how umbra is used,
  [apps/umbra/diagnostics.md](apps/umbra/diagnostics.md) for its messages,
  its stats report, its hints and its crash reports, and
  [apps/penumbra/README.md](apps/penumbra/README.md) for penumbra.
- When it changes how umbra is developed (a forge command, a hook, a CI
  job, a rule), it updates this document.
- A module's README follows its module.
- `CLAUDE.md` is the agents' page for the daily work: the daily commands,
  the rules that most often fail the build, and the ADRs that govern each
  module. It copies from this document, `.clang-tidy`, forge and
  `docs/adr/`, and owns none of it: a rule changes where it is owned, and
  the copy follows. `checks/claude_md.py`, which `python3 -m forge lint`
  and the pre-commit hook run, fails when a function limit differs from
  `.clang-tidy`, when a forge command line it cites is one forge refuses,
  when an ADR it cites does not exist or has another title, and when an
  ADR is in no entry of its index. A pull request that adds an ADR adds it
  to the index, under each module it governs.
- When it changes a reference image (`tests/references/*.exr`; see
  [Testing policy](#testing-policy)), its description names each one by its
  path and says why it changed, with the old image, the new one and their
  difference attached as PNG, since GitHub shows no EXR: rewrite the
  reference images with `python3 -m forge check --references`, and look at
  each before committing it. CI's `conventions` job fails a pull request
  that changes a reference image its description does not name; editing
  the description runs it again.

Every pull request must pass the checks the rulesets require:
conventions, image, third-party and `gate`, which passes only when lint
(which checks the formatting and the target graph too), penumbra's tests
and the build and sanitizer jobs the pull request needs passed or were
skipped (see [Daily commands](#daily-commands)). Release and hotfix pull
requests into `main` must also pass release and release-image on both
architectures.

## Releases

### Compatibility policy

Umbra is pre-1.0. **The API may break in any release before 1.0.0.** Breaking
changes bump the minor version until then; see
[Versioning and releases](#versioning-and-releases).

The protocol between a coordinator and its render nodes is internal to a build
of umbra: every machine of a cluster runs the same build, since two builds
may compute a sample pass differently
([ADR 0031](docs/adr/0031-a-cluster-runs-one-build-of-umbra.md)). It has
no version of its own: the handshake compares the two ends' builds alone
([ADR 0057](docs/adr/0057-the-protocol-has-no-version-of-its-own.md)). A
change to its messages or payloads is therefore not a breaking change,
before 1.0.0 or after, and takes nothing but a new build.

A few formats outlive a build, read by another build or by another
program; they are listed in
[docs/architecture.md](docs/architecture.md#formats-that-outlive-a-build).
The greeting's layout and the mDNS service type and TXT key do not
change without an ADR of their own. The stats file and the line of
`umbra render --dry-run` carry a `schema` field: adding a field keeps it;
renaming or removing one, or changing what it holds, bumps it, and the
change is breaking. The run directory's file names change only with
penumbra, which reads them, in the same pull request.

### Versioning and releases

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
   [CHANGELOG.md](CHANGELOG.md), right below `## [Unreleased]`, in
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
[Verify the image](README.md#verify-the-image) section shows how to verify
them.

Hotfixes follow the same steps from `main` with `hotfix/X.Y.Z`.

### Symbolizing a crash report or the thread stacks

A crash report (see
[When umbra crashes](apps/umbra/diagnostics.md#when-umbra-crashes)), and the
thread stacks of SIGUSR1 and Ctrl-\ (see
[Where umbra is working](apps/umbra/diagnostics.md#where-umbra-is-working)),
give each frame as
`(<object>+<offset>)`, the offset in the object's own addresses, followed by
the function, which umbra reads from the object's symbol table as it writes
the report (`docs/adr/0034-stack-reports-name-their-functions.md`), without
its parameters or template arguments. `llvm-symbolizer` adds the file and
line, and the whole signature, from the debug info of the very build that
wrote the report, the one whose build ID the report's `objects:` list shows
(`llvm-readelf -n <object>` prints a binary's). Save the report to a file,
and in the devcontainer, from the build tree that wrote it:

```sh
sed -n 's/^ *#[0-9]* [^ ]* (\(.*\)+\(0x[0-9a-f]*\)).*/\1 \2/p' crash.txt |
  llvm-symbolizer --pretty-print
```

Each frame comes out with its function, file and line, in the report's
order; for the thread stacks, the threads' frames one after the other, each
thread's from `#0`. Every frame but the first of a stack is the call still
running, so its line is the call's. The release image has no
`llvm-symbolizer`, and its build has a symbol table but no debug info: the
report already names its functions, and to have their whole signatures, copy
its `umbra` out of the image of the report's version and name it in place of
`/opt/umbra/bin/umbra`; its frames get no lines:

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
