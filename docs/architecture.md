# Umbra architecture

This document says how umbra works and how it is built. It follows the
sections of [arc42](https://arc42.org/) that umbra has content of its own
for: 1 to 8. [docs/adr/](adr/) records the decisions behind it, and its
terms are those of [GLOSSARY.md](../GLOSSARY.md). Each module's README
holds the module's detail. The C++ file that owns a piece of rendering
theory teaches it ([0020](adr/0020-code-teaches-rendering-theory.md)).

## Contents

- [1. Introduction and goals](#1-introduction-and-goals)
  - [Quality goals](#quality-goals)
- [2. Constraints](#2-constraints)
- [3. Context and scope](#3-context-and-scope)
- [4. Solution strategy](#4-solution-strategy)
- [5. Building block view](#5-building-block-view)
  - [Level 1: the executable and its modules](#level-1-the-executable-and-its-modules)
  - [Level 2: inside the render delegate](#level-2-inside-the-render-delegate)
  - [Level 2: inside a device](#level-2-inside-a-device)
  - [Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)
- [6. Runtime view](#6-runtime-view)
  - [A render](#a-render)
  - [Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints)
  - [Resuming a run](#resuming-a-run)
  - [A commit](#a-commit)
  - [Sample passes from one counter](#sample-passes-from-one-counter)
  - [A distributed render](#a-distributed-render)
  - [Encoding a movie](#encoding-a-movie)
  - [Finding the coordinator node](#finding-the-coordinator-node)
  - [The farm's engine](#the-farms-engine)
  - [A host's agent](#a-hosts-agent)
- [7. Deployment view](#7-deployment-view)
- [8. Crosscutting concepts](#8-crosscutting-concepts)
  - [Host copies, change sets and device memory](#host-copies-change-sets-and-device-memory)
  - [The hot path](#the-hot-path)
  - [Errors and diagnostics](#errors-and-diagnostics)
  - [Bridges to third-party libraries](#bridges-to-third-party-libraries)
  - [Color](#color)
  - [Materials](#materials)
  - [Math](#math)
  - [Single-source code](#single-source-code)
  - [Determinism](#determinism)
  - [Threads](#threads)
  - [Safety](#safety)
  - [Formats that outlive a build](#formats-that-outlive-a-build)
  - [Builds and CI](#builds-and-ci)
  - [Code that teaches](#code-that-teaches)


## 1. Introduction and goals

umbra is a command-line path tracer for USD scenes. It opens a USD stage
and reads it through Hydra. It renders the render products that the
stage's `UsdRender` settings describe. Every CPU NUMA node of the machine
renders them at once. umbra writes each product as an OpenEXR file, and
may denoise its color. It can show the frames in tev as they render. It
renders the light that bounces from surface to surface, on the CPU devices
alone (see the README's [Status](../README.md#status)).

### Quality goals

| Priority | Goal | What it means |
| --- | --- | --- |
| 1 | Physical realism | Lights are physical. umbra ignores controls with no physical meaning, with a warning ([0010](adr/0010-lights-are-physical.md)). Lights honor their light and shadow linking ([0041](adr/0041-lights-link-and-prims-choose-their-rays.md)). Linking is decided and not built: every light lights everything, and umbra ignores linking with a warning. umbra converts every color to one reference color space, ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)). |
| 2 | Throughput on all the hardware | Every CPU NUMA node and GPU renders the same frame at once. Each renders from its own memory, so no device waits on another's memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)). |
| 3 | A predictable hot path | Rendering never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)). |
| 4 | Safety | C++ gets as many safety guarantees as it allows: memory, lifetime, thread, nullability and conversion safety. The compiler, the analyzers and CI enforce them. |
| 5 | Teachability | The code teaches the rendering theory it implements, in plain, present-tense prose that explains each concept with a picture before its formula ([0020](adr/0020-code-teaches-rendering-theory.md), [0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md), [0083](adr/0083-prose-teaches-with-pictures-first.md)). Its reader knows C++ and school mathematics, and nothing of graphics. |

## 2. Constraints

| Constraint | Why |
| --- | --- |
| Linux on x86-64, at `x86-64-v3` (AVX2, FMA, BMI2) | The platform built, tested and released. |
| Linux on arm64, at Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`, the Neoverse N1's features, generic tuning) | umbra and its dependency layers build natively there. That serves Podman on Apple silicon and arm64 servers ([0029](adr/0029-linux-arm64-is-a-native-target.md), [0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). |
| An NVIDIA GPU of compute capability `sm_120` or newer, with a driver of R590 or newer, is optional, on x86-64 and arm64 | The GPU device runs on CUDA and OptiX 9.1, built for both architectures ([0062](adr/0062-gpu-devices-on-both-architectures.md)). Apple silicon has no GPU device. macOS has no NVIDIA driver, and Podman's virtual machine passes no GPU through. |
| Scenes enter only through Hydra | umbra has no scene format of its own ([0012](adr/0012-umbra-is-a-hydra-renderer.md)). |
| An LLVM-only toolchain: clang, libc++, compiler-rt, libunwind, lld | No binary depends on a GCC runtime. nvcc compiles device code only, with clang as its host compiler. |
| C++23, without exceptions or RTTI outside the bridges and the render delegate | Errors are values (`std::expected`). The bridges wrap the libraries that need exceptions ([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)). |
| Third-party code from pinned release tags, under permissive licenses, but FFmpeg's LGPL | Dependencies are submodules built from source. The NVIDIA stack is a pinned prebuilt download. FFmpeg is the one copyleft exception, under LGPL-2.1-or-later. It is built without its GPL and nonfree parts. umbra links it as shared libraries, which a user may replace. Its source ships in the release ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). |
| A release is one container image | It ships umbra with the libraries umbra is tested with ([0005](adr/0005-releases-are-a-chiseled-image.md)). |

## 3. Context and scope

```text
                     command line, UMBRA_LOG
         user  ─────────────────────────────────►  ┌──────────────┐
               ◄─────────────────────────────────  │              │
                  stderr: devices, progress,       │              │
                  warnings, errors                 │              │
                                                   │    umbra     │
  USD stage (.usda, .usdc, .usdz,  ──────────────► │              │ ──► OpenEXR files,
  with its layers, .abc files,      read through   │              │     one per render
  textures, IES profiles,           Hydra          │              │     product and frame
  .oso shaders)                                    │              │
                                                   │              │ ──► MP4 movies, one
                                                   │              │     per product (encode)
  $OCIO config (optional)  ──────────────────────► │              │ ──► tev (optional):
                                                   │              │     images over TCP
  other machines of its    ◄──── mDNS, TCP ──────► │              │
  cluster (--cluster)                              └──────┬───────┘
                                                          │
                                         renders on       │
                          ┌───────────────────────────────┼─────────────┐
                          ▼                               ▼             ▼
                   CPU NUMA node 0   …  CPU NUMA node N   GPU 0   …   GPU M
                   (cpu0)               (cpuN)            (gpu0)      (gpuM)
                                                          through the NVIDIA
                                                          driver's CUDA and OptiX
```

| Neighbor | What crosses |
| --- | --- |
| User | In: the command and its options. Out, on stderr: the devices a render runs on, its progress, warnings and errors ([0002](adr/0002-cli-diagnostics-on-stderr.md)). Out: the exit status. |
| USD stage | The prims Hydra syncs: meshes, lights, cameras, materials, instancers, render settings, products and vars. Its layers are USD files or Alembic archives (`.abc`, Ogawa only). OpenUSD's usdAbc file format plugin reads an Alembic archive as prims. umbra builds that plugin against the Alembic submodule. |
| OpenColorIO config | The color spaces that colors convert from. Without `$OCIO`, umbra uses OpenColorIO's built-in `ocio://cg-config-latest`. |
| OpenEXR files | One file for each render product of each frame, with one layer per render var. Each file records its frame and the stage's frame rate (`frame`, `framesPerSecond`). `umbra encode` reads them back. |
| MP4 movies | One movie for each product, made by `umbra encode`. It joins the frames of the runs of one scene and settings. It is HDR10 AV1. Its rate comes from the frames' `framesPerSecond` and spacing ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). |
| tev | Each product's whole image, over tev's TCP protocol. umbra sends it again each time a partial film folds into it. |
| Other machines of a cluster | With `--cluster`, multicast DNS on the local network carries the search ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)). The coordinator node sends probes for its cluster's name, its announcement, answers and its goodbye. A render node sends queries for the coordinator node. Each render node has one TCP connection to the coordinator node ([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)). It carries the proofs of the cluster token, but never the token ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)). It carries the run, and the render node's join with the identity of the stage it opened. It carries the frames and the blocks of sample passes. Partial films come back over it in chunks, then the render node's figures and its leave. Heartbeats go both ways. No scene crosses it. |
| CPUs and GPUs | The devices: one per NUMA node, one per usable GPU. |

Out of scope: an interactive viewport, a scene format or editor of umbra's
own, and other operating systems or GPU vendors.

## 4. Solution strategy

| Decision | How umbra realizes it |
| --- | --- |
| umbra is a Hydra renderer ([0012](adr/0012-umbra-is-a-hydra-renderer.md)) | Its render delegate syncs the stage's prims into host copies. umbra has no scene of its own. |
| Devices are CPU NUMA nodes and GPUs, each rendering from its own memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)) | At each commit the render delegate hands every device a change set. Each device builds its own render data from it, in its own memory. |
| The hot path never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)) | Allocation happens at the commit. Render functions are `[[clang::nonblocking]]`. Clang and RealtimeSanitizer check them. |
| A frame renders in sample passes taken from one counter ([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)), and frames one after another ([0036](adr/0036-frames-render-one-after-another.md)) | Devices of any speed share the work of a product without a scheduler. A display shows the whole image as its samples accumulate. |
| Films count samples per pixel, and each var folds by its kind ([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)) | Every film, partial film and checkpoint starts with a count plane. The count plane holds each pixel's samples, the weight of every fold and merge of the pixel. Each var of `render`'s layout says how it folds: as running means or as ranked entries. Every fold dispatches on that kind. A partial film's chunks end on a pixel, so no fold splits a pixel's floats. |
| The path tracer is a wavefront of single-source stages ([0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)) | Every device runs the path tracer. At each vertex of a path, it chooses a light by its power and draws a direction from the BSDF. MIS weighs the two. Russian roulette ends the path. Path queues in the device's memory join the wavefront stages. What each wavefront stage computes for a path is written once, for clang and nvcc. Only intersection (Embree, OptiX) and OSL shading differ per device backend. A ray that leaves the scene sees the dome lights and the distant lights. OSL shading is decided and not built. |
| CPU and GPU devices run their own execution strategy, and share the math ([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)) | A CPU device cuts each batch into tiles. One thread renders a tile. The thread carries the tile's paths through the wavefront stages in a buffer that stays in its caches. A batch lasts about 100 ms on every device. Its number of passes follows the time per sample the device measures, kept for the whole run. Near a product's end, a device's share of the passes follows its rate. A slower device takes no more passes than it finishes before the others finish the rest, which may be none ([0078](adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md)). A GPU device runs a wavefront over paths of a fixed capacity, 2²⁰, allocated at its first render. Each stage is an OptiX launch on its stream, and the host waits once per batch, asleep. Each wave folds its samples into the film, one thread per pixel. `BM_Render` measures the CPU alone, the GPU alone and both, in samples and rays per second, and the `device-share` hint says when a device does not pay for itself. A GPU device that fails as it renders sits the rest of the run out, and its lost passes go back. |
| Densities are typed by their measure ([0068](adr/0068-densities-are-typed-by-their-measure.md)) | A density is per unit solid angle, area or wavelength. It carries its measure and its space in `density`'s types. So MIS compares only densities of one measure, and a delta is no density. The light sampling and the BSDF's sampling return densities. The light's density includes the probability of the chosen light. MIS weighs the two at each vertex. Densities never multiply along a path. Their ratios to the hero's density, which have no unit, do. |
| Quantities carry their unit ([0069](adr/0069-quantities-carry-their-unit.md)) | A value with a unit or an identity is a type: `quantity::Quantity`, `Index`, `Count`, `Fraction`, or an `enum class` identity. Its `std::formatter` writes it with its unit. A raw number stands only as a local, at a dependency's or a format's boundary, or where it has no dimension. The modules use the types for angles and lengths. Render data and the devices hold `Radians` and `Meters`. The render delegate converts degrees and the stage's units as it reads them. A ray's `t` is a `math::RayParameter`. Light is typed too. An emission holds `Nits`, `Stops` and `Kelvins`, an IES profile holds `Candelas`, and a display's luminance is in `Nits`. `ToLinearScale` alone turns stops into a factor. A color outside a bridge is a `colorimetry::Color`. The bridges of Embree and OptiX take and return typed values. A run's frames, products, passes and samples, and a render node's devices, are `Index`es and `Count`s of their tags. So are a prim kind's ids, a mesh's points and faces, a primvar's components, a material's nodes and a prim's instances. The stage's scale is a `MetersPerUnit`, which the render delegate alone applies. Dicing measures a length on screen in `Pixels`. A render node, a NUMA node and a CUDA ordinal are identities, of `identity`. The clang-query rule `umbra-unit-identity` fails on a raw integer named for one, in the modules that hold them. A machine's address, port and name are types of `identity` too. A cluster's name, a build and an exact ratio are types. So are the AV1 encoder's quality and speed. Time is typed too. A duration of the host is a `std::chrono` duration, and crosses the wire as nanoseconds. A ray's time is a `ShutterFraction`, a shutter's a `FrameOffset`, and a USD time code a `TimeCode`. The clang-query rules `umbra-unit-*` warn of a raw number named for a unit or a role. `umbra-raw-arithmetic` fails on every raw member or parameter of a public header but those its query file lists, each with its reason. |
| Subdivision surfaces are diced in the sync ([0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)) | Devices only ever receive triangles. |
| Materials cross as neutral networks ([0008](adr/0008-materials-cross-as-neutral-networks.md)) | A material reaches the devices as nodes, parameters and connections, with no type of OpenUSD, MaterialX or OSL. |
| Colors are converted to ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)) | OpenColorIO converts every color as the scene syncs. It converts from the color space the color was authored in. |
| Lights are physical ([0010](adr/0010-lights-are-physical.md)), and honor their linking ([0041](adr/0041-lights-link-and-prims-choose-their-rays.md)) | umbra ignores artistic controls, with a warning. Linking is decided and not built. umbra ignores it, with a warning. |
| oneTBB is the one thread pool ([0001](adr/0001-onetbb-thread-pool.md)) | The CPU devices, the libraries that thread (OpenImageIO, Open Image Denoise) and umbra share it. |
| A bridge makes a dependency ergonomic, and is not a gateway to it ([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md), [0032](adr/0032-a-bridge-is-not-a-gateway.md)) | Any module may call a dependency directly. It goes through the dependency's bridge where the bridge offers what it needs. |
| Imath is the math framework ([0019](adr/0019-imath-is-the-math-framework.md)), under umbra's math types, which carry their space ([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md), [0067](adr/0067-the-rest-of-imath-carries-its-space.md)) | One set of point, vector and transform types serves from the render delegate to the GPU kernels. Each type carries its coordinate space and forwards to Imath's. Gf stays at the Hydra boundary. |
| Diagnostic signals are handled in-process ([0033](adr/0033-diagnostic-signals-are-handled-in-process.md), [0034](adr/0034-stack-reports-name-their-functions.md)) | SIGUSR1 writes every thread's stack, and umbra carries on. SIGQUIT writes the stacks, and umbra dies. Every blocking call retries on `EINTR`. The handler names every frame of a stack with its function. |
| Releases are a chiseled image ([0005](adr/0005-releases-are-a-chiseled-image.md)) | No shell and no package manager. The image holds only what umbra loads. |
| Only the render node renders ([0035](adr/0035-only-the-render-node-renders.md)), reached over one TCP connection ([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)) | A render's coordinator node reads the render settings without Hydra. It hands out passes and folds films, with no scene and no devices. The render nodes are the one `umbra render` forks and those of its cluster. Each render node opens the stage itself, and syncs and commits it on its own devices. It renders the passes it is handed. |
| A cluster runs one build of umbra ([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)), and the protocol has no version of its own ([0057](adr/0057-the-protocol-has-no-version-of-its-own.md)) | Two builds may compute a sample pass differently. So every machine of a cluster runs the same build, and the handshake compares builds alone. A change to the protocol takes nothing but a new build. The few formats that another build or program reads are listed and kept still ([Formats that outlive a build](#formats-that-outlive-a-build)). |
| The coordinator node chooses each render node's T ([0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)) | Each render node sends its partial films every T. T is the shortest interval that keeps the films of every render node within a tenth of the coordinator node's time. It runs from 1 s to 60 s, and every block carries it (**The film interval, T**, in [Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). |
| Render nodes and coordinator nodes prove a shared cluster token ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)) | With a token, each end of a connection proves that it holds the token, by challenge and response. It does so through libsodium's HMAC-SHA-256, before any run crosses. The token never crosses the network. Confidentiality stays the network's. |
| Render nodes find their coordinator node by mDNS ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md), revised by [0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md) and [0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)) | The coordinator node probes that its cluster's name is free. Then it announces the cluster as a DNS-SD service. A render node browses for it. umbra speaks mDNS itself, with no daemon. |
| A run directory's contents decide what a run does ([0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)) | `umbra render` has no option for its run directory beyond `--root`. From a missing or empty run directory, it renders from the start. From one that holds a checkpoint, it resumes. It refuses one that holds other files, and says to remove the directory. umbra always writes the checkpoint, every 15 minutes, and each frame's stats report. |
| Movies are encoded by FFmpeg with libaom ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md), [0030](adr/0030-a-run-writes-into-its-own-directory.md)) | `umbra encode` reads and joins the frames of every completed run directory of a scene and settings. It finds them through the stage's render settings. It encodes each product's frames into one HDR10 AV1 MP4, in two passes. The frames go through OpenColorIO's ACES 2.0 HDR view. |
| `umbra stats` shows a run's report ([0073](adr/0073-umbra-stats-shows-a-runs-report.md), [0080](adr/0080-umbra-stats-draws-a-runs-frames.md), [0081](adr/0081-umbra-stats-takes-the-scene.md)) | The render's end stays short, and names the command for its scene. `umbra stats` takes the scene as `umbra encode` does, joins the stats files of every run of its settings, and lays out their figures one per line. Several frames show how their times spread, with a sparkline of each, and the runs not completed. `--compare`, `--compare-render-settings` and `--compare-root` compare them with a base's, frame by frame. `bridge::json` parses them. |

## 5. Building block view

### Level 1: the executable and its modules

```text
the USD stage, through Hydra                 the stage's render settings
    │                                                        │
    ▼                                                        ▼
┌──────────────────────────────────────────┐        ┌──────────────────┐
│ render node                              │        │ coordinator node │
│ `umbra render` forks one, and            │        │ `umbra render`   │
│ `umbra join` is one                      │        │                  │
│ ┌──────────────────────────────────────┐ │        │ ┌──────────────┐ │
│ │ network                              │ │  TCP   │ │ network      │ │
│ │ protocol  service  transport         │ │◄──────►│ │ protocol     │ │
│ │ discovery                            │ │        │ │ transport    │ │
│ └──────────────────────────────────────┘ │        │ │ discovery    │ │
│ ┌──────────────────────────────────────┐ │        │ └──────────────┘ │
│ │ render                               │ │        │ ┌──────────────┐ │
│ │ ┌─────────────┐ ┌──────────────────┐ │ │        │ │ coordinator  │ │
│ │ │ frontend    │ │ backend          │ │ │        │ │ run          │ │
│ │ │ delegate    │ │ sampler  density │ │ │        │ │ checkpoint   │ │
│ │ │ subdivision │ │ spectrum light   │ │ │        │ │ directory    │ │
│ │ │ ies  scene  │ │ material camera  │ │ │        │ │ image        │ │
│ │ │ commit      │ │ pixel            │ │ │        │ └──────────────┘ │
│ │ │ session     │ │ integrator       │ │ │        └──────────────────┘
│ │ └─────────────┘ └──────────────────┘ │ │                 │
│ └──────────────────────────────────────┘ │                 ▼
│ ┌──────────────────────────────────────┐ │  the run directory: OpenEXR
│ │ device                               │ │  files, checkpoints and the
│ │ validation  memory  pipeline         │ │  report; images to tev
│ │ ┌────────────────┐ ┌───────────────┐ │ │
│ │ │ cpu            │ │ gpu           │ │ │
│ │ │ Embree, oneTBB │ │ CUDA, OptiX   │ │ │
│ │ └────────────────┘ └───────────────┘ │ │
│ └──────────────────────────────────────┘ │
└──────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ contract  what umbra's parts agree on                                │
│    product  film  pass  metric  provenance  prim                     │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ base  under every module                                             │
│    core  quantity  identity  diagnostic  machine  thread  math       │
│    colorimetry  bridge                                               │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ movie  for `umbra encode`: a product's frames into an MP4 movie      │
└──────────────────────────────────────────────────────────────────────┘
```

A directory of `src/` is a group of modules, and `movie` is a module of its
own. A module's directory, namespace and CMake target are one name:
`src/render/backend/sampler`, `umbra::render::backend::sampler` and
`umbra_render_backend_sampler`. `include/umbra/`, `tests/` and `benchmarks/`
mirror the tree ([0075](adr/0075-modules-are-grouped-by-component.md)).

A render node runs `network`, `render` and `device`. The coordinator node
runs `network` and `coordinator`. Both run `contract` and `base`.
`apps/umbra` is both: `umbra render` forks its render node and is the
coordinator node of its run, and `umbra join` is a render node.

`contract` holds two kinds of agreement. The two processes agree on
`product`, `film`, `pass`, `metric` and `provenance`. Inside a render node,
the render frontend, the render backend and the devices agree on `prim`:
the render data and the change sets.

Backend names two things. The render backend is the group `render/backend`:
the single-source rendering code. A device backend is the code of one kind
of device, the module `cpu` or `gpu`.

The groups are layers. A group includes only the groups under it:

```text
render/frontend
device               coordinator
render/backend       network
contract
base
```

`render/frontend` stands on `device`, and `device` on `render/backend`.
`coordinator` stands on `network`. All stand on `contract` and `base`.
`network` and `coordinator` include nothing of `render` or `device`. `movie`
stands on `base` alone.

Each module is a static CMake library. It sees its own headers and those
of the modules it depends on. The graph between the modules is acyclic. A
module links its dependencies publicly, since its public headers include
theirs. So it also sees the headers of their dependencies: `delegate` sees
`bridge::json`'s through `metric`. What a module may include is its own
headers and those of the modules it depends on directly. The GPU module,
`libumbra-gpu.so`, is loaded at run time. It links `bridge::cuda` and
`bridge::optix`, and no other module. It sees the headers of the modules in
its `HEADERS`, and compiles sources of some of them. Each of those modules
is an edge of the graph, as a link is.
`forge lint --only modules` (`forge/modules.py`) checks the graph against
these rules:

- A module reaches its own group and the groups under it, and no other
  ([0075](adr/0075-modules-are-grouped-by-component.md)).
- Hydra lies in the render frontend alone. `delegate` links it, and so do
  `commit` and `session`, which stand on `delegate`. `ies`, `scene` and
  `subdivision` reach none.
- OpenUSD lies under the render frontend, `bridge::usd` and `run`
  ([0019](adr/0019-imath-is-the-math-framework.md)). `run` reads the stage's
  render settings through that bridge, and reaches no Hydra
  ([0035](adr/0035-only-the-render-node-renders.md)). `contract`, `network`,
  `device`, the render backend, `movie`, and the other modules of `base` and
  `coordinator` reach neither OpenUSD's libraries nor that bridge.
- The render backend reaches no bridge. Both clang and nvcc compile its code
  ([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)).
- What a device's code reads of `contract` reaches no bridge: `film`,
  `pass`, `prim` and `product`. Neither do `validation` and `memory`.
  `metric` reaches `bridge::json`, which writes the report's figures. So
  `pipeline`, `cpu` and `gpu`, which return a commit's figures, reach it
  through `metric`.
- No bridge reaches Hydra.
- A module of `base` other than a bridge reaches no bridge. `math` is
  header-only, an interface library that compiles nothing of its own. It
  depends on Imath, `core` and `quantity` alone
  ([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)).
- A bridge depends on modules of `base` alone. `bridge::embree` depends on
  `math`, whose typed values it converts.
- The render frontend and `network` do not depend on each other.
  `apps/umbra` wires them. Its `node_stage.h` makes a session of the render
  delegate the `NodeStage` that `service` renders through.

The lint fails on an edge that breaks any of these rules, and on a cycle.
It fails on an include, in a module's files, of a module that is neither
its own nor one it depends on directly. A module reached only through
another fails too: the build loses its headers when the other drops it.
It also fails on a rule that names no target of the graph: such a rule
holds of nothing.

| Block | Responsibility | Detail |
| --- | --- | --- |
| `apps/umbra` | Parses the command line, and runs each command. `umbra render` forks the render node of its machine, and is the coordinator node of its run. It reads the scene's render settings, and has `directory` find and classify the run directory. With `--cluster`, it announces its cluster. It has `run` run the render. It shows each product in tev (`tev.h`), and writes each frame's stats report (`stats_report.h`). It turns the stop signals into the run's suspend or cancel. It turns how the run ended into its exit status ([A render](#a-render), [Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints)). `umbra join` is a render node of a cluster. It searches for its cluster's coordinator node, and renders that coordinator node's run on its own devices through `service`'s render node. Its stage is a session of the render delegate, seen as the render node's `NodeStage` (`node_stage.h`). The app holds that view, so that neither module depends on the other ([A distributed render](#a-distributed-render)). `umbra encode` has `directory` find the completed run directories of a scene and settings. It gathers each product's frames from them. It has `movie` encode them beside the run directories ([Encoding a movie](#encoding-a-movie)). `umbra stats` reads the scene's render settings as `umbra encode` does, and has `directory` list every run directory of them, the runs not completed and the default time's included. It joins their stats files, refuses a frame two runs hold, and lays out their figures one per line, or joins them into one JSON object (`stats_files.h`, `stats_view.h`). Several frames show the spread of their times, and their sparkline (`stats_spread.h`). With a base, of `--compare`, `--compare-render-settings` or `--compare-root`, it compares them with the base's runs, joined alike (`stats_compare.h`). Both share how a file's fields are read and formatted (`stats_fields.h`), and how a run's IO is summed (`stats_io.h`). A render ends with a line that names `umbra stats` on its scene, with the `--render-settings` and `--root` it was given. `main.cc` sets up the process before any command runs. It configures the main thread as every thread is configured, and has oneTBB's pool threads named. `umbra render` names them in each of its processes, after its fork. `main.cc` installs the diagnostic signals. The fatal signals write the crash report (`crash_report.h`). SIGUSR1 and SIGQUIT write the thread stacks (`thread_stacks.h`). Both share how a stack is walked and written (`stack_trace.h`). Then `main.cc` parses the command line (`command_line.h`) and hands it to the command. Each command has its own file in `apps/umbra/commands/`, with its options, its help and its run. One set of tables (`program.h`) writes the help and the bash completion (`bash_completion.h`) that `umbra completion bash` prints. The app presents the diagnostics that the libraries report through `diagnostic` ([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)). Its sinks format the log's lines, and write them on stderr or in the files `UMBRA_LOG` names (`log_output.h`). They draw each phase's progress line, in place on a terminal and every 10% elsewhere (`progress_output.h`). A notice, such as a cancel's countdown, ends the progress line. On a terminal, lines under the progress line show the CPU and memory of umbra's cgroup, the machine's GPU devices by the figures their render node's heartbeat carries, and the machine's IO: its disk and its network, the mounts' and the connections' traffic summed, by rate and share of time blocked, over the last second ([0074](adr/0074-the-progress-shows-the-machines-io.md)). A resource's share blocked is the largest of the cgroup's pressure, the process's own sampled waits, and those of each render node of the machine, which its heartbeats carry (`node_shares.h`, [0077](adr/0077-a-hello-names-the-render-nodes-host.md)). So `umbra render` shows the waits of the render node it forks. The phase's timer thread samples the machine through `machine` and the process's connections through `transport`, and computes the line (`machine_lines.h`). Under a render phase, a line for each render device shows its share of time waiting for passes, its memory and its slowdown, at most 8 lines, from the board in `machine` ([0074](adr/0074-the-progress-shows-the-machines-io.md)). A figure of waiting that holds the render back is drawn in reverse video, with hysteresis from one redraw to the next (`figure_marks.h`). One writer keeps the log lines above the progress line and the lines below it (`stderr_output.h`). `main.cc` installs the sinks first thing, then again from `-q` and `UMBRA_LOG`. The app's tests run the executable end to end (`tests/end_to_end/`). They compare its images of small scenes with reference images the repository keeps (`tests/references/`). They check the presentation against its sinks, and `umbra stats` against stats files they write (`tests/umbra/`). They check the CPU check on the features of CPUs other than the host's (`tests/cpu_check/`). | `apps/umbra/main.cc`, `apps/umbra/commands/` |
| `apps/penumbra` | penumbra, umbra's render farm manager ([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)). It is a Python project beside `apps/umbra`, released and versioned with umbra. It builds none of umbra's C++, and CMake does not configure it. Its package, `penumbra`, is the `penumbra` command. `penumbra/cli.py` parses its commands as subcommands. `requirements.txt` pins its dependencies by hash. Its tests are its own (`apps/penumbra/tests/`). `penumbra engine` (`penumbra/engine/`) is the process that holds the queue, the hosts and the history of every invocation ([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). Its state is in an SQL database, through SQLAlchemy Core (`schema.py`). The database is SQLite by default, or any database SQLAlchemy reaches by URL. Alembic migrates its schema at start-up (`database.py`, `migrations/`). `farm.py` holds what the engine does with that state, with no HTTP ([The farm's engine](#the-farms-engine)). It holds the queue, first in, first out by job then by frame, and one task per host. It holds what each exit status does to a task, and losses, quarantine, stops and retention. `output.py` keeps each invocation's output in its own file, never in the database. `api.py` serves the farm as JSON over HTTP with FastAPI. Every call needs the farm token (`penumbra/token.py`). The API has a public part, for the command line and any client. It has an agents' part, internal to a release. Its Pydantic models (`penumbra/models.py`) are the contract between the engine and its callers. The configuration is a TOML file (`penumbra/config.py`). It refuses a loss L not longer than the fencing F, a heartbeat period H and the grace period together. The public part of the API is the engine's interface to its clients ([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)). It serves the farm's image and mounts, and jobs, submitted resolved and never checked again. It serves their tasks, invocations and output, the output streamed as it comes. It serves stops and hosts. Each refusal is one JSON shape, with a message a person can read. The engine serves an OpenAPI description (`/openapi.json`, and its page `/docs`). It lists the public calls and leaves out the agents'. `penumbra/client.py` is a client of the public part alone, and the command line uses it. So a pipeline's scripts can do through the API whatever the command line does. `penumbra agent` (`penumbra/agent/`) runs on every host. `agent.py` steps through what the agent does every heartbeat period ([A host's agent](#a-hosts-agent)). `podman.py` runs each invocation as a container of umbra's release image, through podman's REST API on the host's socket ([0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md)). `engine.py` makes the agents' calls of the engine's API. The user commands are `render`, `status`, `log`, `stop` and `host` (`penumbra/commands/`). They are clients of the public API through `penumbra/client.py`. Only the command line checks a job before it submits it. `render` refuses a scene or root outside the farm's mounts. It resolves the job's image to its digest with the submitting machine's podman, and runs `umbra render --dry-run` in it. It splits the job's time codes into tasks, named as umbra names their run directories. It reads each run directory ([0056](adr/0056-a-tasks-run-directory-decides-its-state.md), `commands/run_directory.py`). It queues the tasks that did not complete. `penumbra completion bash` prints the commands' bash completion, written from the parser. | `apps/penumbra/penumbra/` |
| `network/protocol` | The messages a render node exchanges with its coordinator node (`protocol.h`), and their encoding. It holds a render node's figures of a frame (`render_node_figures.h`), and how each end knows the other is there, by heartbeats and silence (`liveness.h`). Each heartbeat carries the live figures of the render node's devices, and the time its wait sampler caught on the disk and on the network mounts. It includes nothing of `render` or `device`, so the coordinator node links it too. | [src/network/protocol/README.md](../src/network/protocol/README.md) |
| `network/service` | The render node of [0035](adr/0035-only-the-render-node-renders.md). `ServeRun` is its service of a coordinator node. It opens the stage itself, through a `NodeStage` that its caller opens with the render delegate. Its heartbeat starts with the run, while the stage opens. It joins with the stage's identity (`kReady`). It renders each frame announced, from the blocks of passes it asks for, through one `BlockFeed` per product frame. It sends a partial film of each product frame every T, and its figures of each frame. It sends back the passes a failed GPU lost (`kPassesLost`). It leaves cleanly when it is asked to stop or a device fails and halts its render ([Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). It puts the live figures of its devices on the process's board, for the render node's own progress. | [src/network/service/README.md](../src/network/service/README.md) |
| `network/transport` | The transport between a coordinator node and its render nodes, over TCP. It holds each render node's one connection, and frames their messages by length and kind. Its handshake refuses a peer of another build of umbra, and names both builds. Then each end proves that it holds the cluster token, through `bridge::sodium` ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)). The tests also run the transport in memory, with no network. They use a test double that lives with them (`tests/network/transport/in_memory_transport.h`, the library `umbra_network_transport_test_support`). No production target links it. A coordinator node listens for its render nodes through its `TcpListener`. It listens on the loopback too, whatever other address it is given, and announces its port. `run` accepts their connections and runs the render over them. A machine's address and port are the module's `Endpoint`. | [src/network/transport/README.md](../src/network/transport/README.md) |
| `network/discovery` | How a coordinator node and its render nodes find each other by mDNS. It holds umbra's DNS-SD service type, `_umbra._tcp.local.`, which it hands `bridge::mdns`. It holds a cluster's name, `ClusterName`, which only its check makes. The coordinator node's side probes, announces, answers and says goodbye. The render node's side queries, and keeps one coordinator node. It backs off between its tries. It ignores a coordinator node that refused it at the handshake. Each side is a state machine with no network or clock of its own. A driver runs it over the sockets of `bridge::mdns`. | [src/network/discovery/README.md](../src/network/discovery/README.md) |
| `render/frontend/delegate` | umbra's Hydra render delegate, a render node's renderer. Its prims sync the stage into host copies, one frame ahead of the devices. It holds Hydra's objects: the prims, the render settings and the render pass that renders each product. It reads an IES profile's file through OpenUSD, and fills the host copy from what `ies` parses. It merges, denoises and writes nothing. | [src/render/frontend/delegate/README.md](../src/render/frontend/delegate/README.md) |
| `render/frontend/subdivision` | The dicing of subdivision surfaces by their size on screen ([0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)). It refines, tessellates and builds the stencils of a subdivided mesh over OpenSubdiv. It includes no OpenUSD. | [src/render/frontend/subdivision/README.md](../src/render/frontend/subdivision/README.md) |
| `render/frontend/ies` | The IES LM-63 format: the photometry of a profile and its TILT data. It parses a profile's text into a type of its own. It compiles OpenUSD's IES parser into itself, and catches what that parser throws. | [src/render/frontend/ies/README.md](../src/render/frontend/ies/README.md) |
| `render/frontend/scene` | The host copies: what the stage becomes on the host, in umbra's types, meters and ACEScg (`host_copy.h`). The delegate, the subdivision, the commit and the session all include it. | [src/render/frontend/scene/README.md](../src/render/frontend/scene/README.md) |
| `render/frontend/commit` | The commit of the host copies to every device. It diffs them against the ledger of what each device holds, and builds one change set by dense id ([A commit](#a-commit)). It has `validation` check the change set before any device commits it. | [src/render/frontend/commit/README.md](../src/render/frontend/commit/README.md) |
| `render/frontend/session` | A render node's session of the render delegate: a stage, its render index and the frames in progress. It syncs each frame, commits it once the render node commits the frame, and renders its products on the devices through the frame render of `pipeline`. The coordinator node's blocks feed its passes, and its device films are taken as partial films. It knows nothing of `network`: `apps/umbra` makes it the render node's stage. No OpenUSD type leaves it. | [src/render/frontend/session/README.md](../src/render/frontend/session/README.md) |
| `render/backend/sampler` | The sampler every device draws its samples from: OpenQMC's PMJ02 with blue noise. umbra explains Monte Carlo estimation here. Header-only, single-source ([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)). | [src/render/backend/sampler/README.md](../src/render/backend/sampler/README.md) |
| `render/backend/density` | The densities samples are drawn with, typed by their measure and space ([0068](adr/0068-densities-are-typed-by-their-measure.md)): `SolidAngleDensity`, `AreaDensity`, `WavelengthDensity`, their four wavelengths, `Delta`, and the MIS weight. It holds the choice among discrete alternatives. Header-only, single-source. | [src/render/backend/density/README.md](../src/render/backend/density/README.md) |
| `render/backend/spectrum` | Light by its wavelengths. It holds the four wavelengths a path carries. It uplifts an ACEScg color into its spectrum, scaled by the color's kind. It reduces a path's light to CIE XYZ through the CIE 1931 2° observer ([0007](adr/0007-spectral-rendering-from-acescg.md), [0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)). The build computes the tables it reads, and each device holds a copy. Single-source. | [src/render/backend/spectrum/README.md](../src/render/backend/spectrum/README.md) |
| `render/backend/camera` | The camera model of a render product, and the rays it casts through its pixels: pinhole, thin lens, orthographic. Single-source. | [src/render/backend/camera/README.md](../src/render/backend/camera/README.md) |
| `render/backend/pixel` | The pixel filter, and how a device takes a batch of a pixel's samples into each plane of its film. Header-only, single-source. | [src/render/backend/pixel/README.md](../src/render/backend/pixel/README.md) |
| `render/backend/light` | The lights' shapes, bounds and intersections, which Embree and OptiX both call. The table of the lights a device samples: shapes, points, distant lights and domes, with their light and power. The sampling of a point on a light, or of a direction toward one. Single-source, except the making of the table. | [src/render/backend/light/README.md](../src/render/backend/light/README.md) |
| `render/backend/material` | What the devices make of a material network: its base color, resolved at each commit, and the matte BSDF that shades with it. | [src/render/backend/material/README.md](../src/render/backend/material/README.md) |
| `render/backend/integrator` | The light transport. It holds the samples of a camera ray, and the light of a light at each vertex of a path. It holds how a path goes on and what it carries. Header-only, single-source, over every other module of the render backend. | [src/render/backend/integrator/README.md](../src/render/backend/integrator/README.md) |
| `device/validation` | The change set check. It checks a change set against what the devices hold, before any device commits it, and names what is inconsistent. Only the commit of the render frontend calls it. | [src/device/validation/README.md](../src/device/validation/README.md) |
| `device/memory` | What a device holds between commits ([0013](adr/0013-devices-render-from-their-own-memory.md)): the table of its prims by dense id, and how a change set's ids apply to it. It holds whether an update keeps, refits or rebuilds a prototype's acceleration structure, and how the devices word what goes wrong with the prims they hold. It finds the frame's camera in a device's id table (`frame_camera.h`). | [src/device/memory/README.md](../src/device/memory/README.md) |
| `device/pipeline` | The `Device` interface, and the host threads that run the devices. The frame render moves each device from frame to frame and from product to product (`frame_render.h`). Each device gives its live figures for the progress: the time it waited for passes, which each product's batch log adds to its clock, and what its hardware reads of its memory and slowdown ([0074](adr/0074-the-progress-shows-the-machines-io.md)). | [src/device/pipeline/README.md](../src/device/pipeline/README.md) |
| `device/cpu` | The CPU device, one per NUMA node. It builds Embree's BVHs in the node's memory, and renders on a oneTBB arena bound to the node. Its live figures are its NUMA node's memory and its cores' thermal throttling, which `machine` reads from sysfs (`node_figures.h`). | [src/device/cpu/README.md](../src/device/cpu/README.md) |
| `device/gpu` | The GPU device: a loader linked into umbra, and the module `libumbra-gpu.so`, over CUDA and OptiX, loaded at run time. It builds on x86-64 and arm64 alike. The module reads each GPU's VRAM, clock slowdown and load from NVML, which it loads with `dlopen`, so a machine without NVML still renders (`backend/nvml.h`). The load is the share of the time busy, throttled by a power or thermal limit, and taken by other processes. | [src/device/gpu/README.md](../src/device/gpu/README.md) |
| `coordinator/run` | A distributed render's coordinator node. It holds no scene, builds no render index and creates no device ([0035](adr/0035-only-the-render-node-renders.md)). It opens the stage through `bridge::usd` for two things only. It reads the RenderSettings prim of every frame through UsdRender, and digests the stage's layers. It closes the stage before the run begins. It accepts the render nodes whose stage is its own. It hands out each product frame's passes to them in blocks, and folds their partial films. It denoises and writes each frame's products through `image` while the next frame renders ([Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). It checkpoints, suspends, cancels and resumes its run through `checkpoint` ([Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints), [Resuming a run](#resuming-a-run)). `umbra render` runs every render through it, with the render node of its fork and those of its cluster. It puts each heartbeat's device figures on the process's board, by render node, and takes a render node's off when it is gone, for the progress's device lines. It puts each heartbeat's sampled waits on a board of their own, a joining render node's too, for the IO line. | [src/coordinator/run/README.md](../src/coordinator/run/README.md) |
| `coordinator/checkpoint` | A run's checkpoint ([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)): what it holds, a run's stop requests, and its file. The file is one multipart OpenEXR of the frame in progress, with the run's identity in every header. The identity holds the run's build, whose commit the file records abbreviated. The module writes the file beside the last one and renames it over it. It reads the file back, and compares it with the run as it stands. It refuses a resume whose run changed, and names what changed. It depends on no render delegate. | [src/coordinator/checkpoint/README.md](../src/coordinator/checkpoint/README.md) |
| `coordinator/directory` | The run directory, `<root>/<scene>/<settings>/<frames>/`, whose contents decide whether a run starts, resumes or is refused ([0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)). It writes the frames' name (`1-24`, `1-24x2`), and reads that name back. It classifies a run directory before anything slow: missing or empty, holding a checkpoint, or holding other files. It refuses the last kind with the one wording that says to remove the directory. It lists the run directories of a settings' directory, and tells those that have not completed: `umbra encode` joins the completed runs of frames, and `umbra stats` every run. It deletes nothing that a user must decide to lose. | [src/coordinator/directory/README.md](../src/coordinator/directory/README.md) |
| `coordinator/image` | What a frame's films become. It denoises a product's color through `bridge::oidn`, and holds the GPU the denoise runs on. It writes a product's OpenEXR file through `bridge::oiio`, with its channels and its frame rate. It makes an image's colors from a film. It holds the display's interface, which shows the products while they render (`display.h`). | [src/coordinator/image/README.md](../src/coordinator/image/README.md) |
| `contract/product` | What a render product and its render vars are. It holds the render vars table, and reads a RenderVar prim's source, channels and channel type. It holds the one conversion of a described RenderSettings prim into render products, with its defaults and checks. It holds the frame parameters and a product's image, the copy request and the film schedule. It holds the render buffers a product renders into. It names the products' files, and checks that they can be written. It has no OpenUSD and no Hydra, so the render delegate and a coordinator node that holds no scene share it. | [src/contract/product/README.md](../src/contract/product/README.md) |
| `contract/film` | The film's layout and running mean. The hand-off and merge of the device films. The pass ranges a film holds. The product film that a coordinator node folds partial films into. | [src/contract/film/README.md](../src/contract/film/README.md) |
| `contract/pass` | The sample passes of a product frame ([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)): the pass counter, the batch size and the batch log. It holds the feed a device takes its passes from on a render node, the blocks of passes a render node asks for, and the ledger a coordinator node hands them out from. | [src/contract/pass/README.md](../src/contract/pass/README.md) |
| `contract/metric` | What a run measures of itself. It holds the frame statistics and their JSON in the report, a commit's figures, the host's peak RSS and its RSS now, and the hints ([0025](adr/0025-a-run-ends-with-measured-hints.md)). It holds the device kinds and their names, which the report and the protocol carry. | [src/contract/metric/README.md](../src/contract/metric/README.md) |
| `contract/provenance` | A stage's identity: a digest of each of its layers, and of the OpenColorIO config through `bridge::ocio`. A checkpoint records the identity, and a coordinator node compares it with each render node's. | [src/contract/provenance/README.md](../src/contract/provenance/README.md) |
| `contract/prim` | The render data and the change sets a device is handed: prototypes, instances, primvars, cameras, lights, emission, material networks and textures, as views by prim id. The render frontend, the render backend and the devices agree on them. The frame parameters of `product` name a camera by its id here. | [src/contract/prim/README.md](../src/contract/prim/README.md) |
| `base/core` | What every other module includes first. It holds version and build information, and errors. A version and a commit travel together as its `Build`. It holds the safety macros, and the macros that mark single-source code. It holds the owner of a library's handle, and a message formatted only when asked. | [src/base/core/README.md](../src/base/core/README.md) |
| `base/quantity` | The numbers that carry their unit or their role: quantities, indices, counts and fractions, and how they are written ([0069](adr/0069-quantities-carry-their-unit.md)). It holds the wrapping arithmetic, and the apportioning of a total into whole parts. It also holds an exact ratio, `Rational`. | [src/base/quantity/README.md](../src/base/quantity/README.md) |
| `base/identity` | What identifies a thing, and how each is written: a value that only compares, with no arithmetic ([0069](adr/0069-quantities-carry-their-unit.md)). It holds a render node's id, a NUMA node and a CUDA ordinal. It holds what names a machine on a network too: an IPv4 address, a port and a host's name. | [src/base/identity/README.md](../src/base/identity/README.md) |
| `base/diagnostic` | The log and the progress of each phase, timed once. It reports them to sinks the app installs, and never writes them itself ([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)). It holds the hook the GPU module logs through, and the number formats and plurals the app shows them with. | [src/base/diagnostic/README.md](../src/base/diagnostic/README.md) |
| `base/machine` | What umbra reads of the machine. It holds CPU topology and NUMA memory policy. It holds the IO figures of a phase, the system figures that a run's hints read, the kind of file system a file is on, and the machine's counters that the live progress samples ([0074](adr/0074-the-progress-shows-the-machines-io.md)). It holds the wait sampler, whose thread counts the process's waits on FUSE mounts ([0076](adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md)). It holds the board of the render devices' live figures, which the app's progress draws (`live_devices.h`), and the board of the render nodes' sampled waits, which its IO line reads (`live_waits.h`). | [src/base/machine/README.md](../src/base/machine/README.md) |
| `base/thread` | What every thread sets up first: its floating-point configuration, its signal stack and its name. | [src/base/thread/README.md](../src/base/thread/README.md) |
| `base/math` | umbra's math types ([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)). The coordinate spaces are tags: `World`, `Object`, `Camera`, `Light` and `Dome`, `Ndc`, and the planes `Screen`, `Raster`, `Lens` and `UnitSquare`. A `Point`, a `Vector`, a `Direction` (of unit length) and a `Normal` are typed by their space and scalar. They have the algebra that has a meaning, and none that has not. So three mistakes do not compile: a value in the wrong space, a normal transformed as a vector, and a cosine taken with a vector of any length. A `Transform<From, To>` carries each kind as it transforms it, a normal by the cofactor matrix. The module also holds 2D points and vectors of a plane, a `Projection<From>` into NDC, a `Box<Space>` and a `Rotation<From, To>`. It holds the polar decomposition of a transform, and the scalar helpers ([0067](adr/0067-the-rest-of-imath-carries-its-space.md)). Every operation forwards to Imath's. Only `umbra::base::math` converts to and from Imath. No other module but the bridges names Imath, which `checks/imath.py` checks. Header-only and single-source, compiled by clang and nvcc. The rules are in [Math](../CONTRIBUTING.md#math). | [src/base/math/README.md](../src/base/math/README.md) |
| `base/colorimetry` | A color as three values, in ACEScg and in CIE XYZ, and the step from one to the other ([0007](adr/0007-spectral-rendering-from-acescg.md)). A color as a spectrum is `spectrum`'s. Header-only, single-source. | [src/base/colorimetry/README.md](../src/base/colorimetry/README.md) |
| `base/bridge` | The bridges that make third-party libraries ergonomic for umbra, one thin layer over each library bridged. | [src/base/bridge/README.md](../src/base/bridge/README.md) |
| `movie` | The encoding of one product's frames into an HDR10 AV1 movie. It checks a sequence and its rate. It converts each frame through OpenColorIO's ACES 2.0 HDR view into PQ, then into 10-bit Y′CbCr 4:2:0. A first pass measures MaxCLL and MaxFALL. The second pass encodes through `bridge::ffmpeg`. | [src/movie/README.md](../src/movie/README.md) |

### Level 2: inside the render delegate

```text
 Hydra render index
        │ syncs
        ▼
 prims ─────────────► host copies ─────────► committer ──────► every device
 (mesh, instancer,    (umbra's types,        (diffs against       (change set
  light, material,     meters, base::math,    the ledger:          by dense id)
  camera, render       ACEScg; subdivision    what each device
  settings)            surfaces diced)        already holds)
                                                   │
 render task ── per product ─► render pass ─► render buffers ─► partial films
                                (frame          (each partial   to the
                                 parameters,     film merged)    coordinator node
                                 pass counter                    (ProductPasses)
                                 fed by blocks)
```

- **Prims** convert what Hydra hands them into **host copies**, in umbra's
  types:
  - lengths in meters;
  - points, vectors and transforms typed by their coordinate space;
  - colors in ACEScg;
  - subdivision surfaces diced to triangles.
- The **committer** compares the host copies with the **ledger**. The ledger
  is a table per kind of prim of what the devices hold. The committer then
  builds the **change set**: the prims added, updated and removed, by dense
  id, with what changed. When the device component logs at debug,
  `ChangeSetCheck` (`include/umbra/device/validation/change_set_check.h`)
  checks each change set before any device commits it. It checks the change
  set against what the change sets before it gave. An inconsistency fails
  the commit, and the error names it. The check also logs what it holds,
  with a digest that does not depend on the ids.
- The **render task** steers each frame. Before the meshes sync, it has the
  delegate choose the shutter, the dicing view and the lights' placement. It
  prepares each of the frame's render products, each through a **render
  pass**. It holds the frame from the devices while they render the frame
  before. The render node commits the frame once its coordinator node
  announces it. The frame pipeline
  (`include/umbra/device/pipeline/frame_render.h`) then has each device
  commit the frame and render its products in order. Each device runs on a
  host thread of its own for the whole render. Frames render one after
  another ([0036](adr/0036-frames-render-one-after-another.md)).
- A **frame in progress** (`FrameInProgress`,
  `src/render/frontend/session/frames_in_progress.h`) owns everything of one
  frame, from its sync to its finish:
  - its change set and the host copies it views;
  - its render settings;
  - its render passes and render buffers;
  - its statistics.

  The session and the render task reach a frame only through
  `FramesInProgress`. It holds two frames at most: the one the devices
  render and the one synced ahead.
- The render task creates the render buffers of each product's render
  vars, for the frame. The **render pass** hands every device the frame
  parameters and a pass counter. The render node's `ProductPasses`
  (`include/umbra/contract/pass/product_passes.h`) feeds that counter with the
  product's blocks. The render pass gives that `ProductPasses` the device
  films as partial films. Each partial film is merged into the render
  buffers as it goes. The delegate merges no whole film, denoises nothing
  and writes no file. The coordinator node does those.

### Level 2: inside a device

```text
 change set ─► commit ─► own copies ─► acceleration structures ─┐
 (views of     (ids      (in the       (per prototype, per       │
  host copies)  applied)  device's      light shape, one top     │
                          memory)       level)                   ▼
 pass counter ─► render a batch of passes ─► after the last batch (or a
                 into the film's running       batch after a partial film
                 means and each pixel's        is due): hand the film, its
                 count (camera rays,           counts and its ranges of
                 sampler, trace, integrator)   passes over to the host, and
                                               restart it
```

A film's first plane is its count plane, which holds each pixel's count of
samples. Its vars' planes follow, each with its var's fold kind
([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)).

Both devices follow the same shape. They differ in their acceleration
structures and in how they split a batch:

- The CPU device builds Embree BVHs. It renders a batch of passes with its
  data window cut into square tiles (`kTileSize`). oneTBB hands the tiles
  to its arena's threads. Each thread renders every pass of the batch in
  its tile.
- The GPU device builds OptiX GAS and IAS. It renders a batch of passes
  over the whole data window, in waves of paths. Each stage of a wave is an
  OptiX launch.

Both run the same single-source code for camera rays, the pixel filter, the
sampler, a path's wavelengths and the film. clang compiles that code for the
CPU, and nvcc for the GPU.

Each kind of device walks its paths its own way
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)). A
thread of a CPU device carries about a thousand paths of a tile at once. It
holds them in a buffer that fits in its L2. The paths go through five
wavefront stages. Stages 2 to 4 run once per bounce, until no path goes on:

1. *Camera*: cast the camera rays, and draw each path's wavelengths.
2. *Intersect*: find what each ray meets first, with its depth, normal and
   albedo. A ray that meets nothing adds the light of the domes and distant
   lights it sees, weighed by MIS, and ends. A CPU device traces
   the camera rays in packets of 8 neighboring pixels.
3. *Shade*: add the light of a light that a ray meets, weighed by MIS, and end
   the path there. Choose a point on a light for every surface, and how much
   of its light the surface sends on. Draw the direction the path goes on
   along, unless Russian roulette ends it.
4. *Shadow*: drop that light where something stands between the two.
5. *Gather*: add each path's sample to its pixel: its light, and what its
   camera ray met first. A sample with a NaN or an infinity is dropped
   whole, and counted. The pixel's mean, scaled by the camera's exposure,
   goes into the film, weighed by the samples the pixel kept.

A GPU device runs the same stages as a wavefront over 2²⁰ paths in its
memory (`src/device/gpu/backend/paths.h`). Each stage is an OptiX launch over
the paths still going. A batch renders in waves of as many samples as the
paths hold, so a larger product takes more waves, not more memory. The two
kinds of device draw the same samples and compute the same light, so they
share a frame.

### Level 2: a coordinator node and its render nodes

```text
 coordinator node (no Hydra, no device)            render node
 ──────────────────────────────────────            ───────────
 bridge::usd: RenderSettings by UsdRender;         session: OpenSession with
   the stage's identity (provenance); stage closed
 product: products, buffers; film: layout            the run's feeds as its
 per product frame: pass ledger, film                products' passes
        │ kRun, kFrame, kBlock ──────────────────►  ServeRun: syncs N+1 while N
        │                                            renders, commits it on kFrame;
        │                                            one BlockFeed per
        │                                            product frame; devices take
        │ ◄────────────── kReady (identity),         batches as from a counter
        │ kAccepted or kRefused ─────────────────►
        │ ◄────────────── kCommitted,
        │                 kBye,
        │                 kBlockRequest,           delegate: the devices swap
        │                 kFilmReady              and zero their films; a
        │ kFilmSend ─────────────────────────────►  partial film every T
        │ ◄────────────── kFilmHeader, kFilmChunk    (pass::PartialFilms);  
        │ ◄────────────── kHeartbeat, every second:  no denoise, no write
        │                 passes finished per product frame (PassFeed::Rendered)
        │ ◄────────────── kPassesLost: what a        a GPU that fails sits out;
        │                 failed GPU lost            its passes go back
        │ kHeartbeat, every second; kStop ───────►  leaves: films first, then
        │ ◄────────────── kBye: reason, error,       kBye
        │                 figures of a clean leave
        │ ◄────────────── kFigures, on kFrame N+1    the frame's raw figures
        │                 or kEnd: N's figures       (RenderNodeFigures)
        ▼
 a render node lost or gone, or a GPU's passes lost: what it held returns
   (PassLedger), first out
 fold chunks into the product film's second buffer (ProductFilm), swap at end;
 measure a rate per render node and product; blocks of rate × T passes
 progress: folded + finished not yet folded (ProductProgress)
 display: the product film, copied between two folds (FilmDisplay)
 render: denoise, write frame N's products while N+1 renders
 report N once written and its figures in: summary, hints, frame_ended
```

- The **coordinator node** (`include/umbra/coordinator/run/coordinator_node.h`)
  reads the products of each frame through `bridge::usd`. It converts them
  through the product module's one function, which the render delegate uses
  too (`include/umbra/contract/product/settings_products.h`,
  `include/umbra/coordinator/run/products.h`). So its product film lays its
  planes out as a render node's does. The coordinator node holds a ledger of
  passes per product frame (`include/umbra/contract/pass/pass_ledger.h`). It
  also holds a product film of two buffers per product
  (`include/umbra/contract/film/product_film.h`). It reserves each product
  film at the start, for the product's largest frame over every frame of the
  run. The size is the data window's pixels × the channels of the vars a
  device renders × 4 B. The coordinator node logs the memory reserved at
  info. A reservation that fails ends the run before any render node joins.
- **Joining, and the identity check.** Any number of render nodes take
  part in a run, and each joins at any time. A join goes in these steps:
  1. The coordinator node accepts connections on a thread of its own
     (`src/coordinator/run/members.h`). It accepts them from before it opens
     the stage, so that no render node's handshake waits on the stage.
  2. The coordinator node reads every frame's settings and the stage's
     identity, and closes the stage. Its composed scene and a render
     node's are then never in memory together. That matters most on the
     machine of `umbra render`.
  3. The coordinator node sends each render node the run (`kRun`), with the
     frame in progress.
  4. The render node opens the stage itself. That may take minutes, while
     the other render nodes render on. Its heartbeats come from the run on.
     The coordinator node hears them, and keeps the render node out of the
     run until it is ready. Any other message turns it away. A render node
     silent for 5 s as it opens the stage is lost, as an accepted one is.
     So a render node that hangs as it joins holds the run no longer.
  5. The render node says it is ready (`kReady`), with the identity of the
     stage it opened (`include/umbra/contract/provenance/stage_identity.h`).
  6. The coordinator node accepts the render node (`kAccepted`) only when
     the two identities are the same, the order of the layers aside.
  7. The coordinator node announces the current frame (`kFrame`) to an
     accepted render node. The render node syncs that frame straight from
     its load, commits it and asks for its passes.

  A stage's identity names each layer the stage used. It also names each
  layer and manifest its value clips name, opened or not
  (`bridge::usd::UsedLayersOf`). It gives each by its identifier and the SHA-1
  of its contents, as a checkpoint records them. It also holds the SHA-1 of
  the OpenColorIO config's text, named by `$OCIO`. The coordinator node
  computes its own identity on the stage it read, with payloads loaded.

  When the identities differ, the coordinator node refuses the render node
  (`kRefused`). The refusal names the first layer that differs or is
  missing, or both configs. The coordinator node warns, naming the render
  node, and closes its connection. The render node warns of the reason once.
  A render node that cannot open the stage, or read a layer, leaves
  (`kBye`) instead of joining, and says why. The coordinator node warns of
  it as of a refusal. The greetings refuse a render node of another build
  before any of this.

  The coordinator node's thread goes round the connections in turn, one
  message of each at a time. So no render node waits behind another's film.
  The coordinator node's lines name each render node by the number its
  welcome gave it and the host its hello named: "render node 2
  (render-02)".
- The **render node** (`include/umbra/network/service/render_node.h`) opens
  the stage through a `NodeStage`. Its caller builds the `NodeStage` on the
  render delegate's `Session`, given the render node's feeds as
  `LoadOptions::passes` (`include/umbra/contract/pass/product_passes.h`).
  The session's render passes then take each product's passes from its feed.
  Their devices swap and zero (`include/umbra/contract/film/host_film.h`).
  When a partial film is due, each device hands its device film over after
  the batch it renders. The device then restarts its device film at zero
  passes. `pass::PartialFilms` merges the hand-overs, each pixel weighted by
  its counts, into the partial film the render node sends. That partial film
  holds the render buffers of its vars, and a count plane of its own.
- **The block size.** A block holds the passes a render node renders in
  T at its rate on the product. It holds at least one pass, and at most the
  passes left. The coordinator node measures the rate per render node and
  product, in passes per second. It divides each partial film's passes by
  the time since the render node's last film of the product frame. For the
  first film, that time runs from the render node's first block of the
  product frame. A product frame starts from the rate of the same product
  at the frame before. A render node with no rate gets one pass per
  device. So a slow render node takes few passes, and a frame's tail stays
  bounded by about T. Requests and blocks follow these rules:
  - A render node asks while the passes at hand in its feeds are fewer
    than its devices. It has one request out at a time.
  - Any render node that asks while the frame has passes gets a block. The
    block comes from the oldest product that has passes to hand out,
    returned passes first. No pass is kept for anyone.
  - A product whose passes are all handed out holds up no request. The
    request takes the next product's passes instead. So the devices move
    on while the product's last partial films arrive.
  - A device whose feed holds nothing leaves that feed without waiting,
    while another feed of the frame holds passes (`pass::FeedBoard`).
    The device goes back to the feed when passes of it arrive later, such
    as a lost render node's returned passes.
  - A product's feed ends only once every pass of it is folded. Then the
    coordinator node sends every render node an empty block of the product
    (`pass::PassFeed::IsOver`). The render node finishes the product only
    then.
  - A device that leaves a product, or waits for passes, hands its device
    film over first (`pass::FeedIdle`). That film goes at once, whatever
    T says. So the product's last passes fold without waiting for T.
  - A request made once the frame has no pass to hand out waits. A pass
    handed out may still come back. So the request waits for returned
    passes or for the next frame's `kFrame`.
  - A render node that joins after a product ended learns of that end at
    its first request.
  - A render node announced a frame while still on the frame before gives
    the older frame up. A render node that joined at a frame's end is one
    such case. Its feeds end, and its devices leave the older frame.
- **The film interval, T**, is the coordinator node's to choose, per render
  node. It travels with each block (`PassBlock::film_interval`,
  `include/umbra/coordinator/run/film_interval.h`,
  [0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)). The
  coordinator node chooses T from what films cost it:
  - A film's cost is its time on the coordinator node's clock, from its
    grant (`kFilmSend`) until it is folded whole. That time covers receiving
    and folding the film. The cost is smoothed per render node and product.
  - C, a render node's cost per T, sums the costs of its products' films.
  - With N render nodes in the run, a render node's T = N·C / 10%, clamped
    to [1 s, 60 s]. That is the shortest T that keeps the films within a
    tenth of the coordinator node's time. The 60 s maximum prevails over
    that budget.

  Every render node starts at 1 s, and its first film sets its T. The
  coordinator node chooses T again as a film changes its cost. It chooses T
  again for every render node as one joins or leaves. It logs each change
  at debug. The coordinator node reports each render node's mean T and film
  cost per frame. It adds the `film-interval` hint when 60 s held the films
  over that budget. A render node's blocks are sized by its own T. The
  render node schedules its films by the T of the last block it received.

  A partial film of a product frame is due once two things hold. T has
  passed since the render node's last partial film, or since the product
  frame started. And a pass has finished since. The film then goes in these
  steps:
  1. The first device to end a batch after T asks every device for its
     device film (`product::FilmSchedule`).
  2. Once that device has handed its own over, the render node says the
     film is due (`kFilmReady`).
  3. When the coordinator node grants the film, a thread of the render
     node's own sends what the devices handed over by then. The devices
     render on meanwhile.
  4. T runs again from that take, even while the film goes out. A film
     handed over meanwhile is said due once the film before it is out.

  A partial film holds whole passes only. So a render node whose batches
  outlast T sends one partial film per batch. Once every device has left
  the product frame, what the devices handed over since goes at once, as
  its last film. A product frame's partial films and render buffers
  outlive every film of them in flight. A run that ends with its
  coordinator node lost or gone still waits for the film being sent. The
  closed connection ends that send at once. Only then does the frame free
  them (`FrameFeeds::Finished`, `src/network/service/frame_feeds.cc`).
- **The protocol** (`include/umbra/network/protocol/protocol.h`) carries the
  run, the frames, the blocks with their T, and the partial films. Each
  film's planes travel in chunks. No scene crosses the protocol. It has no
  version of its own ([Formats that outlive a
  build](#formats-that-outlive-a-build)).
- **Losses and leaving.** The ledger of a product frame
  (`include/umbra/contract/pass/pass_ledger.h`) gives each pass one of four
  states:
  - not handed out;
  - held by the render node it was handed to;
  - returned;
  - folded.

  A render node holds a pass until one of its films that holds the pass
  has folded. A render node is lost in four cases:
  - Its connection closes or fails.
  - It has been silent for 5 s
    (`include/umbra/network/protocol/liveness.h`), joining or accepted.
    Its silence counts from the run it is sent. The coordinator node
    sends each render node a heartbeat (`kHeartbeat`) every second, from a
    thread of its own. It sends them whatever the thread that runs the
    render is doing, joining the last frame's write included. It judges
    silence only when nothing waits on the connection.
  - A send to it makes no progress for 5 s. Each render node in the run
    has an outbox of its own on the coordinator node, with a thread that
    sends what is posted to it (`src/coordinator/run/member_outbox.h`). A
    send that stalls holds up only that thread. The other render nodes'
    messages and heartbeats go on, and only the stalled render node is
    lost. A watchdog thread of the coordinator node watches every outbox.
    It closes the connection to end such a send.
  - A message of it does not decode, or a film of it does not fit its
    product. A film fits only when its sender holds every pass it names.
    The passes a failed GPU lost (`kPassesLost`) are malformed when they
    hold a pass of the film the render node is sending. The coordinator
    node warns, naming the render node and what was wrong. A malformed
    message costs its sender, not the run. The other render nodes keep the
    passes they hold.

  The coordinator node does not watch films. A render node it hears is
  alive. A device that fails makes its render node leave (below), unless it
  is a GPU that sits out. A device
  slow to render is waited for, however long its first pass takes. A device
  that hangs while the heartbeat goes on is a bug, not a loss. The render
  node's thread stacks show it (`SIGUSR1`).

  When a render node is lost, the coordinator node:
  - closes its connection;
  - returns every pass it held, to be handed out before any new one;
  - discards its film arriving, if any, with the second buffer
    (`ProductFilm::Drop`), and grants the next film waiting;
  - takes its finished, unsent passes off the progress
    (`ProductProgress::Lost`).

  A render node leaves cleanly in three cases:
  - on `kStop`;
  - when asked to stop: `ServeRun`'s stop token, which SIGINT and SIGTERM
    on `umbra join` request;
  - when a device fails and halts its render.

  A GPU that fails as it renders, with an error other than "out of memory",
  does not halt the render. It sits out the rest of the run, and the render
  node renders on with its other devices
  (`include/umbra/device/pipeline/frame_render.h`). The passes in the GPU's
  film since its last hand-over are lost, with the batch it was rendering.
  The render node sends their ranges (`kPassesLost`). The coordinator node
  returns those it holds of the render node (`PassLedger::Return`), to be
  handed out first. It takes those finished off the progress
  (`ProductProgress::Dropped`), and counts them in the render node's
  `passes_returned`. A GPU halts the render as any device does when no
  other device of the render node is left in the run. A CPU device's
  failure is a bug of umbra, and halts it too.

  A clean leave goes in these steps:
  1. The render node's feeds hand out no more batches.
  2. Its devices finish their batches.
  3. The film of every product frame in progress goes, as at the product
     frame's end.
  4. The render node sends `kBye`, with the reason and, for a failure,
     the error.
  5. The render node waits for the coordinator node to close the connection.

  The coordinator node returns the passes no film holds. It warns of a leave
  for a failure, naming the render node and the error. It logs any other
  leave at info. The render goes on. Once the last render node is gone, the
  run waits for another with `--cluster` (`RunRequest::cluster`), and says
  so. Without `--cluster`, the run fails.

  A render node whose coordinator node is gone ends its run
  (`RunEnd::kCoordinatorNodeLost`). The coordinator node is gone when its
  connection closes. It is also gone when it is silent for 5 s of the
  render node's clock, heartbeats included. The render node's caller then
  destroys its devices with the stage, and searches again.
- **A film's authorization.** A render node whose film of a product frame
  is due says so (`kFilmReady`). It sends the film only once the
  coordinator node answers `kFilmSend`. The coordinator node answers when no
  other film of the product is arriving. The other films wait in the order
  they asked. At most one film of a product is in flight. So no film waits
  whole in memory on either side. A slow link stretches the interval between
  films by itself.

  The render node sends the film from its merged planes where they lie. The
  header goes first. The count plane and the vars' planes follow, in chunks
  of at most 256 KiB. Each chunk ends on a pixel of the plane it ends in.
  The film goes through the render node's outbox
  (`src/network/service/outbox.h`). Between two chunks, the outbox sends the
  block requests and heartbeats posted meanwhile. So none of them waits
  behind a whole film. Every small message goes out on the outbox's own
  thread, never on the thread that posts it. A device that asks for passes
  between two batches only queues the request. So no device waits on a send.
- **The fold, double-buffered.** Each chunk folds from the product film's
  current buffer into its second buffer, pixel by pixel. Each plane folds as
  its fold kind says (`film::FoldPixels`):
  - A count is the sum of both buffers' counts.
  - A mean takes the film's m samples of the pixel into the n folded
    (`film::UpdateMean`). The pixel's m is the second buffer's count less
    the current buffer's.

  The result is the mean of the films, weighted by their counts of each
  pixel, in any order. No buffer holds a whole film as it arrives. The
  coordinator node refuses a chunk that ends within a pixel
  ([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)).

  Once the film's last chunk has folded, the two buffers swap. The
  coordinator node then grants the next film waiting. Films fold in arrival
  order, one product at a time, on the coordinator node's thread. A film
  whose connection drops halfway is discarded with the second buffer. The
  current buffer is intact. The interrupted film's passes return, to be
  rendered again. So no pass is counted twice or lost. Once the product
  frame holds every pass, the coordinator node denoises and writes it from
  its current buffer. The next frame then starts that buffer over.
- **Frames one after another, one synced ahead**
  ([0036](adr/0036-frames-render-one-after-another.md)). The coordinator
  node announces frame N+1 (`kFrame`, with its products' prim paths) once
  every product of N is folded. It denoises and writes N on a thread of its
  own while N+1 renders. A product film stays N's until its write ends.
  Until then, the coordinator node grants no film of N+1 of that product
  (`kFilmSend`).

  The render node's host syncs N+1 while its devices render N. Its session
  holds the frame from the devices (`session::Session::CommitFrame`). The
  render node commits N+1 on every device only on N+1's announcement.
  First it checks the products announced against its own sync's. On a
  mismatch it leaves (`kBye`).

  A device that runs out of memory at its commit sits the frame out, and
  every frame after it. Out of memory is `kResourceExhausted`: Embree's or
  CUDA's out of memory, or OptiX's, through the GPU module's
  `ModuleOutcome::kOutOfMemory`. Sitting out is no error. The device's
  commit stops halfway, and the host copies that could make it whole again
  are freed. So the frames in progress retire the device. They give it no
  change set and no pass again
  (`src/render/frontend/session/frames_in_progress.h`). The CPU device drops
  what it holds then.

  `kCommitted` reports each device's fit and the memory it holds. It
  reports a retired device as sitting out each frame. Only the devices
  that fit count toward the render node's requests and its blocks. A frame
  may fit no device of any render node in the run, every one of them having
  committed it. No render node would then ask for its passes. The
  coordinator node fails the run with `kResourceExhausted`, naming the
  frame, rather than wait.
- **Display and progress, from the coordinator node's side alone.** The
  display (`include/umbra/coordinator/image/display.h`, the interface tev
  implements) shows one product film at a time. It shows the oldest product
  frame of the frame that does not hold every pass. The display calls go:
  - `Begin` as the product frame's turn comes;
  - an `Update` after each film of it folds;
  - `End` once the product film holds every pass.

  The film the coordinator node folds into swaps at every fold. So between
  two folds, the coordinator node copies the current buffer into the
  display's own buffers (`src/coordinator/run/film_display.h`). The display asks
  no render node for anything. A denoised var shows nothing there. The
  coordinator node denoises a frame once it is whole, after its products
  have left the display.

  Each product frame's "Rendering <file>" line counts two kinds of passes
  (`include/umbra/coordinator/run/product_progress.h`):
  - the passes folded;
  - per render node, the passes its devices finished that no product film
    holds, as its heartbeats say.

  A render node's feeds count each batch its devices render
  (`pass::PassFeed::Rendered`). Its heartbeat, every second, carries the
  cumulative counts of the current frame's product frames, and each
  device's live figures for the progress's device lines. So the line
  moves between two films, at most a heartbeat behind. It counts each pass
  once, whether its heartbeat or its film comes first. It takes a lost
  render node's finished, unsent passes back off. The lines show in the
  display's order. A render node's rate is measured from its films only.
- **Figures, from the render nodes to the coordinator node.** The
  coordinator node alone sums a frame up, reports it and reads its hints
  ([0023](adr/0023-phases-are-timed-and-reported.md),
  [0025](adr/0025-a-run-ends-with-measured-hints.md)). Each render node
  sends its raw figures of frame N once N is over for it, as N+1 is
  announced or the run ends (`kFigures`,
  `include/umbra/network/protocol/render_node_figures.h`). The figures hold:
  - the sync of N, which ran while N−1 rendered, and the commit and render
    of N;
  - each device's fit, commit, passes, batches and render time per product
    frame, and the samples it dropped as not finite
    (`include/umbra/render/backend/integrator/pixel_sums.h`);
  - each device's time waiting for work. That time sums its waits for a
    block or a product's end, which `pass::BatchLog` counts around the
    feed's waits. It adds the time from its frame's finish to its end;
  - the time its devices waited while a film of theirs went out;
  - its peak RSS, and its RSS as its devices commit, with the part of it
    that no figure counts;
  - each device's held bytes by kind;
  - its machine's state over the frame, and the scene's file system;
  - the load, with its first frame.

  A clean leave carries the figures with `kBye`. After `kEnd`, the render
  node waits for the coordinator node to close the connection. The
  coordinator node waits at most 5 s for the last frame's figures.

  The coordinator node keeps the figures by frame and render node. It
  measures each render node over the frame itself. It measures the passes
  and films folded, the bytes received and its rate. It counts the time each
  device ran slowed down, by heat or by its power cap, from the live figures
  of the render node's heartbeats. It also notes the passes that returned,
  and whether the render node was lost or left. It reports the frame
  (`include/umbra/coordinator/run/frame_report.h`) once two things hold. The
  frame's write has ended. And every render node still in the run has sent
  its figures. The report holds:
  - the summary line, at info;
  - a warning of the samples the devices dropped, when they dropped any;
  - the hints: `HintsOf` once for the coordinator node, with its
    checkpoints, and once per render node on that render node's figures,
    `device-throttled` and `device-share` once per device, the network
    rules once per connection, and `too-few-passes` once;
  - the request's `frame_ended`, which writes the frame's
    `stats.<frame>.json`.

  In that file, `render_nodes` holds every render node's raw figures,
  device by device. A lost render node's entry holds the coordinator node's
  measures alone, with `lost: true`. The objects of the frame statistics in
  that file are `include/umbra/contract/metric/report_json.h`'s.

  Once the run ends, after the last frame's summary, the coordinator node
  logs the cluster map at info
  (`include/umbra/coordinator/run/cluster_map.h`). It reads the map from
  every frame's report. For each render node, the map shows its passes
  folded, its percentage of the render's passes, and its rate. Under each
  render node, it shows each device's share, split as its figures split
  them, with its rate and its time waiting for work. Hamilton's method
  rounds the percentages (`include/umbra/base/quantity/apportion.h`), so
  that they add up. The `cluster` component's debug lines name each join,
  assignment, commit and leave. An assignment line gives the rate that sized
  it and the passes left. A leave line gives the passes returned.

## 6. Runtime view

### A render

`umbra render` is a coordinator node and a render node, as two processes on
one machine
([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).
It forks a render node of its own. That render node joins the coordinator
node over TCP on the loopback, as a render node of a cluster joins over the
network.

```text
umbra render scene.usda                                     apps/umbra
  read the options; a usage error costs nothing
  listen on the loopback; with --cluster, on --interface's  cluster
    address or every address, and open the mDNS sockets
  fork, before any thread, unless --devices=none ─────────┐
                                                           │
 coordinator node (the parent)                             │ render node (the child)
  start oneTBB, initialize the libraries; read the         │  ignore SIGINT, SIGTERM,
    hardware, refuse a --devices that names none           │    SIGTSTP; hide progress
  read the render settings, the products' names and the    │  start oneTBB, initialize
    time codes from the stage's layers, without payloads   │    the libraries, resolve
  check the frames' file names and classify the run        │    --devices
    directory <root>/<scene>/<settings>/<frames>: empty,   │  connect to 127.0.0.1 ──┐
    resumable, or refused                       [resume]   │                         │
  with --cluster: probe for the cluster's name and         │                         │
    announce it (see Finding the coordinator node)         │                         │
  create the run directory, if it is missing               │                         │
                                                           │                         │
  handle the stop signals                                  │                         │
  Coordinate: open the stage, read the settings ◄──────────────── kRun ─────────────┤
    through UsdRender, reserve the films                   │  open the stage [load],  │
                                                           │    sync the first frame  │
    accept it when its stage is the coordinator node's ◄──── kReady: identity ──────┤
    for each frame, one after another:                     │                         │
      announce it ─────────────────────── kFrame ─────────────► commit it on each     │
                                                           │    device [commit];      │
                                                           │    sync the next [sync]  │
      hand out blocks of passes ◄────── kBlockRequest ──────── devices render [render] │
                                ─────── kBlock ───────────────► into their films;      │
      fold each partial film    ◄────── kFilmHeader, chunks ── swap and zero, every T  │
      show the product film (tev)                          │                         │
      denoise and write N's products [denoise, write]      │                         │
        while N+1 renders                                  │                         │
      the frame's summary line, hints and stats file ◄── kFigures of N ─────────────┤
    the run ends ────────────────────────── kEnd, close ─────► destroy the devices,   │
                                                           │    exit ◄───────────────┘
    the cluster map; completed or cancelled: delete the
      checkpoint; suspended: write it  [checkpoint]
  with --cluster: withdraw the announcement                 discovery
  reap the render node
```

The fork comes before anything starts a thread. A child forked from a
process with threads may call only async-signal-safe functions until it
execs. A lock that another thread held stays held in the child. oneTBB,
OpenUSD and CUDA all start threads and take locks as they initialize. So
the parent reads its options and opens its listening sockets, which start
no thread, and then forks. Each process then starts oneTBB and initializes
the libraries it uses itself.

The child is the render node, and it behaves as follows:

- It runs `umbra join`'s entry point (`apps/umbra/commands/join.h`). It
  gets the coordinator node's loopback endpoint instead of a cluster to
  search. It gets the options already read, `-q` and `UMBRA_LOG` among them.
- It closes its copies of the parent's sockets.
- It waits for its welcome as long as its parent lives, not for
  `kHandshakeTimeout`. The parent starts to accept only once it has read
  the stage's plan and begun the run. A large stage makes that slow.
- A parent that ends first closes its listening socket. That resets the
  connection waiting there, or refuses a later one. The child then ends
  with no warning of its own, since the parent says why the run ended.
- It ignores the signals a terminal sends to its foreground process group.
  Those signals reach the coordinator node too. The coordinator node alone
  decides whether the run suspends or cancels. It tells this render node as
  it tells any other.
- It writes what a standalone render node writes, each line in one
  `write(2)`. It writes no progress, which the coordinator node shows.
- It writes through the coordinator node, when that one draws its progress
  on a terminal. One process alone can keep lines drawn in place: a second
  writer moves the cursor under them. So the parent opens a pipe before the
  fork, which starts no thread. The child makes it its stderr, and its
  writer finds no terminal. After the fork, a thread of the parent
  (`stderr-relay`) reads the pipe. It writes each whole line above the
  progress lines, as the parent's own diagnostics (`stderr_relay.h`).
  Everything on the child's stderr takes that way: a library's messages,
  the crash report and SIGUSR1's thread stacks too. Off a terminal, and
  with `-q`, the child inherits the parent's stderr.
- It keeps the terminal open for SIGQUIT's thread stacks. Ctrl-\ ends the
  coordinator node too, which then relays nothing. The child waits for it
  to end, five seconds at most, then writes on the terminal itself. A
  coordinator node still alive then relays the report instead.
- It ignores SIGPIPE when its stderr is the pipe. A write there fails once
  the coordinator node is gone, and the text is dropped. The child still
  ends on its lost connection.
- It ends when its connection closes, and the coordinator node reaps it.
  The coordinator node then writes what the pipe still holds, so the
  child's last lines show. A child that dies is a render node lost.

A child that ends before it joins closes no connection the coordinator node
holds. That happens when it cannot reach the coordinator node or create its
devices. So the coordinator node asks the parent each round whether its
child still runs (`RunRequest::awaited`). Without a cluster, the coordinator
node fails the run once the child has ended and no other render node is in
the run or joining it. It does not wait for a render node that never comes.
A child that hangs as it opens the stage still runs. Silent for 5 s, it is
lost before it joined, and the run fails too. The parent then kills it.

`--dry-run` stops the flow after the options are read. It listens on
nothing, forks nothing and reads no hardware. It does the following:

1. It initializes the libraries.
2. It reads the render settings, the products' names and the time codes
   as the coordinator node does, without payloads.
3. It checks the frames' file names.
4. It names the run directory without classifying it. Classifying it is
   the business of whatever runs the render, such as penumbra
   ([0056](adr/0056-a-tasks-run-directory-decides-its-state.md)).
5. It prints one line of JSON on stdout, serialized by `bridge::json`. The
   line holds umbra's build, its version and commit, then what it
   resolved. That is the scene, the settings, the settings' directory and
   the time codes.

`--dry-run` creates nothing. Its fields are in
[apps/umbra/README.md](../apps/umbra/README.md#checking-a-render-without-rendering-it).
penumbra refuses a line of another build than its own. umbra and penumbra
ship from one release, so the line is not a format that outlives a build
([Formats that outlive a build](#formats-that-outlive-a-build)).

`--devices=none` forks no render node. The coordinator node then renders
only with the render nodes that join its cluster. So without `--cluster`,
`--devices=none` is a usage error at start. The coordinator node reads the
hardware too, after the fork, for two reasons. It refuses a `--devices` that
names no device of the machine, which the child would refuse and never join.
It also shows the devices.

The render node renders as a cluster's render node does (see
[A distributed render](#a-distributed-render) and
[Level 2: a coordinator node and its render
nodes](#level-2-a-coordinator-node-and-its-render-nodes)). Its session does
the following for each frame:

- It syncs the frame through Hydra while the frame before renders.
- It commits the frame on its devices once the coordinator node announces
  it.
- It takes each product's passes from the blocks it is handed.
- It sends back partial films.

The first frame builds the chain of Hydra scene indices from the stage to
the render index. Each later frame applies only the edits made to the
stage since the last frame, which usdImaging queued. It also moves that
chain to the frame's time. So only what was edited or varies over time
syncs again. A prim that depends on others is dirtied with them, through
Hydra's dependency forwarding. For example, the render settings are
flattened with their products and vars. They sync again when a product's
or var's attribute changes or varies. The session prepares no product's
file. The coordinator node writes the files, on its own machine.

The render settings are also read without Hydra, through the UsdRender
schema, by `bridge::usd` (`include/umbra/base/bridge/usd/render_settings.h`). It
reads the following at a given time code, as umbra's plain types:

- the RenderSettings prim a render uses, by the name the command line gives
  or at the stage's `renderSettingsPrimPath`;
- its products, with the framing they inherit;
- their vars;
- the stage's time codes.

The coordinator node has no render index, so it reads its products through
`bridge::usd`. One function of `product`
(`include/umbra/contract/product/settings_products.h`) holds the rules that
turn the settings into render products. The rules cover the implicit
product, the vars umbra renders, and the samples per pixel and their
default. They also cover the data window and every check of a product. The
function takes a plain description of the settings prim. The delegate
describes its synced Hydra prim. The coordinator node describes what
`bridge::usd` read. A test feeds one stage to both at several time codes.
The test holds the coordinator node's products equal to the delegate's. So
the coordinator node converts the settings its render nodes render.

Some values only a camera gives: each product's worldToCamera and
worldToNDC, and its file's pixel aspect ratio. They come from the commit
of the frame (`kCommitted`) by the first render node to commit it.

Each bracketed step in the diagram is a phase. The `ProgressPhase` of core
times a phase once where it runs, from its start to its end. It reports the
phase to the app's sink, which writes its line on stderr
([0023](adr/0023-phases-are-timed-and-reported.md)). A render node's phases
go into its session's frame statistics
(`include/umbra/contract/metric/frame_statistics.h`). The render node sends
them to the coordinator node once the frame is over (`kFigures`). What they
hold is in **Figures**, in [Level 2: a coordinator node and its render
nodes](#level-2-a-coordinator-node-and-its-render-nodes).

The sync's figures come from its prims. Two reads of the clock time each
prim's sync. The counter the prims share
(`include/umbra/render/frontend/delegate/sync_counter.h`) sums these times
per type of prim across Hydra's threads, as work. The counter also sums the
dicings.

The coordinator node times what it does itself:

- each product frame's render, from its first pass handed out to its last
  folded;
- the product frame's denoise;
- the product frame's write, whose IO comes from an `IoMeter` of core
  (`include/umbra/base/machine/io_wait.h`).

The coordinator node reports a frame once the frame is written and every
render node that rendered it has sent its figures, or is gone
(`include/umbra/coordinator/run/frame_report.h`). The report has three parts:

- the frame's summary line, at info;
- the frame's hints;
- the frame's file of the stats report (`apps/umbra/stats_report.h`).

`bridge::json` serializes the stats file, and parses it back for `umbra
stats`. The coordinator node writes it to `stats.<frame>.json` in the run
directory, beside the frame's images. It writes the file whole to a
temporary file, then renames it over its name. So no reader sees half a
frame. A resumed run replaces only the files of the frames it renders again.

The same figures feed the hints
([0025](adr/0025-a-run-ends-with-measured-hints.md)). When the figures show
that the render waited on something outside umbra, a hint says which
setting of the system would lift the wait. When they show that a setting of
umbra's held the render back, a hint says which value would lift it. The rules live in `metric`
(`include/umbra/contract/metric/hints.h`). They are one pure function from a
frame's statistics and the state of the system to the hints they fire.

A `SystemMeter` of core (`include/umbra/base/machine/system_figures.h`)
gives the state of the system. It starts as the frame starts, and the
coordinator node reads it as the frame ends. It holds these figures:

- the major faults;
- the cgroup's memory and CPU limits;
- the times umbra reached those limits, and the time they throttled umbra;
- the CPUs umbra may run on;
- the cgroup's CPU and memory pressure, and the CPU time it used. These
  are the figures the live progress shows while a phase runs
  ([0074](adr/0074-the-progress-shows-the-machines-io.md)).

Each figure comes from a file of umbra's cgroup v2 or from a system call,
never on a device's thread.

The coordinator node evaluates the rules on its own machine's figures and on
each render node's. A hint on a render node's figures names that render
node. Two kinds of rule read more than these figures:

- The network rules read figures per render node's connection. They read
  the TCP segments sent to the render node and sent again, from the
  connection's `TCP_INFO` (`Connection::link`). They read the largest size
  each end's kernel lets the connection's buffers grow to. They set these
  against the time the render node's devices waited while its films went
  out (see **Figures** in
  [Level 2: a coordinator node and its render
  nodes](#level-2-a-coordinator-node-and-its-render-nodes)).
- `too-few-passes` sets the frame's passes against the devices the frame's
  render data fit.
- The IO rules read the file system of the phase's file
  (`include/umbra/base/machine/file_system.h`): a local disk, a network mount or
  an other mount, from the type of its mount in `/proc/self/mountinfo`.
  The render node reads the scene's, and sends its kind and type with its
  figures. The coordinator node reads each product's, and the checkpoint's.
  They read the larger of two times blocked: the cgroup's IO pressure, and
  the sampled time of the resource the file is on. The pressure misses a
  wait on a FUSE or virtiofs mount. So each process samples its own threads
  for a sleep in a read, a write or a sync on such a mount
  (`include/umbra/base/machine/wait_sampler.h`,
  [0076](adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md)).
- `device-throttled` sets each device's render time against the time its
  render node's heartbeats said it was slowed down.
- `device-share` sets each device's passes against those of its render
  node's fastest device, among the devices the frame fit. Its threshold comes from the
  combined case of `BM_Render`, which renders on a CPU and a GPU at once
  ([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
- `checkpoint-io` reads the IO of each checkpoint the coordinator node wrote
  since the frame before was reported, as `write-io` reads a product's.

The frame's line of the report carries what fired, under `hints`. Each
finding is logged once. umbra never changes the system, and runs none of
the commands a hint suggests. Each hint, with what fires it, is in
[apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#hints-at-the-end-of-a-run).

### Suspending, cancelling and checkpoints

`umbra render` suspends, cancels and checkpoints its run on the coordinator
node's side ([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md),
[0035](adr/0035-only-the-render-node-renders.md)). Its signal handlers set
the run's `RunControl`
(`include/umbra/coordinator/checkpoint/checkpoint.h`). The coordinator node
reads the `RunControl` each round. The render node of its fork ignores the
signals. The coordinator node holds the checkpoint's films itself, and asks
no render node for one. What the user sends and sees is in
[apps/umbra/README.md](../apps/umbra/README.md#suspending-and-cancelling-a-render).

```text
 signal handler ── SIGTERM, SIGTSTP: suspend ─┐   RunControl, atomics: the
                ├─ SIGINT: count ─────────────┤   first request wins; once
                └─ once the run stops: write  │   it stops, signals change
                   "already suspending; Ctrl-\ │   nothing
                   ends at once", or          │
                   "already cancelling; …"    │
                                              ▼
 coordinator node's thread, each round (between two folds):
   CancelConfirmation, on the coordinator node's clock: a new interrupt starts
     a pending cancel for 5 s, its countdown on the progress line ─► a
     second within them requests the cancel; none, and it lapses
   RunControl: cancel ─► kEnd, close ─► delete `checkpoint`
               suspend ─► no block from now on; kStop to every render
                 node, and to each that joins ─► each sends its films,
                 which fold, and leaves (kBye), or is lost ─► none left:
                 the frame before written ─► write `checkpoint`
   last render node gone, no cluster ─► the frame before written
     ─► write `checkpoint` ─► the run fails, resumable
   the frame before could not be written ─► write `checkpoint`, of that
     frame ─► the run fails, resumable
   interval past, the frame before written whole ─► copy each product's
     current buffer and its folded ranges ─► checkpoints' thread
     (src/coordinator/run/checkpoints.h) writes `checkpoint` while the
     coordinator node answers its render nodes
```

A run is running until it completes, is suspended, is cancelled or fails.
The signal handlers are installed once the run directory exists. They only
store the request in the `RunControl`, an atomic:

- SIGTERM and SIGTSTP request a suspend.
- SIGINT is only counted.
- Once the run suspends or cancels, a signal changes nothing. The handler
  says so with `write(2)`.
- Only SIGQUIT ends umbra at once.

Each round, the coordinator node's `CancelConfirmation`
(`include/umbra/coordinator/run/cancel_confirmation.h`) reads the count on the
coordinator node's clock:

1. A first SIGINT starts a pending cancel for 5 seconds. A countdown shows
   it as the progress notice (`diagnostic::SetProgressNotice`). The app shows
   the notice at the end of the progress line, or as one log line off a
   terminal.
2. A second SIGINT within the 5 seconds requests the cancel.
3. Without a second SIGINT, the cancel lapses. The next SIGINT asks again.

A suspended run and a cancelled run end differently:

- Suspended, the coordinator node writes the checkpoint once more. It says
  that the same command resumes the run, and the app exits with 75.
- Cancelled, the coordinator node deletes the checkpoint, and the app exits
  with 130.

From the moment a suspend is requested, no block goes out. That holds
even for a block that the fold ending a product would answer. Render nodes
stop on what they hold, and each device finishes the batch it renders.
They leave once their films have gone (`kStop`, then `kBye`).

A checkpoint holds each product film's current buffer (`ProductFilm`): the
passes folded into it, with their ranges. The film's count plane is a part
of its own, beside its vars' parts (`umbra:samples`). The coordinator node
copies the films between two folds, on its own thread, which alone folds.
The render nodes hear nothing of it. Every film carries the ranges of passes
its means average (`PassRanges`,
`include/umbra/contract/film/pass_ranges.h`). So a checkpoint knows exactly
which passes it holds.

Frames render one after another
([0036](adr/0036-frames-render-one-after-another.md)). A checkpoint holds
one frame, the current one. While the frame before is written, two rules
hold:

- A periodic checkpoint that falls due waits for the write to end.
- The checkpoint of a suspend, or of a run without render nodes, is
  written once the write has ended.

A product whose product film the write still held then holds no pass. If
the run was resumed, it holds its resumed checkpoint's passes instead.

So a frame is in its files or in the checkpoint, and a failed write keeps
it so:

1. The write's thread frees a product film only once the product is in its
   file. So no periodic checkpoint of the next frame replaces the last one.
2. The coordinator node finds the failure at its next round.
3. The coordinator node writes the checkpoint of the frame that failed
   (`FrameWrite::CheckpointOfFailed`, `src/coordinator/run/frame_write.h`).
4. The coordinator node reports no such frame, and ends the run with the
   write's error.

In that checkpoint, the products written before the failure hold no pass.
Their films are the next frame's by then, and the products are rendered
again. The product that failed, and those after it, hold their films,
folded whole. They are only written. What the next frame had rendered is
given up.

`checkpoint` (`include/umbra/coordinator/checkpoint/checkpoint_file.h`)
writes the parts through `bridge::oiio`. It writes them beside the last
checkpoint, and renames them over it. Every header holds the run's identity:

- umbra's version and commit;
- the scene and the settings;
- the SHA-1 of every layer the coordinator node digested as it opened the
  stage.

The identity holds no texture, since the coordinator node reads none.

The coordinator node's request and figures carry the checkpoints:

- `RunRequest::checkpoints` says where and how often. The interval is 15
  minutes of the coordinator node's clock
  (`run::kCheckpointInterval`).
- `RunRequest::control` is the `RunControl`.
- `RunFigures::stopped` says how the run ended. The app maps it to 75 or
  130.
- `RunFigures::checkpoints` holds the writes' figures.

### Resuming a run

`umbra render` continues the run whose checkpoint is in the run directory
([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md),
[0030](adr/0030-a-run-writes-into-its-own-directory.md),
[0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)). It
finds the checkpoint there before anything slow. The resume runs on the
coordinator node's side (`RunCheckpoints::start`). Before it renders, the
coordinator node logs three things at info:

- the run directory;
- the frame it resumes at;
- how many passes of each of that frame's products the checkpoint holds.

What the user sees of it is in
[apps/umbra/README.md](../apps/umbra/README.md#resuming-a-render).

```text
 coordinator node: read `checkpoint` ─► CheckSameRun, FirstFrameToRender
   ─► refusal: kFailedPrecondition, "the checkpoint cannot be resumed: ..."
 each product frame of the checkpoint's frame:
   check its file, samples, data window and vars ─► PassLedger(spp, held)
   its films start ─► ProductFilm::Resume: the checkpoint's counts, means
   and ranges are the current buffer ─► the render nodes' films fold into it
```

`checkpoint` (`include/umbra/coordinator/checkpoint/resume.h`) reads the
checkpoint back through `bridge::oiio`'s multipart reader. The coordinator
node refuses the checkpoint at the first part of the run's identity that
differs from the current run's. No option overrides the refusal. The films'
samples are of the scene the checkpoint was rendered from, so they cannot
serve a different one. The coordinator node also refuses a checkpoint it
cannot read the same way. A refusal is a usage error that says to remove the
run directory. The run directory, the checkpoint included, stays as it was.

The plan's frames before the checkpoint's frame are skipped. The
checkpoint's frame is the current frame that every render node's `kRun`
names. The stats report writes the files of the frames the run renders.
It replaces the checkpoint's frame's file. The command line's frames name
the run directory, and the run finds it again by that name. So each task
of a render farm resumes its own run.

Each product frame's ledger (`include/umbra/contract/pass/pass_ledger.h`)
starts with the checkpoint's passes folded. So its counter hands out only
the other passes:

- The missing passes may be one range up to the samples per pixel, as
  after a suspend. Then the counter starts at that range.
- The missing passes may have gaps, as a crash's periodic checkpoint
  leaves them. Then the `pass::PassCounter` that the ledger holds
  (`include/umbra/contract/pass/pass_counter.h`) cuts each block at the end of
  the gap it falls in. So no block spans a held pass.

The fold (`include/umbra/contract/film/product_film.h`) starts from the
checkpoint's film, as if one film of those passes had folded. A product
the checkpoint holds whole ends at once. A product's progress starts from
the passes held. Every pass thus reaches the fold exactly once. The
count-weighted mean is the image of a run that never stopped, up to the
rounding of the fold. The render nodes that render the rest, their number
and the cluster need not be the first run's.

### A commit

```text
 delegate                          device (each, on its own host thread,
 ────────                          once the render node commits the
                                   frame)
                                   ─────────────────────────────────────
 build the change set
   from host copies and ledger
 update the ledger
 the frame in progress takes the
   change set, and holds it until
   the render node commits it ───► apply the ids: drop removed, check
                                     updated, add new
                                   copy what changed into its own memory
                                   keep, refit or rebuild each
                                     acceleration structure
                                   rebuild the TLAS
                                   count its figures; the last device
                                     ends the commit's phase and has the
                                     frame release the host copies
 before the next sync, a frame ◄── done (or the render halted)
   no device will commit
   releases them
```

Every device commits on a host thread of its own, once the render node
commits the frame. The render node commits a frame once the frame before
is finished and its coordinator node announces this one
([0036](adr/0036-frames-render-one-after-another.md)). The change set is
read only during the commit. After the commit, a device holds everything
it renders from, and reads nothing else while it renders.

The change set views the host copies. So the host copies live until every
device has committed the frame. The frame in progress that owns the change
set (`src/render/frontend/session/frames_in_progress.h`) releases them:

- The last device to commit has the frame in progress release them, on
  that device's thread.
- Some device may never commit, as when the frame was not handed to the
  devices or the render halted. Then the next frame releases them as it
  begins. It does so once no device can still read them, and before its
  sync writes them.

As it commits, each device counts its own figures
(`include/umbra/contract/metric/commit_figures.h`):

- the bytes its allocations hold after the commit;
- the bytes it copied;
- its structures kept, refitted and rebuilt;
- its TLAS's instances;
- the time of each part.

A CPU device counts what Embree allocates for it, through Embree's memory
monitor. The monitor charges each allocation to the device whose arena
makes it. Once that device has gone, the monitor charges an allocation to
no device, even when a oneTBB pool thread of its arena lingers. A GPU
device counts the CUDA memory umbra allocates on its GPU. It hands its
figures back across the module's ABI as plain data.

As each device commits, the frame in progress keeps its figures. The last
device to commit reads them into the frame statistics, on its own thread.
The commit's info line ends with the bytes held, summed over the devices.
Each device's figures go to the debug log, one line per device.

### Sample passes from one counter

```text
 coordinator node: each product frame's ledger hands out blocks of passes,
   0 up to the product's samples per pixel

 render node: the product's counter, fed by its blocks (BlockFeed)
 cpu0 ── take batch (~100 ms) ─► render into its device film ─► take batch ─► …
 cpu1 ── take batch (~100 ms) ─► render into its device film ─► …
 gpu0 ── take batch (~100 ms, in waves) ─► render into its device film ─► …
              │ a partial film due, or a device waiting for passes:
              │ after the batch rendering, each hands its device film over
              ▼   and restarts it at zero passes
 partial film: the hand-overs merged, weighted by count ─► coordinator node,
   which folds it into the product film
```

A sample pass is one sample of every pixel. Pass s draws sample s of each
pixel's sequence at the frame. So a pass computes the same on any device
and on any render node
([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)).

Each device takes batches of passes from its product's counter. The blocks
the coordinator node hands its render node feed that counter. A faster
device simply takes more. A device film holds the running mean of its
device's samples, and each pixel's count of them. The merge into a partial
film weighs each pixel by its counts. The coordinator node's fold of the
partial films does too. The result is the mean of every sample of the pixel.

A batch lasts about 100 ms on every device (`kBatchTarget`,
`include/umbra/contract/pass/batch_size.h`). Its size follows these rules
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)):

- A device's first batch of the run is one pass.
- Each later batch is the target over the device's time per pass. That
  time is the device's time per sample, one pass of one pixel, times the
  product's pixels. An exponential moving average smooths it. The device
  keeps it from one product and one frame to the next.
- A batch holds at most what the feed holds at hand.
- While other devices take from the product, a batch holds at most the
  device's share of what the feed holds. The share is ⌈L·r/(r + R)⌉, for L
  the passes at hand, r the device's rate and R the others' summed rate.
  Until every device that takes shows a time, it is one part in 2D, for D
  devices. So no device takes the last passes while the others wait.
- A device of time per pass t takes b passes only if b·t ≤ E(L − b)
  ([0078](adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md)).
  E(k) is the time the other devices need to end the batches they render,
  then k whole passes (`other_devices.h`). Each device shows its time, and
  when its batch ends, to the others in the counter's `Takers`, lock-free.
  The fastest device, and a device alone, have no such limit.
- A device the limit gives no pass steps aside. It leaves a counter of its
  own. On a feed, it hands its film over, as before any wait, and waits
  until a block arrives, the passes at hand run out, or the devices that
  take change. The last device that takes never steps aside. So the
  product's tail is the faster devices' last batch.
- The render pass tells each counter how many devices take from it. A
  device that starts a product before all of them have joined cannot tell
  how fast the rest will go. Its first batch of the product is then one
  pass.

The cut of the passes changes from run to run. How the running means round
changes with it. An image is the same up to rounding, on one device too.

The products of a frame overlap on the devices:

```text
 cpu0 ── product 0 ─────────┐── product 1 ──────────────────┐── product 2 ── …
 gpu0 ── product 0 ───────────────┐── product 1 ─────────────────┐── …
                                  └─► host: product 0's last partial film
                                      goes, while the devices render
                                      product 1
```

Each product has its own counter, and each device its own film of it. A
device that finds no pass left in a product moves to the next at once. The
devices that hold the product's last batches finish them meanwhile. No
device waits out the product's tail
(`include/umbra/device/pipeline/frame_render.h`).

Each device's host thread renders the products in order. It leaves a
product whose feed holds nothing for one whose feed holds passes. It comes
back when the product is given passes again, as when a lost render node's
passes return. The render node finishes the products in order. Once every
device has left a product for good, the product's feed has ended. Its last
partial film then goes, while the devices render the later products.

A product's render phase starts on the first device that reaches it. Its
progress line shows once the products before it are finished, so one line
is drawn at a time. Its time runs from that start to the last device's
return.

A device that fails halts every device of its render node. The counter of
every product not finished stops, and each device finishes the batch it
renders. No device then commits a frame or starts a product it has not
started. The error names the device.

A GPU that fails as it renders, with an error other than "out of memory",
sits out the rest of the run instead
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
It tells its counter the passes it lost: those in its film since its last
hand-over, and the batch it was rendering. The counter's feed sends them
back to the coordinator node, which hands them out again. The GPU commits
no later frame. Its render node counts it as sat out, as a device out of
memory. The GPU halts the render as any device does in four cases:

- it ran out of memory as it rendered;
- its counter has no feed that takes passes back, as a counter of its own;
- no other device of its render node is left in the run;
- the render is already halting.

Frames do not overlap on the devices
([0036](adr/0036-frames-render-one-after-another.md)):

```text
 host ── sync N+1 ───────────────┐            ┌─ sync N+2 ─ …
 cpu0 ── N: product 0 ── product 1 ─┐ commit N+1 ── N+1: product 0 ── …
 gpu0 ── N: product 0 ── product 1 ─┘ commit N+1 ── N+1: …
```

The host syncs frame N+1 while the devices render N, and holds it from them.
Once N is finished and the coordinator node announces N+1, the render node
commits N+1 on every device. It does so through the frame pipeline
(`FramePipeline`, `include/umbra/device/pipeline/frame_render.h`). The
pipeline's device threads persist across the frames. No device ever holds
two frames. Each frame in progress owns its passes, films and render
buffers. They are created for it and destroyed once it is finished
(`src/render/frontend/session/frames_in_progress.h`).

### A distributed render

```text
 coordinator node: umbra render --cluster=studio   render node: umbra join --cluster=studio
 ───────────────────────────────────────────────   ───────────────────────────────────────────────
 listen on every address, or --interface's         search for the coordinator node of studio by mDNS
   and the loopback; announce studio               (see Finding the coordinator node); one at an
                                                     address of its own: connect to 127.0.0.1
 accept: welcome, number 1, 2, ...  ◄───────────── hello: build, host
 challenge: has a token, nonce Nc   ─────────────► answer: has a token, nonce Nr,
 check the proof in constant time   ◄─────────────   HMAC(token, Nc ‖ Nr ‖ hello)
 verdict: accepted, HMAC(token,     ─────────────► check the coordinator node's proof
   Nr ‖ Nc); or refused, saying why
 kRun: scene, settings, frames,     ─────────────► open the stage by the same path [load]
   the frame in progress
 accept when its stage is the       ◄─kReady────── devices, the stage's identity
   coordinator node's (kAccepted), refuse
   saying what differs (kRefused)
 kFrame N, its products' paths      ─────────────► commit N, synced ahead, on each device
                                    ◄─kCommitted────── each device fit or sat out; each
                                                     product's view of N
 blocks of rate × T passes, and T,  ◄─request────── while it holds fewer passes than its
   T chosen from its films' costs   ──block───────► devices that fit; devices render them
 kFilmSend once the product film   ◄─ready──────── a partial film due every T of its
   is free                          ──send────────► last block, by swap and zero, header
 fold it; its cost, from kFilmSend  ◄─chunks───────   then chunks
   to its fold, chooses T again
 kFrame N+1, and N's write          ─────────────► commit N+1, sync N+2
                                    ◄─kFigures────── N's figures
 heartbeats both ways, every second
 kEnd, after the last frame         ─────────────► its last figures; destroy the devices;
                                                     search for the next coordinator node
 SIGINT or SIGTERM on the render node: its devices finish their batches, its
   films go out, then kBye with its figures; it exits
```

A distributed render is one coordinator node and the render nodes that join
it. It works the same on one machine and on several. `umbra render` forks a
render node of its own, unless `--devices=none`. Every render node of its
cluster, `umbra join`, joins it too. [Level 2: a coordinator node and its
render nodes](#level-2-a-coordinator-node-and-its-render-nodes) tells what
each side does. It covers the identity check, the blocks, the films and
their fold, losses and leaving, and figures and progress. The messages are
in `include/umbra/network/protocol/protocol.h`.

Before the run, a cluster with a cluster token admits only the machines
that hold it
([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)):

- After the welcome, each end proves it holds the cluster token. The proof
  is the HMAC-SHA-256 of the other end's nonce, drawn for this connection
  (`include/umbra/network/transport/token.h`).
- So the token never crosses the network. An answer recorded on one
  connection is worthless on the next.
- Both ends refuse a token on one end alone, or a wrong proof. Each names
  why.
- Without a token on either end, the cluster is open. Both commands warn
  of it at startup.

The token comes from `UMBRA_CLUSTER_TOKEN`, or from the file of
`--cluster-token-file`. Only the file's owner may access it. `umbra render`
reads the token before its fork, so its render node holds it too. The
traffic after the handshake is neither encrypted nor authenticated per
message. A cluster on an untrusted network runs inside a private network or
VPN. [apps/umbra/README.md](../apps/umbra/README.md#clusters) tells how a
cluster is set up and what its commands print.

`umbra join` (`apps/umbra/commands/join.h`) runs until SIGINT or SIGTERM.
For each coordinator node it finds, it does these steps:

1. It connects, and creates its devices.
2. It opens the stage through the render delegate
   (`apps/umbra/node_stage.h`).
3. It serves the run (`include/umbra/network/service/render_node.h`).
4. It destroys its devices with the stage, which frees the run's render
   data.
5. It searches again. It does so whether the run ended, it left, or its
   coordinator node was lost.

[Finding the coordinator node](#finding-the-coordinator-node) tells which
coordinator node it tries next, and which it does not try again. A signal
during a run asks the render node to leave cleanly. Its films go out first.
The coordinator node then hands out again what no film holds. A second
signal ends the render node at once.

### Encoding a movie

```text
umbra encode scene.usda                                     apps/umbra
  read the render settings and the products' names from     delegate
    the stage's layers, without payloads
  the run directories of frames in                          resume
    <root>/<scene>/<settings>: none, or one holding a
    checkpoint: usage error
  for each product with a frame token: its frames in        apps/umbra
    every run directory, the files its productName gives
    for some frame, refused when two run directories hold
    one; its layer (its denoised var, else its color
    var); and its movie <product>.mp4 beside the run
    directories; any movie that exists: usage error,
    naming each
  for each movie: read every frame's header; one rate,   movie, bridge::oiio
    window and aspect ratio, even size, evenly spaced,
    the layer present
  for each movie:
    each frame: read its layer into the     [measuring]  movie, bridge::oiio
      display window, convert it through                 bridge::ocio
      the ACES 2.0 HDR view to PQ, and
      measure its light levels
    open <product>.mp4.tmp with MaxCLL and MaxFALL       bridge::ffmpeg
    each frame: read and convert it again,  [encoding]   movie, bridge::ocio
      into Y′CbCr 4:2:0, and append it                   bridge::ffmpeg
    finish the movie, renamed over <product>.mp4         bridge::ffmpeg
    the movie's summary line                             apps/umbra
```

Every check runs before the first frame is converted. So a usage error
costs only a read of the headers. The frames are read twice rather than
kept. The movie's static metadata must be in its header, before the first
picture. That metadata is known only once every picture is seen. So a long
movie needs the memory of one picture.

The rate is `framesPerSecond` over the time codes between two frames, as
exact fractions. The command lists the frames missing between the first and
the last. libaom encodes on its own threads, at a fixed constant quality.
The two bracketed steps are phases of the progress, "Measuring <movie>" and
"Encoding <movie>" ([0023](adr/0023-phases-are-timed-and-reported.md)).
[apps/umbra/README.md](../apps/umbra/README.md#making-a-movie) gives the
command's options, and what makes a sequence of frames a movie.

### Finding the coordinator node

```text
 coordinator node: umbra render --cluster=studio   render node: umbra join --cluster=studio
 ────────────────────────────────────────────────  ───────────────────────────────────────────────
 open the mDNS sockets, listen on a TCP port       open the mDNS sockets
   and on the loopback
 probe for studio._umbra._tcp.local ×3, 250 ms     query _umbra._tcp.local after
   an answer: fatal, naming its machine              20-120 ms, then 1, 2, 4 s ... 1 h
 announce ×2, 1 s apart (SRV port, A, TXT) ──────► found: SRV host and port,
 answer queries from a thread of its own             the source address to connect to,
 while the frames render                             127.0.0.1 when it is its own
                                                   refresh at 80-95% of the SRV's TTL
 the run ends: goodbye, TTL 0 ───────────────────► withdrawn; search for the next
```

Both halves live in `discovery`
([0024](adr/0024-workers-find-their-coordinator-by-mdns.md),
[0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).
Each half is a state machine. It takes the time and the messages heard as
arguments, and says what to send and when. A driver runs it over the
sockets of `bridge::mdns`.

The coordinator node probes on the main thread, before it opens the stage.
So a taken name stops it early. Then the announcer's thread announces and
answers until the render returns. The goodbye leaves as the announcer is
destroyed, whether the render succeeded or not. Probing follows RFC 6762.
Two coordinator nodes that probe at once break the tie by comparing their
records. The loser probes again, and draws the winner's answer.

The finder is the render node's search. It runs on the render node's main
thread until SIGINT or SIGTERM. It hands back a coordinator node once one is
known and its wait has passed:

- After a failed try, the finder waits 1 s, then 2 s, 4 s and so on up to
  30 s. It listens on meanwhile.
- A new coordinator node is tried at once.
- A coordinator node the render node joined is not offered again until the
  render node leaves it, or the coordinator node withdraws or expires.

The records do not say which build of umbra a coordinator node is. So the
render node tries every coordinator node of its cluster. The handshake tells
builds apart. A coordinator node of another build refuses the render node
there, and each end names both builds
([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md),
[0057](adr/0057-the-protocol-has-no-version-of-its-own.md)). A coordinator
node of another cluster token refuses it too. So does a coordinator node
whose stage differs from the render node's, once the render node has opened
it. The render node then warns once. It does not offer that coordinator node
again until the coordinator node withdraws or expires, or another takes its
place.

The coordinator node always listens on the loopback, 127.0.0.1
(`transport::TcpListener`):

- Without `--cluster`, it listens there alone, at a port the system
  chooses, for the render node of its fork.
- With `--interface`, it listens on the loopback on a second socket, at the
  port it announces.
- Otherwise it listens on every address, which includes the loopback.

A render node may find the coordinator node at one of its own machine's
addresses. It then connects to 127.0.0.1 instead. So a render node beside
its coordinator node is reached over the loopback, forked or started by
hand.

### The farm's engine

penumbra's engine holds a render farm's queue
([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md),
[0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). A job
comes to the engine resolved. Its image digest, its tasks, their frames and
their run directories are given. The engine refuses only what its own state
shows: a job whose run directories belong to a job still in the queue.
Every change to its state is one transaction under one lock, in one
process. Nothing else connects to its database.
[apps/penumbra/README.md](../apps/penumbra/README.md) tells how a farm is
set up and used.

```text
client                       engine (penumbra/engine/)                 agent of a host
  POST /jobs ──────────────►  refuse busy run directories (409)
                              insert the job and its tasks, queued
                                                     ◄──────────────── introduce: name, CPUs,
                              refuse another version (409)               GPUs, memory, version
                              welcome: H, F, grace, mounts ──────────►
                                                     ◄──────────────── take
                              the first queued task: oldest job,
                                front first, then frame order;
                              none if the host is disabled,
                                quarantined, lacks a mount or runs
                                one already
                              an invocation, running; the task's
                                umbra arguments and image ──────────►
                                                     ◄──────────────── heartbeat every H: the
                              append its output to                       invocation's new output,
                                <data>/output/<invocation>.log           the mounts it lacks
                              answer: stop it?, the active images ───►
                                                     ◄──────────────── report: exit status, or
                              0 completed; 75 queued again first         the host's own fault
                                (or stopped); 1, a signal: retried
                                up to 2 times, then failed; 2 failed;
                                130 cancelled; a fault: queued again
                                first, the host quarantined at K
                              acknowledge ───────────────────────────►  remove the container
every second: sweep
  an invocation whose host was silent for L: lost, its task queued
    again first of its job, no retry counted
  a job finished longer than the retention ago: forgotten, its output
    deleted
```

A task's queue position orders by three keys:

1. Its job's id.
2. Whether it was queued again after a suspend or a loss. That puts it
   first of its job.
3. Its place in the job's frames.

There are no priorities and no preemption.

A stop takes a job's queued tasks out of the queue, and marks its running
ones. Their agents learn of the stop from the answer to their next
heartbeat. Each agent then suspends its task with SIGTERM. It sends SIGKILL
if the task still runs after the grace period. Whatever the exit status
then, the task is stopped and never queued again, unless it completed.

A job's state follows its tasks' states, in this order:

- running while one task runs;
- queued while one waits;
- completed when all completed;
- failed when one failed or was cancelled;
- stopped otherwise.

A job is finished once no task is queued or running. Only a finished job is
forgotten.

The engine records events, each with its job, task and host. Every task
done, retried, lost, stopped or refused is an event. So is every host
joined, quarantined, disabled or enabled. `GET /api/v1/output` streams the
invocations' output and those events as they come. It reads what the farm
recorded every half second.

### A host's agent

`penumbra agent` runs on each host, as a container of its own. It uses the
rootless podman socket of a user of the host's own
([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). It
speaks podman's libpod REST API over that socket, at version 4.0.0
([0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md)). The
engine never connects to the agent. The agent calls the engine every
heartbeat period H, one step at a time.

```text
agent (penumbra/agent/agent.py)          podman (/v4.0.0/libpod)          engine
  introduce, until the engine answers ────────────────────────────────────► refuse another version
  every H:
    list its containers by label  ───► GET containers/json, label filter
      exited: report the status ────────────────────────────────────────► acknowledge
              remove it ─────────────► DELETE containers/<name>
      running: the invocation it runs (one an agent restarted finds)
    heartbeat: its new output ───────► GET containers/<name>/logs ───────► append; stop?
      stop ordered ──────────────────► POST containers/<name>/stop: SIGTERM, then SIGKILL
      images no active job uses ─────► DELETE images/<image>
    no answer for F: fenced; stop ───► POST containers/<name>/stop
    runs none, not fenced, no mount
      missing: take ───────────────────────────────────────────────────────► an assignment
        pull the job's image by digest ► POST images/pull (failed: a fault) ► report the fault
        start it ────────────────────► POST containers/create: host network and UTS,
                                         CDI nvidia.com/gpu=all, <mount> at <mount>,
                                         labels, <image> render ...
                                       POST containers/<name>/start
  SIGTERM: stop the invocation (75), report it, goodbye ──────────────────► the host offline
```

A container keeps its exit status until it is removed. The agent removes
it only once the engine has acknowledged its report. So an agent that
restarts loses no exit status. An agent that cannot reach the engine
reports the status later. An invocation runs as the container's root.
Rootless podman maps that root to the host's user. So the files umbra
writes on the farm's mounts are that user's.

## 7. Deployment view

```text
 ghcr.io/sergioffpc/umbra:X.Y.Z  (tags X.Y.Z, X.Y, X, latest)
 manifest list: signed, build provenance
 ┌──────────────────────────────────┬──────────────────────────────────┐
 │ linux/amd64 image                │ linux/arm64 image                │
 │ x86-64-v3                        │ armv8.2-a+fp16+dotprod+rcpc      │
 │ libumbra-gpu.so                  │ libumbra-gpu.so                  │
 │ signed, provenance, SBOM         │ signed, provenance, SBOM         │
 └────────────────┬─────────────────┴────────────────┬─────────────────┘
                  │                                  │
                  ▼ pulled on Linux x86-64 hosts     ▼ pulled on Linux arm64 hosts,
                                                       and by Podman on Macs

 host: Linux x86-64-v3 ─────────────────────────────────────────────────┐
 │                                                                      │
 │  container of the linux/amd64 image  (chiseled Ubuntu)               │
 │  ┌────────────────────────────────────────────────────────────────┐  │
 │  │ /opt/umbra/bin/umbra   (entrypoint, UID 65532, workdir /work)  │  │
 │  │ /opt/umbra/lib/        libumbra-gpu.so, OpenUSD and plugins,   │  │
 │  │                        libc++, oneTBB, Embree, OIDN, ...       │  │
 │  │ /opt/umbra/share/licenses/                                     │  │
 │  │ /opt/umbra/share/source/FFmpeg.tar.gz                          │  │
 │  │ /usr/share/bash-completion/completions/umbra                   │  │
 │  └───────────────┬──────────────────────────────┬─────────────────┘  │
 │                  │ -v "$PWD:/work"              │ --gpus all         │
 │                  ▼                              ▼                    │
 │   scenes and outputs on the host     NVIDIA driver: libcuda,         │
 │                                      OptiX runtime (mounted by the   │
 │                                      NVIDIA Container Toolkit)       │
 │                                                                      │
 │   NUMA node 0 ── cpu0      NUMA node 1 ── cpu1      GPU 0 ── gpu0    │
 └──────────────────────────────────────────────────────────────────────┘

 host: Mac with Apple M1 or later ──────────────────────────────────────┐
 │  Podman machine: Linux arm64 virtual machine                         │
 │  ┌────────────────────────────────────────────────────────────────┐  │
 │  │ container of the linux/arm64 image  (chiseled Ubuntu)          │  │
 │  │ /opt/umbra/bin/umbra, /opt/umbra/lib/ with libumbra-gpu.so,    │  │
 │  │ which finds no GPU: the VM passes none through                 │  │
 │  └───────────────┬────────────────────────────────────────────────┘  │
 │                  │ -v "$PWD:/work"                                   │
 │                  ▼                                                   │
 │   scenes and outputs on the Mac       cpu0: the VM's cores           │
 └──────────────────────────────────────────────────────────────────────┘
```

- **A render farm** is run by penumbra
  ([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). It
  has these parts:
  - One engine, `penumbra engine`, on any machine the hosts reach over
    HTTP. Its data directory holds its database and its invocations'
    output.
  - One agent, `penumbra agent`, on every host. The agent is a container.
    It gets the rootless podman socket of one of the host's users, the
    host's GPUs and the farm's mounts.
  - The agent runs each invocation as a container of the release image
    above, pinned by digest. The container runs on the host's network. It
    gets its GPUs through their CDI specification, and the farm's mounts
    at the same paths.
  - The users submit with penumbra's command line. They install it from
    the release's wheel with pipx. Their machines need podman for the
    job's dry-run.
- **The penumbra image**, `ghcr.io/sergioffpc/penumbra`, holds the engine
  and the agent (`docker/penumbra.Dockerfile`). Its tags are those of the
  release image: `X.Y.Z`, `X.Y`, `X` and `latest`.
  - The image is chiseled from Ubuntu, as the release image is: Python and
    the libraries it loads, with no shell, no package manager and no
    podman ([0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md)).
  - penumbra comes from the release's wheel. It lives in a virtual
    environment whose dependencies are pinned by hash.
  - penumbra runs as UID 65532 from `/var/lib/penumbra`, the engine's data
    directory.
  - The image compiles nothing. So the release workflow builds its
    `linux/amd64` and `linux/arm64` images in one build, the arm64 one
    under QEMU. [0029](adr/0029-linux-arm64-is-a-native-target.md) allows
    QEMU for an image that compiles nothing.
  - The image index is signed with cosign. It carries its SLSA provenance
    and SPDX SBOM.
- **The release image** holds umbra, the libraries it loads and their
  license texts. It has no shell and no package manager.
  - FFmpeg's libraries come with their source, as their LGPL asks.
  - umbra comes with its bash completion, for an image built on this one
    that has a shell.
  - Chisel slices cut its Ubuntu libraries
    ([0005](adr/0005-releases-are-a-chiseled-image.md)).
  - The image is a manifest list of two platform images, `linux/amd64` and
    `linux/arm64`. The release workflow builds each natively, on a runner
    of its architecture. `podman run` pulls the one of its machine
    ([0029](adr/0029-linux-arm64-is-a-native-target.md)).
  - Each platform image is signed with cosign. It carries its SLSA
    provenance and SPDX SBOM.
  - The manifest list, which the tags name, is signed too. It carries its
    SLSA provenance.
  - Both platform images carry the GPU module. The CUDA runtime is linked
    into the module ([0062](adr/0062-gpu-devices-on-both-architectures.md)).
- **The GitHub Release** of each `vX.Y.Z` tag carries no build of umbra.
  Its notes are the version's section of `CHANGELOG.md`. Its assets are:
  - for the manifest list, the Sigstore bundles of its build provenance
    (`umbra-X.Y.Z.intoto.jsonl`) and its cosign signature
    (`umbra-X.Y.Z.sigstore.json`);
  - for each platform image, the bundles of its build provenance
    (`umbra-X.Y.Z-<arch>.intoto.jsonl`) and signature
    (`umbra-X.Y.Z-<arch>.sigstore.json`), and its SBOM
    (`umbra-X.Y.Z-<arch>.spdx.json`);
  - for the penumbra image, the same three (`penumbra-X.Y.Z.intoto.jsonl`,
    `penumbra-X.Y.Z.sigstore.json`, `penumbra-X.Y.Z.spdx.json`);
  - penumbra's command line, the one binary asset. It is the wheel
    `penumbra-X.Y.Z-py3-none-any.whl`, which `pipx install <url>`
    installs.
- **Targets**: umbra and its toolchain and dependency layers build natively
  for two targets
  ([0029](adr/0029-linux-arm64-is-a-native-target.md),
  [0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). The processor
  of the build machine chooses the target. Each target has one baseline:
  - x86-64 at `x86-64-v3`;
  - arm64 at `armv8.2-a+fp16+dotprod+rcpc`. These are the Neoverse N1's
    features, with generic tuning. ISPC gets them as `--cpu=cortex-a78`
    for Open Image Denoise's kernels.

  The arm64 baseline lacks SVE, and the arm64 runners have it. The deps
  workflow fails when a library of the arm64 image uses SVE outside the
  functions it selects at run time.

  The toolchain, deps and release images are each a manifest list of a
  `linux/amd64` and a `linux/arm64` image. Runners of each architecture
  build them. The devcontainer pulls the one of its host. CI builds and
  tests umbra on the hosted runners of both architectures.

  Before any library initializes, umbra checks that the CPU has every
  feature of the baseline. It reads CPUID on x86-64 and the kernel's HWCAP
  bits on arm64. A missing feature stops umbra with a fatal line that
  names it, instead of an illegal instruction.

  The toolchain image carries the NVIDIA development stack on both
  architectures. The stack comes from the redist archives of
  `linux-x86_64` and `linux-sbsa`, with LLVM's NVPTX backend. The GPU
  module and the dependencies' GPU backends are built on both. CI
  compiles them on both without running them
  ([0062](adr/0062-gpu-devices-on-both-architectures.md)).
- **CPU devices**: one per NUMA node. Each device binds the memory policy
  of its oneTBB arena's threads to its node. So its copies, BVHs, film and
  everything else its batches read live in the node's memory. In a
  container, the default seccomp profile allows the binding only with
  `--cap-add SYS_NICE`. Without it, umbra warns and renders with its
  memory where the kernel places it.
- **GPU devices**: one per usable GPU. umbra links only the loader.
  1. The loader opens `libumbra-gpu.so` with `dlopen`, from `lib/` next to
     umbra's `bin/`. It does so when the module is installed and a usable
     GPU exists.
  2. The loader refuses a module whose ABI version is not its own. The ABI
     version is a hash of the headers that define the ABI: `module_abi.h`
     and every header of umbra's it includes. The build computes it
     (`cmake/UmbraModuleAbi.cmake`). So a module from another build, or
     from before a change to one of those headers, is not loaded.
  3. The module links the CUDA runtime statically. It calls the driver's
     OptiX, which compiles the module's embedded PTX when a device first
     renders.

  No other binary needs the CUDA driver.
- **tev** runs outside umbra. It runs on the host (`--display=tev`) or
  wherever a URL in `--display` points, `--display=tev://<host>[:<port>]`.
  No image carries it ([0082](adr/0082-viewers-run-on-the-host.md)).
- **Clusters**: a coordinator node, `umbra render --cluster=<name>`, and its
  render nodes, `umbra join --cluster=<name>`, each run umbra on their own
  machine. All the machines are on one local network that carries
  multicast.
  - The coordinator node's machine also runs the render node of its fork, a
    second process, unless `--devices=none`.
  - mDNS runs on UDP port 5353, to the group 224.0.0.251. It runs on every
    interface with IPv4 multicast but the loopback, or on the one
    `--interface` names.
  - The mDNS sockets set `SO_REUSEPORT`. So umbra shares the port with an
    `avahi-daemon` on the same machine.
  - The coordinator node listens on the TCP port `--port` names, or on one
    the system chooses. It listens on every address, or on the address of
    `--interface`, and always on the loopback. It announces the port.
  - Each render node opens one connection to the coordinator node there.
    From the coordinator node's own machine, it connects on the loopback.
  - Each render node renders on its own machine's devices. It creates them
    for each run and destroys them at the run's end.
  - Every render node opens the scene itself, by the path the coordinator
    node gives. So the scene's files must be at the same paths on every
    machine, on a file system they share.
  - The coordinator node alone writes the images.
  - Multicast does not cross a container's own network. So umbra in a
    container joins a cluster with `--network host`. It runs with
    `--uts host` too, so that its render node takes the machine's name.

## 8. Crosscutting concepts

### Host copies, change sets and device memory

The render delegate is the only place where scene data has umbra's types
and lives on the host. A host copy lives until every device has committed
the frame it was synced for, since the change set views it. A device never
reads a host copy while it renders. At the commit, the device copies what a
change set hands it into its own memory, and it renders only from there. So
a CPU device on another NUMA node, or a GPU, never reaches across the
machine ([0013](adr/0013-devices-render-from-their-own-memory.md)). Each
kind of prim has dense ids, so every device holds its prims in flat tables.

No allocator is passed around. No type is parametrized by one, and no
function takes one
([0064](adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md)).
Allocations use the C library's allocator. The thread's memory policy
decides where they land. A CPU device binds its arena's threads to its
node, so what they allocate and first touch is on that node.

Each device counts what it holds, all into `held_bytes`:

- its copies count their own bytes;
- Embree's memory monitor counts Embree's;
- a GPU counts its CUDA buffers.

Each device also splits `held_bytes` by kind, in `held_by_kind`
(`include/umbra/contract/metric/commit_figures.h`). The kinds are the host
copies' seven: points, indices, primvars, instances, materials, lights and
cameras. Then come textures, structures, films and paths. The kinds sum to
`held_bytes`:

- a CPU device counts each copy, its working memory and Embree's account
  under their kinds;
- a GPU names a kind as it allocates each buffer. The CUDA bridge counts
  each buffer under an account of its GPU, one per kind
  (`include/umbra/base/bridge/cuda/owners.h`).

The films and the paths are allocated at a device's first render. So they
count from the commit of the second frame on.

The last device to commit a frame reads the process's RSS. The host copies
are still held then. The render node sends that RSS, and the part of it
that no figure counts: the RSS less the host copies and the CPU devices'
held bytes. A GPU's bytes are not in the RSS, so they are not taken out.
The rest holds the USD stage, Hydra, OSL and what the libraries keep for
themselves.

A CPU device keeps its copies in a monotonic arena
(`src/device/cpu/copies.h`). One arena holds each group of a prim's members
that an update replaces together. The arena hands its arrays out of a few
chunks and frees them all at once. So a commit of many small prims makes
one allocation per group, not one per array.

### The hot path

The hot path is the integrator, from a pixel's camera ray to its color in
the film. Everything that allocates happens off it, at one of three times:

- at the commit;
- at a device's first render;
- between two batches.

What allocates is the copies, the acceleration structures, the films and
the samplers' caches. The ranges of passes a film holds grow as the film
gains them. They are not reserved up front for the samples per pixel asked
for.

Within a batch of sample passes, a CPU device renders each tile of pixels
from its first pixel to its last. That render is declared
`[[clang::nonblocking]]` (`src/device/cpu/render.cc`), and so is every
function it calls. The scheduler hands a batch's tiles out to a device's
threads, and that work is outside the hot path
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
Two checks enforce the rule
([0003](adr/0003-no-allocations-on-the-hot-path.md)):

- clang rejects a call to anything not declared nonblocking;
- the `rtsan` preset fails if a call allocates, locks or blocks at run
  time.

A bridge redeclares as nonblocking the library functions the hot path
calls.

### Errors and diagnostics

Errors are values. An operation that fails returns
`std::expected<T, Error>` and does not log. The caller that gives up
reports the error once, as `fatal:`. Diagnostics go to stderr, one line
each. `UMBRA_LOG` filters them by level and by component. Stdout carries
only results. umbra exits with 0 on success, 1 on failure and 2 on a usage
error ([0002](adr/0002-cli-diagnostics-on-stderr.md)).

Each library's bridge routes the library's own diagnostics into the same
log, as the library's component. The GPU module logs through the log
function the loader hands it (`diagnostic::LogHook`). `diagnostic` only
reports. Each enabled message, and each phase's begin and end, go to a sink
installed at run time. Without a sink, nothing is written. The sinks that
present them on stderr are `apps/umbra`'s
([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)).
[0023](adr/0023-phases-are-timed-and-reported.md) decides how each phase of
a render is timed and reported: at info, at debug, and in a JSON file per
frame.

A fatal signal (SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT) is reported on
stderr before it ends umbra. The report holds:

- the signal and its reason;
- the version and build;
- the stack, each frame with its object, its offset in the object, and the
  function it lies in, with its offset in the function;
- each object's build ID, from which `llvm-symbolizer` adds the file and
  line offline.

Abseil's symbolizer names the functions inside the handler. It reads each
object's symbol table, which umbra's builds keep though their symbols are
hidden. It demangles the names without allocating. `dladdr` names the
functions Abseil does not find, when the object exports them
([0034](adr/0034-stack-reports-name-their-functions.md)).

`main` installs the handler once for every command. The handler works as
follows:

1. It runs on the thread's alternate signal stack, so a stack overflow is
   reported too.
2. It uses only calls that are safe in a signal handler, and formats into
   a fixed buffer.
3. It unwinds with LLVM's libunwind, which reads the call frame
   information. So it walks through code without frame pointers.
4. It starts from the registers the signal interrupted. It does not walk
   through the handler and the kernel's sigreturn trampoline.
5. It finds the objects with `_dl_find_object`. Only `dladdr` and the
   unwinder may wait on the loader's lock. A ten-second watchdog bounds the
   report.
6. It restores the signal's default action and raises the signal again. So
   the core dump, the exit status and the run's checkpoint state stay what
   they would be.

SIGUSR1 writes the stacks of every thread on stderr, and umbra carries on.
SIGQUIT (Ctrl-\) writes the same, then dies of the signal
([0033](adr/0033-diagnostic-signals-are-handled-in-process.md)). The
render node that `umbra render` forks may write through its coordinator
node. Its SIGQUIT report then goes to the terminal itself
([A render](#a-render)). `main`
installs this handler beside the crash report's. Both write their frames
and objects alike (`stack_trace.h`). A thread can unwind only its own
stack, so the report takes these steps:

1. The thread that receives the signal lists the other threads from
   `/proc/self/task`.
2. It asks each of them with a signal of its own (`rt_tgsigqueueinfo`).
3. Each thread walks its stack into a slot of its own.
4. The first thread writes them all once they have answered, or after three
   seconds. It lists a thread that has not answered with `no answer`.

No lock is taken. The request carries the report's generation, so a late
answer never overwrites a later report's slot. The signals interrupt
blocking calls, which return `EINTR` even with `SA_RESTART`. umbra's own
calls retry on `EINTR`, so asking for the stacks never breaks a connection
([CONTRIBUTING.md](../CONTRIBUTING.md#interrupted-system-calls)).

### Bridges to third-party libraries

A bridge, `umbra::base::bridge::<dependency>`, makes one dependency
ergonomic for umbra. It shares among the modules the work of keeping umbra's
rules at that dependency's calls. For example, it turns a call that throws
into one that returns `std::expected`. A bridge is not a gateway. Any module
may call a dependency directly, and uses its bridge when the bridge offers
what it needs ([0032](adr/0032-a-bridge-is-not-a-gateway.md)). Only the
bridges and the render delegate are built with exceptions and RTTI. umbra's
logic stays outside the bridges
([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)). Each bridge
is described in [src/base/bridge/README.md](../src/base/bridge/README.md).

### Color

ACEScg is the reference color space. OpenColorIO, through its bridge,
converts every color the delegate syncs from the color space it was
authored in. It uses the config that `$OCIO` names, or else OpenColorIO's
built-in CG config ([0007](adr/0007-spectral-rendering-from-acescg.md)).

Light is carried as spectra. Each sample of a pixel draws the four
wavelengths of its path
([0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)). The
ACEScg color the path meets is uplifted to its spectrum at those
wavelengths. The observer reduces the spectra to CIE XYZ, which the film's
`color` holds. XYZ is what every device, the wire, the product film and a
checkpoint hold. A checkpoint says so, so a film of RGB is never resumed
into one of XYZ.

Each device holds its own copy of the tables this reads, the uplift's and
the observer's. They take about 1.2 MB. umbra computes them as it builds,
and embeds them in the executable and in the GPU module
(`src/render/backend/spectrum/README.md`). The coordinator node turns XYZ into ACEScg in
one place, `image::ShowPlane`
(`include/umbra/coordinator/image/film_color.h`). It does so before the
denoise, the display and the product's file. The file's `chromaticities` say
that its colors are ACEScg. The render vars that hold no light, the albedo,
the depth and the normal, are kept as they are.

Movies leave ACEScg
through the config's display `Rec.2100-PQ - Display` and its view
`ACES 2.0 - HDR 1000 nits (P3 D65)`
([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). Color
spaces, the config and the transforms between them are explained in
`include/umbra/base/bridge/ocio/ocio.h`.

### Materials

A material reaches the delegate as a Hydra material network. Its nodes are
MaterialX nodes, UsdPreviewSurface or OSL shaders. It leaves the delegate as
a neutral network: nodes, parameters and connections in umbra's types, with
its colors in ACEScg. Some meshes have no material, or one that does not
translate. Such a mesh renders with its `displayColor`, or else with 18%
gray ([0008](adr/0008-materials-cross-as-neutral-networks.md)). The material
model is explained in `include/umbra/render/frontend/delegate/material.h`.

### Math

umbra's code names umbra's math types, those of the `math` module,
`umbra::base::math`. Points, vectors, directions, normals and transforms are
typed by their coordinate space
([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)). 2D
values, projections, boxes and rotations are typed so too
([0067](adr/0067-the-rest-of-imath-carries-its-space.md)).

Imath is the framework underneath, from the delegate down to the GPU
kernels. nvcc compiles Imath's `IMATH_HOSTDEVICE` functions for those
kernels. No module but `math` and the bridges names Imath, and
`checks/imath.py` checks it. Gf types stay at the Hydra boundary. The
delegate converts them where it reads them. Some libraries fix a layout,
such as Embree, OptiX and OpenEXR. umbra converts at each such crossing
([0019](adr/0019-imath-is-the-math-framework.md)).
The rules are in [CONTRIBUTING.md](../CONTRIBUTING.md#math).

### Single-source code

Single-source code is written once and runs on every device. It covers:

- the sampler;
- a path's wavelengths and their reduction to a color;
- camera rays;
- the pixel filter and the film's accumulation;
- the lights and their sampling;
- the path tracer's light.

It is marked `UMBRA_HOST_DEVICE`. clang compiles it for the CPU devices and
nvcc for the GPU module. It lives in the modules of the render backend:
`sampler`, `density`, `spectrum`, `camera`, `pixel`, `light`, `material` and
`integrator`. The devices stand on them. Each device backend supplies only
the trace of a ray
([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)).

The path tracer is written so too, as wavefront stages joined by path queues
([0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)).
What a wavefront stage computes for one path is single-source, except
intersection and OSL shading. How the paths are laid out, queued and
scheduled is each device backend's own code
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

### Determinism

A frame's image depends on three things alone: the stage, the frame, and
the frame's number in the run. It does not depend on the history of the
session that renders it. Take two frames on one CPU device: one synced
after the frames before it, in order, and one jumped to straight. They give
the same image, up to the order of the running means
(`tests/render/frontend/session/session_test.cc`).

The sampler is seeded by the pixel, the pass and the frame's number alone.
The coordinator node numbers the run's frames from 0, in the order of their
time codes. It announces each frame by its number. So every render node, and
a resumed run, draw the same samples of a frame. Two frames of a run draw
different samples.

The number is the run's own. The first frame of every run is number 0. So
the first frames of two runs draw the same samples. Two tasks of a penumbra
job are such runs, of one frame each by default. A frame rendered by a run
over other frames may draw other samples.

Dicing is a function of the frame's view. An id means something only inside
the process that gave it. Nothing a pass computes depends on an id's value
or order.

OpenUSD names a stage's native instance prototypes (`/__Prototype_1`, ...)
in the order composition registers them. That order varies from process to
process, unless `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` is 1. Render nodes
that open the same stage must agree on those names, so umbra requires the
variable. Before a command that does work (`devices`, `render`, `join`,
`encode`), `main` (`apps/umbra/main.cc`) checks that the variable is 1.
Otherwise it stops with a usage error that says why and how to set it.

umbra cannot set the variable itself. OpenUSD reads each of its settings
once, as its libraries load, before `main`, and keeps the value. So a
variable set in `main` reaches neither the process nor the child of its
fork. The devcontainer, the deps and release images, every test
(`umbra_add_test`) and the macro benchmarks set it.

### Threads

oneTBB is the one thread pool. Each CPU device renders on an arena bound to
its node. OpenImageIO and Open Image Denoise run on oneTBB too
([0001](adr/0001-onetbb-thread-pool.md)). Hydra syncs the prims in parallel
on oneTBB. The sync of a subdivision mesh refines its faces in parallel
within it.

On a render node, every device commits and renders from a host thread of
its own. That thread lives for the whole render (`frames` runs them). A
GPU's host thread sleeps while a batch runs, since the GPU module makes each
device's context with `cudaDeviceScheduleBlockingSync`. So it does not spin
on a core the CPU device could use
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
The render node's other threads are these:

- the thread that serves the run reads its connection;
- `frame` syncs and commits each frame;
- `films` sends its partial films;
- `heartbeat` posts its heartbeats, from the run on;
- `outbox` sends every small message posted, its devices' block requests
  and film requests included, so that no device waits on a send.

The render node's feeds share one lock. A device takes it before and after
each batch, only to read and update the feeds' state. Under it, the feeds
decide whether a partial film is due from the passes handed over. Each host
film keeps the count of its passes beside its own lock. So the feeds read it
without waiting for a device that hands its film over, and no device waits
for another's hand-over.

The coordinator node's threads are these:

- the thread that runs the render answers its render nodes;
- `accept` accepts render nodes;
- `heartbeat` posts its heartbeats to the outboxes;
- `outbox`, one per render node in the run, sends what the render's thread
  and `heartbeat` post to that render node, so that neither waits on a
  send;
- `send watch` watches the outboxes' sends;
- `write` writes each frame while the next renders;
- `checkpoint` writes its periodic checkpoints;
- `announcer` announces its cluster.

Each phase whose progress line is shown has a timer thread of the app's
sink that writes the line (`progress`).

Each process has one more thread while it meters a phase's IO, and while a
render node's devices render: `wait sampler`. It samples the other threads'
waits on FUSE mounts, every 10 ms in a metered phase and every 100 ms in a
render
([0076](adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md)).
A render node's heartbeat carries what its sampler caught. The coordinator
node's IO line counts those of the render nodes of its machine
([0077](adr/0077-a-hello-names-the-render-nodes-host.md)).

Every thread first configures itself (`thread`'s `thread_setup.h`). So does
every oneTBB pool thread as it enters a device's arena. A thread
configures two things:

- its floating-point configuration (flush-to-zero, denormals-are-zero);
- the alternate signal stack (`signal_stack.h`) that the crash report of
  `apps/umbra` runs on.

Each thread umbra starts then names itself after what it does (`progress`,
`accept`, `device-0`). An observer of an arena names the oneTBB pool
threads `tbb-worker-<n>`. It does so as they first enter the main thread's
implicit arena or a device's arena. A pool thread that only ever serves
another thread's arena, or a library's, keeps `umbra`. The main thread keeps
the program's name. `top -H`, a debugger and the thread stacks show these
names.

`umbra render` forks its render node before any thread starts, oneTBB's
included. Each of the two processes starts its own threads after the fork.
[A render](#a-render) says why.

### Safety

The compiler and the analyzers enforce the code's safety guarantees:

- no unchecked buffer access outside regions justified by a `// SAFETY:`
  comment;
- lifetime and nullability annotations;
- Clang Thread Safety Analysis;
- explicit conversions;
- sanitizers, which CI runs every night and on a release.

None of them sees the invariants that hold between structures. Examples are
the passes a ledger holds and the render nodes that hold them, or a film
and the write or send that reads it. `UMBRA_ASSERT` asserts such an
invariant where it lives, and it is on in every build. A broken invariant
ends the process with its line and a crash report. Without it, a frame
could be corrupted silently, or a run could hang.

The hot path uses `UMBRA_DEBUG_ASSERT`, which Release compiles out. The
public functions of the rendering modules state their contracts with it,
as `UMBRA_EXPECTS` and `UMBRA_ENSURES`. Examples are uniforms within
[0, 1], directions of unit length, densities above 0, and finite values
([0059](adr/0059-invariants-no-type-expresses-are-asserted.md)).

ClusterFuzzLite fuzzes umbra's own parsers of bytes from outside its
build. From the network, it fuzzes:

- the mDNS records decoder;
- the framing, handshake and cluster token's messages of a cluster's
  connections;
- the decoders of the messages of a run that cross those connections
  (`include/umbra/network/protocol/protocol.h`).

From files, it fuzzes the photometry and the TILT data of IES profiles, and
the parts of a checkpoint
([CONTRIBUTING.md](../CONTRIBUTING.md#fuzz-targets)). The rules are in
[CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules). The security
requirements they serve, the threat model and the assurance case are in
[docs/security.md](security.md).

### Formats that outlive a build

A cluster runs one build, and the handshake refuses a peer of another
([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)). So the protocol
between a coordinator node and its render nodes has no version. Any change
to its messages takes nothing but a new build
([0057](adr/0057-the-protocol-has-no-version-of-its-own.md)). A few formats
are read by another build, or by another program, than the one that wrote
them. They stay still from one build to the next, and a change to one is a
decision of its own. The line of `umbra render --dry-run` is not among
them: penumbra reads it from its own release, and refuses another build's.

| Format | Read by | Where | A change |
| --- | --- | --- | --- |
| The greeting's layout: the frame's header, the numbers of `kHello` and `kWelcome`, and the greeting's magic, role, render node id and build, then a hello's host ([0077](adr/0077-a-hello-names-the-render-nodes-host.md)) | Every build, to refuse another naming both. A build of 0.5.0 or earlier reads a hello with a host as no greeting | `include/umbra/network/transport/frame.h`, `include/umbra/network/transport/message.h` | One-way. Builds on either side of the change no longer refuse each other clearly |
| The mDNS service type, `_umbra._tcp` | Every build that browses the link | `include/umbra/network/discovery/cluster.h` | One-way. A render node no longer finds a coordinator node of an earlier build |
| The TXT keys of a coordinator node's build, `version` and `commit` ([0070](adr/0070-the-txt-record-says-the-build.md)) | People and their scripts, through `avahi-browse`. No program of umbra's reads them | `include/umbra/network/discovery/cluster.h` | Two-way. No build reads them |
| The run directory's file names: `checkpoint`, `stats.<frame>.json`, and the directory's own, `<a>-<b>` or `<a>-<b>x<step>` | penumbra, which reads a task's run directory ([0056](adr/0056-a-tasks-run-directory-decides-its-state.md)) | `src/coordinator/directory/`, `src/coordinator/checkpoint/`, `apps/umbra/stats_report.cc`, `apps/penumbra/penumbra/commands/run_directory.py` | Two-way. penumbra is released with umbra |
| The stats file's schema, its `schema` field | Scripts, run after run, and `umbra stats` of the same build | `apps/umbra/stats_report.cc`, [apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#reporting-a-renders-figures) | Two-way. `schema` is 1 while umbra is 0.X.Y, and a change keeps it. From 1.0, a change other than a new field bumps it |

A checkpoint is not among these formats. A resume demands the build that
wrote the checkpoint
([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)). penumbra pins
each job's image by digest, so that the job's resumes run that build
([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)).

### Builds and CI

Development and CI run through forge (`python3 -m forge`, `forge/`). forge
has one command per domain (build, check, bench, image, release, ...).
Each way to run a command is a flavor that an option selects, such as
`check --all` or `bench --compare`. One table (`forge/commands.py`) holds
the commands, their flavors and options. The command line, its help and
the bash completion are written from that table.

`check --since BASE` runs only the tests a change can affect
(`forge/test_selection.py`). It follows two graphs:

1. The include graph that `lint --since` uses (`checks/affected.py`) leads
   from the changed files to the targets that compile them.
2. The target graph that CMake writes leads from those targets to the test
   executables that depend on them.

A narrowed run is never the gate.

The checks (`checks/`) report each failure as prose on stderr. On request
(`lint --json`), they also report it as a JSON record of its file, line,
rule and message. Both come from one structured failure
(`checks/report.py`). The clang-tidy, clang-query, pylint and actionlint
findings are read back from the tools' output into the same record. ctest
writes the tests' JUnit report (`check --junit`). A lint or test job that
fails turns these records into its summary and keeps them as artifacts.

Every CMake preset compiles through ccache, which the toolchain image
carries. So a build recompiles only the files whose source, flags or
compiler changed. CI runs through forge in the deps image. The repository
is a table of components, each with its paths and the checks a change to
it needs (`forge/changes.py`). A change runs only the checks of the
components it touches, so a change of documents builds nothing. Each check
job keeps its preset's compiler cache between runs. The `lint-cpp` job
keeps clang-tidy's results (`checks/clang_tidy_cache.py`). So a change to
one file recompiles and reanalyzes little more than that file.

CI checks more as a change moves on:

- A pull request into `develop` runs the debug build with every test, and
  the lint of what it changes, when its components need them. It runs no
  sanitizer.
- A push to `develop` runs the debug build with every test, on both
  architectures, when its components need it.
- A nightly run on `develop` runs every check, when `develop` holds more
  than documents since the last night that passed. That is every test in the
  debug and release builds and under each sanitizer, on both architectures.
  It is also the lint of every file, the fuzzing and the scan for known
  vulnerabilities. A night that fails opens an issue.
- A release pull request into `main` runs every check too.

Every test and every CI job has a time limit, so a hang ends it. Some jobs
inform and gate nothing: the coverage and the benchmarks of `benchmarks/`.
These documents hold the details:

- CONTRIBUTING.md holds the commands and the tests' limits
  ([Daily commands](../CONTRIBUTING.md#daily-commands),
  [Testing policy](../CONTRIBUTING.md#testing-policy));
- maintaining.md holds the jobs, their caches and the dependencies
  ([Continuous integration](maintaining.md#continuous-integration),
  [Third-party dependencies](maintaining.md#third-party-dependencies));
- [benchmarks/README.md](../benchmarks/README.md) holds the benchmarks.

### Code that teaches

Each C++ file opens with a description that teaches the theory it
implements. Each shared concept has one owner file the others point at
([0020](adr/0020-code-teaches-rendering-theory.md); see
[CONTRIBUTING.md](../CONTRIBUTING.md#documentation)). Every comment and
document is plain and in the present tense. That means prose a newcomer
understands on the first read, the answer first, and a picture before the
formula ([0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md),
[0083](adr/0083-prose-teaches-with-pictures-first.md); see
[Writing](../CONTRIBUTING.md#writing)).
