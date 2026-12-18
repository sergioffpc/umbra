# umbra

This page copies what the daily work needs from the documents that own it, and owns none of it: each rule names its owner. `checks/claude_md.py` fails when a copied number, forge command or ADR drifts from its owner.

## Daily commands

Run them from the repository root, in the devcontainer, the only supported environment:

```sh
python3 -m forge build                          # debug build
python3 -m forge check                          # debug build and every test
python3 -m forge check --preset asan            # the tests under ASan + UBSan; tsan and rtsan too
python3 -m forge lint --since origin/develop    # validators, formatting and lint of what changed
python3 -m forge format                         # format the C++ and Python sources
python3 -m forge check --all                    # everything to run before a pull request
```

`python3 -m forge help` lists the commands and their flavors, and `python3 -m forge help check` the options of one. A module's tests are under `tests/<module>/`, one test file per tested source file, built as `build/debug/tests/<module>/umbra_<module>_tests`; run one test with `--gtest_filter=<Suite>.<Test>`. See **Daily commands** and **Testing policy** in `CONTRIBUTING.md`.

## Rules that most often fail the build

Each line gives the rule, the tool that enforces it, and its owner section in `CONTRIBUTING.md`.

- An unsafe buffer region (`UMBRA_UNSAFE_BUFFER_BEGIN`/`END`) and a fast-math pragma come right after a `// SAFETY:` comment that says why they are sound. `checks/safety_comment.py`; **Memory and ownership**, **Floating point**.
- Every `NOLINT` names its check and gives a reason: `// NOLINT(<check>): <reason>`. `checks/nolint.py`; **Style and lint**.
- Every header wraps its declarations in `UMBRA_ASSUME_NONNULL_BEGIN`/`END`, and marks nullable pointers with the nullable macro. `checks/assume_nonnull.py`; **Nullability**.
- A function has at most 40 lines, 30 statements, 8 branches, nesting depth 3, 5 parameters, 12 variables and cognitive complexity 15; test bodies are exempt. clang-tidy `readability-function-size` and `readability-function-cognitive-complexity`; **Style and lint**.
- A flag is an `enum class` with an explicit underlying type. `bool` is a predicate's return type (named `Is`, `Has`, `Can`, `Should`, `Contains`, `Equals`...), a local, or `std::atomic<bool>`; never a parameter or a member. clang-query `umbra-bool-parameter`, `umbra-bool-field`, `umbra-predicate-name`; **Integers, conversions and booleans**.
- Errors are returned as `std::expected<T, Error>`, and every result is used; exceptions and RTTI exist only in `src/ext/` and `delegate`. `-fno-exceptions -fno-rtti` and clang-tidy `bugprone-unused-return-value`; **Errors and language features**.
- A header's first directive is `#pragma once`, never an include guard. `checks/pragma_once.py`; **Style and lint**.
- Every source file opens with `SPDX-License-Identifier: Apache-2.0`. `checks/spdx.py`; **Licensing**.
- Comments and documents say what the code is. Code names no issue numbers. Prose has no `TODO` and no phrases about the past or the future, except in the ADRs, `CHANGELOG.md` and `ROADMAP.md`. `checks/tense.py`, alone with `python3 -m forge lint --only tense`; **Writing**.
- Every C++ file continues the SPDX comment, after a bare `//` line, with its description block. `python3 -m forge lint --only descriptions`; **Documentation**.

## ADRs by module

Before changing a module, read its `README.md` (`src/<module>/README.md`, `apps/<app>/README.md`) and the ADRs listed for it here, from `docs/adr/`. A new ADR gets an entry here in the same pull request.

- Every module, the build and the images: 0001 *oneTBB is the thread pool of the process*; 0005 *Releases are a chiseled OCI image*; 0018 *Prebuilt tools of the deps image*; 0019 *Imath is the math framework*, revised by 0063; 0063 *Points, vectors and transforms carry their space*, revised by 0067; 0067 *The rest of Imath carries its space*; 0020 *The code teaches the rendering theory it implements*, revised by 0072; 0072 *Comments and documents are plain, and say what is*; 0029 *linux/arm64 is a native target, tuned to the Apple M2*; 0032 *A bridge makes a dependency ergonomic, and is not a gateway to it*; 0059 *Invariants no type expresses are asserted*; 0060 *linux/arm64 is built for Armv8.2-A*; 0069 *Quantities carry their unit*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `core`: 0003 *No allocations on the render hot path*; 0064 *Allocation is placed by the thread and counted by the device*; 0004 *Render devices are CPU NUMA nodes and GPUs, chosen per render*; 0013 *Devices render from their own memory, fed a change set at each commit*; 0023 *Phases are timed and reported, in the log and in a report*; 0025 *A run ends with hints, each drawn from what it measured*; 0033 *Diagnostic signals are handled in-process*; 0061 *Core reports diagnostics; the app presents them*; 0074 *The progress shows the machine's IO, to find a bottleneck as it happens*.
- `device`: 0003 *No allocations on the render hot path*; 0064 *Allocation is placed by the thread and counted by the device*; 0004 *Render devices are CPU NUMA nodes and GPUs, chosen per render*; 0007 *umbra renders spectrally from ACEScg inputs*; 0008 *Materials cross into the Scene as neutral networks*; 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0013 *Devices render from their own memory, fed a change set at each commit*; 0021 *A frame is rendered in sample passes that devices take from one counter*; 0023 *Phases are timed and reported, in the log and in a report*; 0036 *Frames render one after another, and a render node syncs one ahead*; 0041 *Lights honor their linking, and prims choose the rays that see them*; 0043 *Films hold means of squares and ranked coverage*; 0044 *Adaptive sampling decides at pass boundaries*; 0045 *Colors may be spectra, and render vars choose a response*; 0046 *Light path expressions run as umbra's own tables*; 0047 *Opacity is decided in traversal by a presence program*; 0048 *Gaussian splats are captured light*; 0049 *A camera is a thin lens, a lens prescription or a panoramic projection*; 0050 *Paths carry four wavelengths, led by a hero*, revised by 0068; 0051 *Deep pixels hold a fixed number of ranked surfaces*; 0058 *Films count samples per pixel, and each var folds by its kind*; 0062 *GPU devices on both architectures*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `sampling`: 0003 *No allocations on the render hot path*; 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0013 *Devices render from their own memory, fed a change set at each commit*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `spectrum`: 0003 *No allocations on the render hot path*; 0007 *umbra renders spectrally from ACEScg inputs*; 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0013 *Devices render from their own memory, fed a change set at each commit*; 0045 *Colors may be spectra, and render vars choose a response*; 0050 *Paths carry four wavelengths, led by a hero*, revised by 0068; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*.
- `camera`: 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0049 *A camera is a thin lens, a lens prescription or a panoramic projection*; 0063 *Points, vectors and transforms carry their space*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0067 *The rest of Imath carries its space*; 0068 *Densities are typed by their measure*.
- `film`: 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0021 *A frame is rendered in sample passes that devices take from one counter*; 0043 *Films hold means of squares and ranked coverage*; 0058 *Films count samples per pixel, and each var folds by its kind*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071.
- `light`: 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0041 *Lights honor their linking, and prims choose the rays that see them*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*.
- `material`: 0008 *Materials cross into the Scene as neutral networks*; 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*.
- `integrator`: 0003 *No allocations on the render hot path*; 0011 *A wavefront path tracer with single-source stages*, revised by 0068 and 0071; 0021 *A frame is rendered in sample passes that devices take from one counter*; 0066 *Single-source rendering code lives apart from the devices*, revised by 0071; 0068 *Densities are typed by their measure*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `delegate`: 0007 *umbra renders spectrally from ACEScg inputs*; 0008 *Materials cross into the Scene as neutral networks*; 0010 *Lights are physical: no artistic light controls*; 0012 *umbra is a Hydra renderer: prims sync into each device's render data*; 0013 *Devices render from their own memory, fed a change set at each commit*; 0016 *Subdivision surfaces are diced in the sync, by their size on screen*; 0017 *ext/ is a thin layer over each dependency*; 0021 *A frame is rendered in sample passes that devices take from one counter*; 0035 *Only the render node renders: the coordinator reads the settings without Hydra and has no devices*; 0036 *Frames render one after another, and a render node syncs one ahead*; 0041 *Lights honor their linking, and prims choose the rays that see them*; 0045 *Colors may be spectra, and render vars choose a response*; 0047 *Opacity is decided in traversal by a presence program*; 0048 *Gaussian splats are captured light*; 0049 *A camera is a thin lens, a lens prescription or a panoramic projection*; 0052 *Render vars are named as Hydra names them, and hold the channels they need*.
- `render`: 0021 *A frame is rendered in sample passes that devices take from one counter*; 0023 *Phases are timed and reported, in the log and in a report*; 0025 *A run ends with hints, each drawn from what it measured*; 0035 *Only the render node renders: the coordinator reads the settings without Hydra and has no devices*; 0043 *Films hold means of squares and ranked coverage*; 0045 *Colors may be spectra, and render vars choose a response*; 0046 *Light path expressions run as umbra's own tables*; 0051 *Deep pixels hold a fixed number of ranked surfaces*; 0052 *Render vars are named as Hydra names them, and hold the channels they need*; 0058 *Films count samples per pixel, and each var folds by its kind*.
- `coordinator`: 0021 *A frame is rendered in sample passes that devices take from one counter*; 0023 *Phases are timed and reported, in the log and in a report*; 0026 *A run is suspended to a checkpoint, resumed from it, or cancelled*; 0035 *Only the render node renders: the coordinator reads the settings without Hydra and has no devices*; 0036 *Frames render one after another, and a render node syncs one ahead*; 0039 *A run directory's contents decide what a run does*; 0040 *The coordinator chooses each render node's T*; 0043 *Films hold means of squares and ranked coverage*; 0044 *Adaptive sampling decides at pass boundaries*; 0058 *Films count samples per pixel, and each var folds by its kind*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `remote`: 0022 *Devices of other machines are reached over TCP*; 0035 *Only the render node renders: the coordinator reads the settings without Hydra and has no devices*; 0036 *Frames render one after another, and a render node syncs one ahead*; 0037 *Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own*; 0040 *The coordinator chooses each render node's T*; 0057 *The protocol has no version of its own, and a few formats outlive a build*, revised by 0069 and 0070; 0058 *Films count samples per pixel, and each var folds by its kind*; 0071 *CPU and GPU devices run their own execution strategy, and share the math*.
- `cluster`: 0022 *Devices of other machines are reached over TCP*; 0024 *Workers find their coordinator by mDNS and come and go*, revised by 0070; 0031 *A cluster runs one build of umbra*; 0037 *Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own*; 0038 *Render nodes and coordinators prove a shared cluster token, and the network keeps the traffic private*; 0057 *The protocol has no version of its own, and a few formats outlive a build*, revised by 0069 and 0070.
- `discovery`: 0024 *Workers find their coordinator by mDNS and come and go*, revised by 0070; 0031 *A cluster runs one build of umbra*; 0037 *Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own*; 0038 *Render nodes and coordinators prove a shared cluster token, and the network keeps the traffic private*; 0057 *The protocol has no version of its own, and a few formats outlive a build*, revised by 0069 and 0070; 0070 *The TXT record says the build, for people who browse*.
- `resume`: 0026 *A run is suspended to a checkpoint, resumed from it, or cancelled*; 0030 *A run writes into its own directory*; 0039 *A run directory's contents decide what a run does*; 0057 *The protocol has no version of its own, and a few formats outlive a build*, revised by 0069 and 0070; 0058 *Films count samples per pixel, and each var folds by its kind*.
- `movie`: 0028 *Movies are encoded by FFmpeg with libaom, as HDR10 AV1 in MP4*; 0039 *A run directory's contents decide what a run does*.
- `ext`: 0017 *ext/ is a thin layer over each dependency*; 0028 *Movies are encoded by FFmpeg with libaom, as HDR10 AV1 in MP4*; 0073 *umbra stats shows a run's report*.
- `apps/umbra`: 0002 *Diagnostics go to stderr, one line each; debug and trace on demand*; 0004 *Render devices are CPU NUMA nodes and GPUs, chosen per render*; 0007 *umbra renders spectrally from ACEScg inputs*; 0012 *umbra is a Hydra renderer: prims sync into each device's render data*; 0026 *A run is suspended to a checkpoint, resumed from it, or cancelled*; 0033 *Diagnostic signals are handled in-process*; 0034 *Stack reports name their functions*; 0037 *Render nodes are reached over one TCP connection, local or remote, and `umbra render` forks its own*; 0039 *A run directory's contents decide what a run does*; 0053 *The scheduler limits a run's time, through SIGTERM*; 0061 *Core reports diagnostics; the app presents them*; 0073 *umbra stats shows a run's report*; 0074 *The progress shows the machine's IO, to find a bottleneck as it happens*.
- `apps/penumbra`: 0053 *The scheduler limits a run's time, through SIGTERM*; 0054 *penumbra is umbra's render farm manager*; 0055 *Hosts run umbra in containers an agent starts*; 0056 *A task's run directory decides its state*.
- Superseded: 0006 *Scenes enter through Hydra, which only syncs them into umbra's Scene*, by 0012; 0009 *Every light lights everything: no light or shadow linking*, by 0041; 0014 *A frame is rendered in tiles that devices take from one counter*, by 0021; 0015 *Tiles reach the render buffers as they finish*, by 0021; 0027 *A device that runs out of passes of a frame starts the next one*, by 0036; 0042 *A time limit suspends the run*, by 0053; 0065 *linux/arm64 is tuned to the Apple M1*, by 0060.

## Agent skills

### Issue tracker

Issues and specs live in GitHub Issues for `sergioffpc/umbra` (via the `gh` CLI). See `docs/agents/issue-tracker.md`.

When taking an issue, assign it to yourself first. After its PR is merged: close the issue, unblock the issues it was blocking, and delete its worktree plus local and remote branches. See **Issue lifecycle** in `docs/agents/issue-tracker.md`.

### Triage labels

Default five-role vocabulary: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: one `GLOSSARY.md` and `docs/adr/` at the repo root, and the architecture in `docs/architecture.md` (arc42). Read them before exploring. See `docs/agents/domain.md`.

### Architecture review

`/architecture-review` reviews umbra as a whole against its documents and writes `docs/reviews/architecture-review.md`. It is run by hand; its brief is `.claude/skills/architecture-review/SKILL.md`.

## Documents by audience

- `README.md` is for users: how to use umbra. The manuals `apps/umbra/README.md`, `apps/umbra/diagnostics.md` and `apps/penumbra/README.md` go with it.
- `CONTRIBUTING.md` is for developers: how to develop umbra. `docs/maintaining.md` covers CI, the dependencies and the releases, and `benchmarks/README.md` the benchmarks.
- `docs/architecture.md` is for how umbra works and is built.
- `docs/course/` is the course that onboards a contributor. Its `README.md` holds the rules every lesson follows.

A PR that changes modules, flows, boundaries or deployment updates `docs/architecture.md` in the same PR. See **Pull requests** in `CONTRIBUTING.md`.

## Math

umbra's code names umbra's math types: `umbra::math` holds points, vectors, normals and transforms typed by their coordinate space. 2D values, projections, boxes and rotations carry their space too. Imath is the framework underneath. Only `umbra::math` and the bridges name it, which `checks/imath.py` enforces. Never write a math function or type that Imath already has. OpenUSD's Gf stays at the Hydra boundary and is converted on read. See **Math** in `CONTRIBUTING.md`, `docs/adr/0019-imath-is-the-math-framework.md`, `docs/adr/0063-points-vectors-and-transforms-carry-their-space.md` and `docs/adr/0067-the-rest-of-imath-carries-its-space.md`.

## Documentation

The C++ code teaches the rendering theory it implements. Its reader knows modern C++, and nothing of computer graphics or of umbra's design. Every C++ file opens with a description block after the SPDX header. Every named declaration is documented without restating its name. Each shared concept has one owner file, and the others point at it. Published methods are cited. Every comment and document is plain and in the present tense. Write one idea a sentence, in 20 words or fewer, never over 30. Put the answer first, and intuition before the formula. Name the subject, in the active voice. Write no history, no plans, and no issue numbers in code. ADRs, `CHANGELOG.md` and `ROADMAP.md` may speak of the past and the future. See **Documentation** and **Writing** in `CONTRIBUTING.md`, `docs/adr/0020-code-teaches-rendering-theory.md` and `docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md`.
