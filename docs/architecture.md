# Umbra architecture

How umbra works and how it is built, in the sections of
[arc42](https://arc42.org/) that umbra has content of its own for: 1 to 8.
The decisions behind it are recorded in [docs/adr/](adr/), and its terms are
those of [GLOSSARY.md](../GLOSSARY.md). Each module's detail lives in its
README, and the rendering theory in the C++ file that owns it
([0020](adr/0020-code-teaches-rendering-theory.md)).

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
  - [Level 2: a coordinator and its render nodes](#level-2-a-coordinator-and-its-render-nodes)
- [6. Runtime view](#6-runtime-view)
  - [A render](#a-render)
  - [Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints)
  - [Resuming a run](#resuming-a-run)
  - [A commit](#a-commit)
  - [Sample passes from one counter](#sample-passes-from-one-counter)
  - [A distributed render](#a-distributed-render)
  - [Encoding a movie](#encoding-a-movie)
  - [Finding the coordinator](#finding-the-coordinator)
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

umbra is a command-line path tracer for USD scenes. It opens a USD stage,
reads it through Hydra, renders the render products its `UsdRender` settings
describe on every CPU NUMA node of the machine at once, and
writes each product as an OpenEXR file, its color optionally denoised. It
can show the frames in tev as they render. It renders the light that bounces
from surface to surface, on the CPU devices alone (see the README's [Status](../README.md#status)).

### Quality goals

| Priority | Goal | What it means |
| --- | --- | --- |
| 1 | Physical realism | Lights are physical; controls with no physical meaning are ignored, with a warning ([0010](adr/0010-lights-are-physical.md)). Lights honor their light and shadow linking, decided and not built: until it is, every light lights everything and linking is ignored, with a warning ([0041](adr/0041-lights-link-and-prims-choose-their-rays.md)). Every color is converted to one reference color space, ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)). |
| 2 | Throughput on all the hardware | Every CPU NUMA node and GPU renders the same frame at once, each from its own memory, so no device waits on another's memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)). |
| 3 | A predictable hot path | Rendering never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)). |
| 4 | Safety | C++ gets as many safety guarantees as it allows: memory, lifetime, thread, nullability and conversion safety, enforced by the compiler, the analyzers and CI. |
| 5 | Teachability | The code teaches the rendering theory it implements to a reader who knows C++ and nothing of graphics, in plain, present-tense prose ([0020](adr/0020-code-teaches-rendering-theory.md), [0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md)). |

## 2. Constraints

| Constraint | Why |
| --- | --- |
| Linux on x86-64, at `x86-64-v3` (AVX2, FMA, BMI2) | The platform built, tested and released. |
| Linux on arm64, at Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`, the Neoverse N1's features, generic tuning) | umbra and its dependency layers build natively there, for Podman on Apple silicon and for arm64 servers ([0029](adr/0029-linux-arm64-is-a-native-target.md), [0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). |
| An NVIDIA GPU of compute capability `sm_120` or newer, with a driver of R590 or newer, is optional, on x86-64 and arm64 | The GPU device runs on CUDA and OptiX 9.1, built for both ([0062](adr/0062-gpu-devices-on-both-architectures.md)). Apple silicon has none: macOS has no NVIDIA driver, and Podman's virtual machine passes no GPU through. |
| Scenes enter only through Hydra | umbra has no scene format of its own ([0012](adr/0012-umbra-is-a-hydra-renderer.md)). |
| An LLVM-only toolchain: clang, libc++, compiler-rt, libunwind, lld | No binary depends on a GCC runtime; nvcc compiles device code only, with clang as its host compiler. |
| C++23, without exceptions or RTTI outside the bridges and the render delegate | Errors are values (`std::expected`); the libraries that need exceptions are wrapped ([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)). |
| Third-party code from pinned release tags, under permissive licenses, but FFmpeg's LGPL | Dependencies are submodules built from source; the NVIDIA stack is a pinned prebuilt download. FFmpeg is the one copyleft exception: LGPL-2.1-or-later, built without its GPL and nonfree parts and linked as shared libraries, which a user may replace, with its source in the release ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). |
| A release is one container image | It ships umbra with the libraries it was tested with ([0005](adr/0005-releases-are-a-chiseled-image.md)). |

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
| User | The command and its options in; on stderr, the devices a render runs on, its progress, warnings and errors ([0002](adr/0002-cli-diagnostics-on-stderr.md)); the exit status. |
| USD stage | The prims Hydra syncs: meshes, lights, cameras, materials, instancers, render settings, products and vars. Its layers are USD files or Alembic archives (`.abc`, Ogawa only), which OpenUSD's usdAbc file format plugin, built against the Alembic submodule, reads as prims. |
| OpenColorIO config | The color spaces colors are converted from; OpenColorIO's built-in `ocio://cg-config-latest` when `$OCIO` is not set. |
| OpenEXR files | Each render product of each frame, one layer per render var, with its frame and the stage's frame rate (`frame`, `framesPerSecond`); `umbra encode` reads them back. |
| MP4 movies | `umbra encode`'s movie of each product of the runs of a scene and settings, their frames joined: HDR10 AV1, its rate from the frames' `framesPerSecond` and spacing ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). |
| tev | Each product's whole image, sent again as each partial film folds into it, over tev's TCP protocol. |
| Other machines of a cluster | With `--cluster`, by multicast DNS on the local network: the coordinator's probes for its cluster's name, its announcement and answers, and its goodbye; a render node's queries for the coordinator ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)). Over each render node's one TCP connection to the coordinator: the proofs of the cluster token, which never crosses ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)), the run, its join with the identity of the stage it opened, the frames, blocks of sample passes, partial films back in chunks, its figures and its leave, and heartbeats both ways ([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)). No scene crosses it. |
| CPUs and GPUs | The devices: one per NUMA node, one per usable GPU. |

Out of scope: an interactive viewport, a scene format or editor of umbra's
own, and other operating systems or GPU vendors.

## 4. Solution strategy

| Decision | How umbra realizes it |
| --- | --- |
| umbra is a Hydra renderer ([0012](adr/0012-umbra-is-a-hydra-renderer.md)) | Its render delegate syncs the stage's prims into host copies; it has no scene of its own. |
| Devices are CPU NUMA nodes and GPUs, each rendering from its own memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)) | At each commit the delegate hands every device a change set; each device builds its own render data from it, in its own memory. |
| The hot path never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)) | Allocation happens at the commit; render functions are `[[clang::nonblocking]]`, checked by clang and by RealtimeSanitizer. |
| A frame renders in sample passes taken from one counter ([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)), and frames one after another ([0036](adr/0036-frames-render-one-after-another.md)) | Devices of any speed share the work of a product without a scheduler, and a display shows the whole image as its samples accumulate. |
| Films count samples per pixel, and each var folds by its kind ([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)) | Every film, partial film and checkpoint starts with a count plane, each pixel's samples, the weight of every fold and merge of it; each var of `render`'s layout says whether it folds as running means or as ranked entries, and every fold dispatches on it; a partial film's chunks end on a pixel, so that no fold splits a pixel's floats. |
| The path tracer is a wavefront of single-source stages ([0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)) | Built on the CPU device: at each vertex of a path, a light chosen by its power and a direction drawn by the BSDF, weighed by MIS, until Russian roulette ends the path. The stages are joined by path queues in the device's memory, and what each computes for a path is written once for clang and nvcc; only intersection (Embree, OptiX) and OSL shading differ per backend. The lights of the sky, OSL shading and the GPU device's path tracer are decided and not built. |
| CPU and GPU devices run their own execution strategy, and share the math ([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)) | A CPU device cuts each batch into tiles. One thread renders a tile, carrying its paths through the stages in a buffer that stays in its caches. A batch lasts about 100 ms on every device, its passes following the time the device measures per pass. Only CPU devices render: a GPU device computes no light, so a render leaves it out. Decided and not built: a GPU device runs a wavefront over queues of a fixed capacity, and one that fails as it renders sits the run out. |
| Densities are typed by their measure ([0068](adr/0068-densities-are-typed-by-their-measure.md)) | A density, per unit solid angle, area or wavelength, carries its measure and space in `sampling`'s types, so that MIS compares only densities of one measure, and a delta is no density. The light sampling and the BSDF's sampling return them, the light's with the probability of the chosen light in the density, and MIS weighs the two at each vertex. Densities never multiply along a path; their ratios to the hero's, without unit, do. |
| Quantities carry their unit ([0069](adr/0069-quantities-carry-their-unit.md)) | A value with a unit or an identity is a type (`core::Quantity`, `Index`, `Count`, `Fraction`, an `enum class` identity), written with its unit by its `std::formatter`; raw numbers stand only as locals, at a dependency's or a format's boundary, or where they have no dimension. The modules use it for angles and lengths: render data and the devices hold `Radians` and `Meters`, the delegate converts the degrees and the stage's units as it reads them, a ray's `t` is a `math::RayParameter`, and the bridges of Embree and OptiX take and return typed values. The other quantities are raw until each module is migrated, and the clang-query rules `umbra-unit-*` warn of them. |
| Subdivision surfaces are diced in the sync ([0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)) | Devices only ever receive triangles. |
| Materials cross as neutral networks ([0008](adr/0008-materials-cross-as-neutral-networks.md)) | A material reaches the devices as nodes, parameters and connections, with no type of OpenUSD, MaterialX or OSL. |
| Colors are converted to ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)) | OpenColorIO converts every color as the scene syncs, from the color space it was authored in. |
| Lights are physical ([0010](adr/0010-lights-are-physical.md)), and honor their linking ([0041](adr/0041-lights-link-and-prims-choose-their-rays.md)) | Artistic controls are ignored, with a warning. Linking is decided and not built: it is ignored, with a warning. |
| oneTBB is the one thread pool ([0001](adr/0001-onetbb-thread-pool.md)) | The CPU devices, the libraries that thread (OpenImageIO, Open Image Denoise) and umbra share it. |
| A bridge makes a dependency ergonomic, and is not a gateway to it ([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md), [0032](adr/0032-a-bridge-is-not-a-gateway.md)) | Any module may call a dependency directly, through its bridge where the bridge offers what it needs. |
| Imath is the math framework ([0019](adr/0019-imath-is-the-math-framework.md)), under umbra's math types, which carry their space ([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md), [0067](adr/0067-the-rest-of-imath-carries-its-space.md)) | One set of point, vector and transform types from the delegate to the GPU kernels, typed by their coordinate space and forwarding to Imath's; Gf stays at the Hydra boundary. |
| Diagnostic signals are handled in-process ([0033](adr/0033-diagnostic-signals-are-handled-in-process.md), [0034](adr/0034-stack-reports-name-their-functions.md)) | SIGUSR1 writes every thread's stack and umbra carries on; SIGQUIT writes it and dies; every blocking call retries `EINTR`; every frame is named with its function, in the handler. |
| Releases are a chiseled image ([0005](adr/0005-releases-are-a-chiseled-image.md)) | No shell, no package manager; only what umbra loads. |
| Only the render node renders ([0035](adr/0035-only-the-render-node-renders.md)), reached over one TCP connection ([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)) | A render's coordinator reads the render settings without Hydra, hands out passes and folds films, with no scene and no devices; each render node, the one `umbra render` forks and those of its cluster, opens the stage itself, syncs and commits it on its own devices, and renders the passes it is handed. |
| A cluster runs one build of umbra ([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)), and the protocol has no version of its own ([0057](adr/0057-the-protocol-has-no-version-of-its-own.md)) | Two builds may compute a sample pass differently, so every machine of a cluster runs the same one, and the handshake compares builds alone: a change to the protocol takes nothing but a new build. The few formats another build or program reads are listed and kept still ([Formats that outlive a build](#formats-that-outlive-a-build)). |
| The coordinator chooses each render node's T ([0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)) | Each render node sends its partial films every T, the shortest that keeps the films of every render node within a tenth of the coordinator's time, from 1 s to 60 s; every block carries it (**The film interval, T**, in [Level 2: a coordinator and its render nodes](#level-2-a-coordinator-and-its-render-nodes)). |
| Render nodes and coordinators prove a shared cluster token ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)) | With a token, each end of a connection proves it holds it by challenge and response, through libsodium's HMAC-SHA-256, before any run crosses; the token never crosses the network, and confidentiality stays the network's. |
| Render nodes find their coordinator by mDNS ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md), revised by [0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md) and [0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)) | The coordinator announces its cluster as a DNS-SD service, after probing that the name is free; a render node browses for it. umbra speaks mDNS itself, with no daemon. |
| A run directory's contents decide what a run does ([0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)) | `umbra render` has no option for its run directory beyond `--root`: missing or empty, it renders from the start; holding a checkpoint, it resumes; holding other files, it refuses and says to remove the directory. The checkpoint, every 15 minutes, and each frame's stats report are always written. |
| Movies are encoded by FFmpeg with libaom ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md), [0030](adr/0030-a-run-writes-into-its-own-directory.md)) | `umbra encode` reads the frames of every completed run directory of a scene and settings, joined, through the stage's render settings, and encodes each product's into one HDR10 AV1 MP4 in two passes, through OpenColorIO's ACES 2.0 HDR view. |

## 5. Building block view

### Level 1: the executable and its modules

```text
┌──────────────────────────────────────────────────────────────────────┐
│ apps/umbra   command line; render forks its render node and runs the │
│              coordinator; join serves a coordinator, its stage a     │
│              session of delegate seen as remote's NodeStage          │
└───────┬───────────────────────────┬─────────────────────┬────────────┘
        │ the render node opens     │ creates the render  │ announces or
        │ a session                 │ node's devices      ▼ finds its cluster
        │                           │         ┌───────────────────────────┐
        │                           │         │ discovery  the cluster by │
        │                           │         │ mDNS: responder, browser  │
        │                           │         └───────────────────────────┘
        │                           │         ┌───────────────────────────┐
        │                           ├────────►│ remote  the render node's │
        │                           │         │ service of its            │
        │                           │         │ coordinator, the protocol,│
        │                           │         │ blocks of passes          │
        │                           │         └─────────────┬─────────────┘
        │                           │◄──────────────────────┤ feeds the render
        │                           │                       │ node's devices
        │                           │                       │ their passes,
        │                           │                       │ over cluster
        ▼                           ▼
┌────────────────────┐   ┌─────────────────────────────────────────────┐
│ delegate           │   │ device            interface, render data    │
│ Hydra render       │──►│                   views, change sets,       │
│ delegate: sync,    │   │                   film layout, passes       │
│ commit, render     │   │  ┌───────────────────────────────────────┐  │
│ passes             │   │  │ sampling, spectrum, camera, film,     │  │
└──────┬─────────────┘   │  │ light, material ─► integrator: the    │  │
       │                 │  │ single-source rendering code          │  │
       │                 │  └───────────────────────────────────────┘  │
       │                 │  ┌───────────────┐   ┌────────────────────┐ │
       │                 │  │ device/cpu    │   │ device/gpu         │ │
       │                 │  │ one per NUMA  │   │ loader ─ dlopen ─► │ │
       │                 │  │ node, Embree, │   │ libumbra-gpu.so    │ │
       │                 │  │ oneTBB        │   │ CUDA, OptiX        │ │
       │                 │  └───────────────┘   └────────────────────┘ │
       │                 └──────────┬───────────────────────▲──────────┘
       │                            │ device/cpu and the    │ ext::embree, for
       │                            │ GPU module: their     │ the light shapes
       ▼                            ▼ bridges               │ it converts
┌───────────────────────────────────────────────────────────┴──────────┐
│ ext   one bridge per library: usd, embree, cuda, optix, oidn, oiio,  │
│       ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium     │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ coordinator  a distributed render's coordinator, with no Hydra and   │
│              no device: reads the render settings over ext::usd,     │
│              accepts the render nodes of remote whose stage is its   │
│              own, hands out passes to them, folds their films,       │
│              denoises and writes through render, and checkpoints,    │
│              suspends, cancels and resumes its run through resume    │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ render  for delegate and coordinator: render products and vars, the  │
│         render buffers of a product, and what a frame becomes once   │
│         its passes are rendered, with no OpenUSD and no Hydra: the   │
│         denoise, the products' files, the frame's figures and the    │
│         hints; the stage's identity, its layers' and its OCIO        │
│         config's digests; over device and the ext bridges oidn,      │
│         oiio, ocio and json                                          │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ movie  for `umbra encode` of apps/umbra: a product's frames into an  │
│        HDR10 AV1 movie, PQ, Y′CbCr 4:2:0 and MaxCLL, over the ext    │
│        bridges oiio, ocio and ffmpeg                                 │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ resume  for `umbra render` and `umbra encode` of apps/umbra: the run │
│         directory and its classification, and the checkpoint         │
│         file, written, read back and compared with the run's now,    │
│         over render and the ext bridge oiio                          │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ cluster  the transport between a coordinator and its render nodes:   │
│          framed messages, handshake, cluster token; over TCP         │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ math  points, vectors, normals, transforms, projections, boxes and   │
│       rotations typed by their space, over Imath; header-only and    │
│       single-source                                                  │
│       (any module but core may use it)                               │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ core  version and build information, errors, log and progress,       │
│       number formats, IO figures of a phase, system figures, CPU     │
│       topology, NUMA memory policy, floating-point configuration,    │
│       thread setup, safety macros                   (used by all)    │
└──────────────────────────────────────────────────────────────────────┘
```

Each module is a static CMake library that sees its own headers and those
of the modules it depends on, and the graph between them is acyclic. A
module links its dependencies publicly, since its public headers include
theirs, so it sees, through them, the headers of their dependencies too:
`delegate` sees `ext::json`'s through `render`. What a module may include
is what it depends on, and review checks it; the graph itself is checked by
`forge lint --only modules` (`forge/modules.py`). A device module depends
on `device`, never the reverse. Between them lie the single-source
rendering modules, `sampling`, `spectrum`, `camera`, `film`, `light`,
`material` and `integrator`, which depend on `device` and which the devices'
backends depend on: `device` reaches none of them, nor do `render`, the
coordinator
and `math`, and they reach no bridge and no backend
([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)).
The bridges depend on `core`, and `ext::embree` on `device` and `light`
too, for the light shapes it converts into Embree's user geometry;
`device` itself depends on no bridge, so `device/cpu`, which depends on
both, closes no cycle. `math` is
header-only, an interface library that compiles nothing of its own: it
depends on Imath and `core` alone, reaches no bridge and no other module,
and every module may depend on it
([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)). No
OpenUSD lies below the render delegate
([0019](adr/0019-imath-is-the-math-framework.md)): `core`, `render`,
`device` and the devices' backends reach neither OpenUSD's libraries nor
`ext::usd` nor `delegate`. The coordinator reaches no Hydra, no render
delegate and no device's backend
([0035](adr/0035-only-the-render-node-renders.md)), nor do `remote` and
`resume`, which it links, reach Hydra or the render delegate. `delegate` and
`remote` do not depend on each other: `apps/umbra` wires them, its
`node_stage.h` making a session of the render delegate the `NodeStage` that
`remote`'s service renders through. The lint fails on an edge that breaks
any of these rules, and on a cycle.

| Block | Responsibility | Detail |
| --- | --- | --- |
| `apps/umbra` | Parses the command line, and runs each command. `umbra render` forks the render node of its machine and is the coordinator of its run: it reads the scene's render settings, has `resume` find and classify the run directory, announces its cluster with `--cluster`, has `coordinator` run the render, showing each product in tev (`tev.h`) and writing each frame's stats report (`stats_report.h`), and turns the stop signals into the run's suspend or cancel and how the run ended into its exit status ([A render](#a-render), [Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints)). `umbra join` is a render node of a cluster: it searches for the coordinator of its cluster and renders its run on its own devices through `remote`'s render node, its stage a session of the render delegate seen as the render node's `NodeStage` (`node_stage.h`), which the app holds so that neither module depends on the other ([A distributed render](#a-distributed-render)). `umbra encode` has `resume` find the completed run directories of a scene and settings, gathers each product's frames from them and has `movie` encode them beside the run directories ([Encoding a movie](#encoding-a-movie)). `main.cc` sets up the process before any command runs: it configures the main thread as every thread is, has oneTBB's pool threads named (`umbra render` does so in each of its processes, after its fork), and installs the diagnostic signals: the crash report on the fatal signals (`crash_report.h`), and the thread stacks on SIGUSR1 and SIGQUIT (`thread_stacks.h`), which share how a stack is walked and written (`stack_trace.h`). Then it parses the command line (`command_line.h`) and hands it to the command, each of which has a file of its own in `apps/umbra/commands/`, with its options, its help and its run. The help and the bash completion that `umbra completion bash` prints (`bash_completion.h`) are written from the same tables (`program.h`). It presents the diagnostics the libraries report through `core` ([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)): its sinks format the log's lines and write them on stderr or in the files `UMBRA_LOG` names (`log_output.h`), and draw each phase's progress line, in place on a terminal and every 10% elsewhere, ending it with a notice such as a cancel's countdown (`progress_output.h`), through one writer that keeps the log lines above the progress line (`stderr_output.h`); `main.cc` installs them first thing, then again from `-q` and `UMBRA_LOG`. Its tests run the executable, end to end (`tests/end_to_end/`), compare what it renders of small scenes with reference images the repository keeps (`tests/references/`), check that presentation against its sinks (`tests/umbra/`), and check the CPU check on the features of CPUs other than the host's (`tests/cpu_check/`). | `apps/umbra/main.cc`, `apps/umbra/commands/` |
| `apps/penumbra` | penumbra, umbra's render farm manager ([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)): a Python project beside `apps/umbra`, released and versioned with umbra, which builds none of its C++ and is not configured by CMake. Its package, `penumbra`, is the `penumbra` command, whose commands are subcommands parsed by `penumbra/cli.py`; its dependencies are pinned by hash in `requirements.txt`, and its tests are its own (`apps/penumbra/tests/`). `penumbra engine` (`penumbra/engine/`) is the daemon that holds the queue, the hosts and the history of every invocation ([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)): its state is in an SQL database through SQLAlchemy Core (`schema.py`), SQLite by default or any database SQLAlchemy reaches by URL, its schema migrated by Alembic at start-up (`database.py`, `migrations/`); `farm.py` holds what it does with that state, with no HTTP: the queue, first in, first out by job then by frame, one task per host, what each exit status does to a task, losses, quarantine, stops and retention ([The farm's engine](#the-farms-engine)); `output.py` keeps each invocation's output in a file of its own, never in the database; `api.py` serves the farm as JSON over HTTP with FastAPI, every call needing the farm token (`penumbra/token.py`), in a public part for the command line and any client and an agents' part internal to a release, whose Pydantic models (`penumbra/models.py`) are the contract between them. Its configuration is a TOML file (`penumbra/config.py`), which refuses a loss L not longer than the fencing F, a heartbeat period H and the grace period together. The public part of the API is the engine's interface to its clients ([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)): the farm's image and mounts, jobs submitted resolved and never checked again, their tasks, invocations and output, streamed as it comes, stops, and hosts, each refusal one JSON shape with a message a person can read; the OpenAPI description it serves (`/openapi.json`, and its page `/docs`) lists those calls and leaves out the agents'. `penumbra/client.py` is a client of that part alone, the one the command line uses, so that a pipeline's scripts can do through the API whatever the command line does. `penumbra agent` (`penumbra/agent/`) runs on every host: `agent.py` steps through what it does every heartbeat period ([A host's agent](#a-hosts-agent)); `podman.py` runs each invocation as a container of umbra's release image through podman's command line, and `engine.py` makes the agents' calls of the engine's API. The user commands, `render`, `status`, `log`, `stop` and `host` (`penumbra/commands/`), are clients of the public API through `penumbra/client.py`; what only the command line does is check a job before it submits it: `render` refuses a scene or root outside the farm's mounts, resolves the job's image to its digest with the submitting machine's podman, runs `umbra render --dry-run` in it, splits its time codes into tasks named as umbra names their run directories, and reads each run directory ([0056](adr/0056-a-tasks-run-directory-decides-its-state.md), `run_directory.py`), queuing the tasks that did not complete. `penumbra completion bash` prints the commands' bash completion, written from the parser. | `apps/penumbra/penumbra/` |
| `movie` | The encoding of one product's frames into an HDR10 AV1 movie: the checks of a sequence and its rate, the conversion of each frame through OpenColorIO's ACES 2.0 HDR view into PQ, then 10-bit Y′CbCr 4:2:0, the MaxCLL and MaxFALL of a first pass, and the second pass through `ext::ffmpeg`. | [src/movie/README.md](../src/movie/README.md) |
| `resume` | What decides whether a run starts, resumes or is refused ([0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)): the run directory, `<root>/<scene>/<settings>/<frames>/`, its frames' name (`1-24`, `1-24x2`) and that name read back, its classification before anything slow, as missing or empty, holding a checkpoint, or holding other files, refused with the one wording that says to remove it, and the check that the run directories of frames whose frames `umbra encode` joins have completed; it deletes nothing a user must decide to lose; and the checkpoint file, one multipart OpenEXR of the frame in progress with the run's identity in every header, written beside the last and renamed over it, read back, and compared with the run's now, refusing a resume whose run changed by naming what changed. What a checkpoint holds is `render`'s; `resume` owns the file, and depends on no render delegate, so that the coordinator, which links no Hydra, writes and reads it too. | [src/resume/README.md](../src/resume/README.md) |
| `discovery` | How a coordinator and its render nodes find each other by mDNS: umbra's DNS-SD service type, `_umbra._tcp.local.`, which it hands `ext::mdns`; the coordinator's probe, announcement, answers and goodbye, and the render node's queries, the coordinator it keeps, the backoff of its tries and the coordinator it ignores once refused at the handshake, each a state machine with no network or clock of its own, run over the sockets of `ext::mdns` by a driver. | [src/discovery/README.md](../src/discovery/README.md) |
| `delegate` | umbra's Hydra render delegate, a render node's renderer: its prims sync the stage into host copies, one frame ahead of the devices, it commits them to every device once the render node commits the frame, and renders each product through a render pass, its passes fed by the coordinator's blocks and its device films taken as partial films; it merges, denoises and writes nothing. It knows nothing of `remote`: `apps/umbra` makes its session the render node's stage. No OpenUSD type leaves it. | [src/delegate/README.md](../src/delegate/README.md) |
| `coordinator` | A distributed render's coordinator, which holds no scene, builds no render index and creates no device ([0035](adr/0035-only-the-render-node-renders.md)): it opens the stage through `ext::usd` only to read the RenderSettings prim of every frame through UsdRender and digest the stage's layers, and closes it before the run begins; it accepts the render nodes whose stage is its own, hands out each product frame's passes to them in blocks, folds their partial films, and denoises and writes each frame's products through `render` while the next frame renders ([Level 2: a coordinator and its render nodes](#level-2-a-coordinator-and-its-render-nodes)); and it checkpoints, suspends, cancels and resumes its run through `resume` ([Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints), [Resuming a run](#resuming-a-run)). `umbra render` runs every render through it, with the render node of its fork and those of its cluster. | [src/coordinator/README.md](../src/coordinator/README.md) |
| `render` | What a render product and its render vars are, and what a render does with a frame once its sample passes are rendered, and what it measures of it, with no OpenUSD and no Hydra, so that the render delegate and a coordinator that holds no scene can share it: the render vars table and how a RenderVar prim's source, channels and channel type are read, the one conversion of a described RenderSettings prim into render products, its defaults and checks, the render buffers a product renders into, the writing of a product's OpenEXR file, the denoise of a product's color through `ext::oidn` and the GPU it runs on, the names of the products' files and the check that they can be written, the frame statistics and their JSON in the report, the host's peak RSS, the hints, and the identity of a stage, a digest of each of its layers and of the OpenColorIO config through `ext::ocio`, which a checkpoint records and a coordinator compares with each render node's; and a run's stop requests and what its checkpoint holds. | [src/render/README.md](../src/render/README.md) |
| `remote` | The render node of [0035](adr/0035-only-the-render-node-renders.md): `ServeRun`, its service of a coordinator, which opens the stage itself through a `NodeStage` its caller opens with the render delegate, joins with the stage's identity, renders each frame announced from the blocks of passes it asks for, through one `BlockFeed` per product frame, sends a partial film of each product frame every T and its figures of each frame (`render_node_figures.h`), and leaves cleanly when it is asked to stop or a device fails ([Level 2: a coordinator and its render nodes](#level-2-a-coordinator-and-its-render-nodes)); and the messages it exchanges with the coordinator (`protocol.h`). | [src/remote/README.md](../src/remote/README.md) |
| `device` | The `Device` interface and the frame parameters, the views of render data and change sets it is handed and the check of a change set, the pass counter, the film's layout and running mean, and the hand-off and merge of the device films. | [src/device/README.md](../src/device/README.md) |
| `sampling` | The sampler every device draws its samples from, OpenQMC's PMJ02 with blue noise, and where umbra explains Monte Carlo estimation; and the densities samples are drawn with, typed by their measure and space ([0068](adr/0068-densities-are-typed-by-their-measure.md)): `SolidAngleDensity`, `AreaDensity`, `WavelengthDensity`, their four wavelengths, `Delta`, and the MIS weight. Header-only, single-source ([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)). | [src/sampling/README.md](../src/sampling/README.md) |
| `spectrum` | Light by its wavelengths: the four a path carries, the uplift of an ACEScg color into its spectrum, scaled by its kind, and the reduction of a path's light to CIE XYZ through the CIE 1931 2° observer ([0007](adr/0007-spectral-rendering-from-acescg.md), [0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)). The tables it reads are computed as umbra builds, and each device holds a copy. Single-source. | [src/spectrum/README.md](../src/spectrum/README.md) |
| `camera` | The camera model of a render product and the rays it casts through its pixels: pinhole, thin lens, orthographic. Single-source. | [src/camera/README.md](../src/camera/README.md) |
| `film` | The pixel filter, and how a device takes a batch of a pixel's samples into each plane of its film. Header-only, single-source. | [src/film/README.md](../src/film/README.md) |
| `light` | The lights: their shapes, bounds and intersections, which Embree and OptiX both call; the table of the lights a device samples, with their radiance and power; and the sampling of a point on one. Single-source, but for the table's making. | [src/light/README.md](../src/light/README.md) |
| `material` | What the devices make of a material network: its base color, resolved at each commit, and the matte BSDF that shades with it. | [src/material/README.md](../src/material/README.md) |
| `integrator` | The light transport: the samples of a camera ray, the light of a light at each vertex of a path, how a path goes on and what it carries, and the placeholder a GPU device renders. Header-only, single-source; over every other rendering module. | [src/integrator/README.md](../src/integrator/README.md) |
| `device/cpu` | The CPU device, one per NUMA node: Embree's BVHs built in the node's memory, rendered on a oneTBB arena bound to the node. | [src/device/cpu/README.md](../src/device/cpu/README.md) |
| `device/gpu` | The GPU device: a loader linked into umbra, and the module `libumbra-gpu.so`, over CUDA and OptiX, loaded at run time. Built on x86-64 and arm64 alike. | [src/device/gpu/README.md](../src/device/gpu/README.md) |
| `ext` | The bridges that make third-party libraries ergonomic for umbra, one thin layer over each library bridged. | [src/ext/README.md](../src/ext/README.md) |
| `math` | umbra's math types ([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)): the coordinate spaces as tags, `World`, `Object`, `Camera`, `Light` and `Dome`, `Ndc`, and the planes `Screen`, `Raster`, `Lens` and `UnitSquare`; a `Point`, a `Vector`, a `Direction` (of unit length) and a `Normal` typed by their space and scalar, with the algebra that has a meaning and none that has not, so that a value in the wrong space, a normal transformed as a vector, or a cosine taken with a vector of any length, does not compile; and a `Transform<From, To>`, which carries each kind as it transforms, a normal by the cofactor matrix. 2D points and vectors of a plane, a `Projection<From>` into NDC, a `Box<Space>`, a `Rotation<From, To>` and the polar decomposition of a transform, and the scalar helpers ([0067](adr/0067-the-rest-of-imath-carries-its-space.md)). Every operation forwards to Imath's, and only `umbra::math` converts to and from Imath: no other module but the bridges names Imath, which `checks/imath.py` checks. Header-only and single-source, compiled by clang and nvcc. The rules are in [Math](../CONTRIBUTING.md#math). | [src/math/README.md](../src/math/README.md) |
| `cluster` | The transport between a coordinator and its render nodes: each render node's one connection, the framing of their messages by length and kind, and the handshake that refuses a peer of another build of umbra, naming both, then has each end prove it holds the cluster token, through `ext::sodium` ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)); over TCP. The tests run it in memory too, with no network, over a test double that lives with them (`tests/cluster/in_memory_transport.h`, the library `umbra_cluster_test_support`), which no production target links. A coordinator listens for its render nodes through its `TcpListener`, on the loopback too whatever other address it is given, and announces its port; `coordinator` accepts their connections and runs the render over them. | [src/cluster/README.md](../src/cluster/README.md) |
| `core` | The foundation: version and build information, errors, the log and the progress of each phase, timed once, which it reports to sinks the app installs and never writes itself ([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)), the number formats the app shows them with, the types of quantities, indices, counts and fractions and how they are written ([0069](adr/0069-quantities-carry-their-unit.md)), the IO figures of a phase and the system figures a run's hints read, CPU topology, NUMA memory policy, floating-point configuration and what every thread sets up first, the safety macros, and the macros that mark single-source code. | [src/core/README.md](../src/core/README.md) |

### Level 2: inside the render delegate

```text
 Hydra render index
        │ syncs
        ▼
 prims ─────────────► host copies ─────────► committer ──────► every device
 (mesh, instancer,    (umbra's types,        (diffs against       (change set
  light, material,     meters, umbra::math,   the ledger:          by dense id)
  camera, render       ACEScg; subdivision    what each device
  settings)            surfaces diced)        already holds)
                                                   │
 render task ── per product ─► render pass ─► render buffers ─► partial films
                                (frame          (each partial   to the
                                 parameters,     film merged)    coordinator
                                 pass counter                    (ProductPasses)
                                 fed by blocks)
```

- **Prims** convert what Hydra hands them into **host copies**, in umbra's
  types: lengths in meters, points, vectors and transforms typed by their
  coordinate space, ACEScg colors, subdivision surfaces diced to triangles.
- The **committer** compares the host copies with the **ledger**, a table
  per kind of prim of what the devices hold, and builds the **change set**:
  the prims added, updated and removed, by dense id, with what changed.
  When the device component logs at debug, it also checks each change set
  before any device commits it (`ChangeSetCheck`,
  `include/umbra/device/change_set_check.h`), against what the change sets
  before it gave: an inconsistency fails the commit, naming it, and what
  the check holds goes to the log with a digest that does not depend on the
  ids.
- The **render task** steers each frame: it has the delegate choose the
  shutter, the dicing view and the lights' placement before the meshes
  sync, and prepares each frame's render products, each through a **render
  pass**, holding the frame from the devices while they render the one
  before; the render node commits it once its coordinator announces it, and
  the frame pipeline (`src/delegate/frame_render.h`) has each device commit
  it and render its products in order, on a host thread of its own for the
  whole render, frames one after another
  ([0036](adr/0036-frames-render-one-after-another.md)).
- A **frame in progress** (`FrameInProgress`,
  `src/delegate/frames_in_progress.h`) owns everything of one frame from its
  sync to its finish: its change set and the host copies it views, its
  render settings, its render passes and render buffers, and its
  statistics. The session and the render task reach a frame only through
  `FramesInProgress`, which holds two at most: the one the devices render
  and the one synced ahead.
- The render task creates, for the frame, the render buffers of each
  product's render vars. The **render pass** hands every device the frame
  parameters and a pass counter fed by the product's blocks, which the
  render node's `ProductPasses` gives it
  (`include/umbra/device/product_passes.h`), and gives that `ProductPasses`
  the device films as partial films, each merged into the render buffers
  as it goes. The delegate merges no whole film, denoises nothing and writes
  no file: the coordinator does.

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

A film's first plane is its count plane, each pixel's samples, and its
vars' planes follow, each with its var's fold kind
([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)).

Both devices follow the same shape. The CPU device builds Embree BVHs and
renders a batch of passes with its data window cut into square tiles
(`kTileSize`) that oneTBB hands to its arena's threads, each of which renders
every pass of the batch in its tile; the GPU device builds OptiX GAS and
IAS, and renders a batch of passes per launch over the whole data window.
Both run the same single-source code for camera rays, the pixel filter, the
sampler, a path's wavelengths and the film, compiled by clang for the CPU and by nvcc for the GPU.

Each kind of device walks its paths its own way
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)). A
thread of a CPU device carries about a thousand paths of a tile at once, in a
buffer that fits in its L2, through five stages. Stages 2 to 4 run once per
bounce, until no path goes on:

1. *Camera*: cast the camera rays, and draw each path's wavelengths.
2. *Intersect*: find what each ray meets first, with its depth, normal and
   albedo.
3. *Shade*: add the light of a light that a ray meets, weighed by MIS, and end
   the path there. Choose a point on a light for every surface, and how much
   of its light the surface sends on. Draw the direction the path goes on
   along, unless Russian roulette ends it.
4. *Shadow*: drop that light where something stands between the two.
5. *Gather*: add each path's light to its pixel.

A GPU device computes no light. It takes each path whole, and shows the base
color of its first hit. The two must not share a frame, so a render leaves the
GPU devices out (`apps/umbra/devices.h`). It is decided and not built that a GPU
device runs one wavefront over queues of about a million paths.

### Level 2: a coordinator and its render nodes

```text
 coordinator (no Hydra, no device)                 render node
 ─────────────────────────────────                 ───────────
 ext::usd: RenderSettings by UsdRender;            delegate: OpenSession with
   the stage's identity (render); stage closed
 render: products, buffers, film layout              the run's feeds as its
 per product frame: pass ledger, film                products' passes
        │ kRun, kFrame, kBlock ──────────────────►  ServeRun: syncs N+1 while N
        │                                            renders, commits it on kFrame;
        │                                            one BlockFeed per
        │                                            product frame; devices take
        │ ◄────────────── kJoin (identity),          batches as from a counter
        │ kAccepted or kRefused ─────────────────►
        │ ◄────────────── kCommitted,
        │                 kLeave,
        │                 kBlockRequest,           delegate: the devices swap
        │                 kFilmReady              and zero their films; a
        │ kFilmSend ─────────────────────────────►  partial film every T
        │ ◄────────────── kFilmHeader, kFilmChunk    (device::PartialFilms);
        │ ◄────────────── kHeartbeat, every second:  no denoise, no write
        │                 passes finished per product frame (PassFeed::Rendered)
        │ kHeartbeat, every second; kStop ───────►  leaves: films first, then
        │ ◄────────────── kLeave: reason, error,     kLeave
        │                 figures of a clean leave
        │ ◄────────────── kFigures, on kFrame N+1    the frame's raw figures
        │                 or kEnd: N's figures       (RenderNodeFigures)
        ▼
 a render node lost or gone: what it held returns (PassLedger), first out
 fold each chunk into the product film's second film (ProductFilm), swap at end;
 measure a rate per render node and product; blocks of rate × T passes
 progress: folded + finished not yet folded (ProductProgress)
 display: the product film, copied between two folds (FilmDisplay)
 render: denoise, write frame N's products while N+1 renders
 report N once written and its figures in: summary, hints, frame_ended
```

- The **coordinator** (`include/umbra/coordinator/coordinator.h`) reads
  the products of each frame through `ext::usd` and converts them through
  the render module's one function, the render delegate's too
  (`include/umbra/render/settings_products.h`,
  `include/umbra/coordinator/products.h`), so that its product film lays
  its planes out as a render node's does. It holds a ledger of passes per
  product frame (`include/umbra/coordinator/pass_ledger.h`), and a product
  film of two films per product
  (`include/umbra/coordinator/product_film.h`), reserved at the start for the
  product's largest frame over every frame of the run, the data window's
  pixels times the channels of the vars a device renders times 4 B; it logs
  the memory reserved at info, and a reservation that fails ends the run
  before any render node joins.
- **Joining, and the identity check.** Any number of render nodes take
  part in a run, each joining at any time: the coordinator accepts their
  connections on a thread of its own (`src/coordinator/members.h`), from
  before it opens the stage, so that no render node's handshake waits on
  it, and sends each the run (`kRun`), with the frame in progress, once it
  has read every frame's settings and the stage's identity and closed the
  stage, so that its composed scene and a render node's are never in
  memory together, on the machine of `umbra render` above all. The render
  node opens the stage itself, which may take minutes while the others
  render on, and joins (`kJoin`) with the identity of the stage it opened
  (`include/umbra/render/stage_identity.h`): each layer it used, and each
  layer and manifest its value clips name, opened or not
  (`ext::usd::UsedLayersOf`), by its identifier and the SHA-1 of its
  contents, as a checkpoint records them,
  and the SHA-1 of its OpenColorIO config's text, named by `$OCIO`. The
  coordinator computed its own on the stage it read, payloads loaded, and
  accepts the
  render node (`kAccepted`) only when the two are the same, the order of
  the layers aside; otherwise it refuses it (`kRefused`), naming the first
  layer that differs or is missing, or both configs, warns naming the
  render node, and closes its connection, and the render node warns of
  the reason once. One that cannot open the stage, or read a layer, leaves
  (`kLeave`) instead of joining, saying why, and the coordinator warns as
  of a refusal; one of another build is refused before, by the
  greetings. An accepted render node is announced the current frame
  (`kFrame`), which it syncs straight from its load, commits and asks
  passes of. The coordinator's thread goes round the connections in turn,
  a message of each at a time, so that no render node waits behind
  another's film. Its lines name each render node by the number its
  welcome gave it and its host: "render node 2 (render-02)".
- The **render node** (`include/umbra/remote/render_node.h`) opens the
  stage through a `NodeStage` its caller builds on the render delegate's
  `Session`, given the render node's feeds as `LoadOptions::passes`
  (`include/umbra/device/product_passes.h`). The session's render passes
  then take each product's passes from its feed, and their devices swap
  and zero (`include/umbra/device/host_film.h`): when a partial film is
  due, each device hands its film over after the batch it renders and
  restarts it at zero passes, and `device::PartialFilms` merges the
  hand-overs, each pixel weighted by its counts, into the partial film the
  render node sends: the render buffers of its vars, and a count plane of
  its own.
- **The block size.** A block holds the passes a render node renders in
  T at its rate on the product: at least one, at most those left. The
  coordinator measures the rate per render node and product, in passes
  per second, from each partial film's passes over the time since the
  render node's last film of the product frame, or since its first block
  of it; a product frame starts from the rate of the same product at the
  frame before, and a render node with no rate yet gets one pass per
  device. So a slow render node takes few passes, and a frame's tail stays
  bounded by about T. The render node asks while the passes at hand in its
  feeds are fewer than its devices, one request at a time. Whichever render
  node asks while the frame has passes gets a block, of the oldest product
  that has passes to hand out, returned passes first: no pass is kept for
  anyone. A product whose passes are all handed out holds up no request,
  which takes the next product's, so that the devices move on while the
  product's last partial films come. A device whose feed holds nothing
  leaves it, without waiting, while another feed of the frame holds passes
  (`remote::FeedBoard`), and goes back to it when passes of it come later,
  as a lost render node's return: a product's feed ends only once every
  pass of it is folded, when every render node is sent an empty block of
  it (`device::PassFeed::IsOver`), and the render node finishes the
  product only then. A device that leaves a product, or waits for passes,
  hands its film over first (`device::FeedIdle`), and that film goes at
  once, whatever T says, so that the product's last passes fold without
  waiting for T. A request once the frame has no pass to hand out waits,
  since a pass handed out may still come back, for returned passes or the
  next frame's `kFrame`. A render node that joins after a product ended is
  told of that end as it first asks. A render node announced a frame while
  still on the one before, as one that joined at its end is, gives that
  one up: its feeds end, and its devices leave it.
- **The film interval, T**, is the coordinator's to choose, per render
  node, and travels with each block (`PassBlock::film_interval`;
  `include/umbra/coordinator/film_interval.h`,
  [0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)). A
  film's cost is its time on the coordinator's clock from its grant
  (`kFilmSend`) until it is folded whole, receiving and folding it,
  smoothed per render node and product; a render node's cost per T, C,
  sums its products'. With N render nodes in the run, its T = N·C / 10%,
  clamped to [1 s, 60 s]: the shortest that keeps the films within a
  tenth of the coordinator's time, the 60 s maximum prevailing. Every
  render node starts at 1 s; its first film sets its T, which is chosen
  again as a film changes its cost and for every render node as one
  joins or leaves; each change is logged at debug. The coordinator
  reports each render node's mean T and film cost per frame, with the
  `film-interval` hint when 60 s held the films over that budget. A render
  node's blocks are sized by its own T, and it schedules its films by the T of
  the last block it received. A partial film of a product frame
  is due once T has passed since the render node's last one, or since the
  product frame started, and a pass has finished since: the first device
  to end a batch after T asks every device for its film
  (`device::FilmSchedule`), and once it has handed its own over, the film
  is said due (`kFilmReady`); when the coordinator lets it go, a thread of
  the render node's own sends what the devices handed over by then, while
  they render on, and T runs again from that take, even while the film
  goes; a film handed over meanwhile is said due once it is out. It holds
  whole passes only,
  so a render node whose batches outlast T sends one per batch; and once
  every device has left the product frame, what they handed over since
  goes at once, as its last film. A product frame's partial films and
  render buffers outlive every film of them in flight: a run that ends,
  its coordinator lost or gone, still waits for the film being sent, whose
  send its closed connection ends at once, before the frame frees them
  (`FrameFeeds::Finished`, `src/remote/frame_feeds.cc`).
- **The protocol** (`include/umbra/remote/protocol.h`) carries the run,
  the frames, the blocks, each with its T, and the partial films, each
  film's planes in chunks; no scene crosses it. It has no version of its
  own ([Formats that outlive a build](#formats-that-outlive-a-build)).
- **Losses and leaving.** Each pass of a product frame is, in its ledger
  (`include/umbra/coordinator/pass_ledger.h`), not yet handed out, held by
  the render node it was handed to, returned, or folded: a render node
  holds a pass until a film of its holding it has folded. A render node is
  lost when its connection closes or fails; when it has been silent for
  5 s, the coordinator sending each a heartbeat (`kHeartbeat`) every
  second from a thread of its own, whatever the thread that runs the
  render is doing, joining the last frame's write included, and judging
  silence only when nothing waits on the connection
  (`include/umbra/remote/liveness.h`); when a send to it makes no progress
  for 5 s, which a watchdog thread of the coordinator's watches, closing
  the connection to end the send; and when a message of it does not
  decode, or a film of it does not fit its product, of which the
  coordinator warns, naming it and what was wrong: a malformed message
  costs its sender, not the run. Its films are not watched: a render
  node heard is alive, a device that fails makes it leave (below), and one
  slow to render is waited for, however long its first pass takes. A
  device that hangs while the heartbeat goes on is a bug, which the
  render node's thread stacks show (`SIGUSR1`), not a loss. A render node
  lost has its connection closed, and every pass it
  held returns, to be handed out before any new one; its film arriving, if
  any, is discarded with the second film (`ProductFilm::Drop`), the next film
  waiting is let go, and its finished, unsent passes leave the progress
  (`ProductProgress::Lost`). A render node leaves cleanly on `kStop`, when
  asked to stop (`ServeRun`'s stop token, which SIGINT and SIGTERM on
  `umbra join` request), or when a device fails with an error other
  than "out of memory", which halts its render: its feeds hand out
  no more batches, its devices finish theirs, the film of every product
  frame in progress goes as at the product frame's end, and then `kLeave`,
  with the reason and, for a failure, the error; it then waits for the
  coordinator to close the connection. The coordinator returns what no
  film holds, warns of a leave for a failure, naming the render node and
  the error, and logs any other at info; the render goes on. Once the last
  render node is gone, the run waits for another with `--cluster`
  (`RunRequest::cluster`), saying so, and fails without. A render node
  whose coordinator is gone, its connection closed or the coordinator
  silent for 5 s of its clock, heartbeats included, ends its run
  (`RunEnd::kCoordinatorLost`); its caller destroys its devices with the
  stage, and searches again.
- **A film's authorization.** A render node whose film of a product frame
  is due says so (`kFilmReady`) and sends it only once the coordinator
  answers `kFilmSend`, which it gives when no other film of the product is
  arriving, the others waiting in the order they asked. At most one film of
  a product is in flight, so no film waits whole in memory on either side,
  and a slow link stretches the interval between films by itself. The
  render node sends the film from its merged planes where they lie, header
  then its count plane and its vars' planes in chunks of at most 256 KiB,
  each ending on a pixel of the plane it ends in, through its outbox
  (`src/remote/outbox.h`), which sends the block requests and heartbeats
  posted meanwhile between two chunks, so that none waits behind a whole
  film. Every small message goes out on the outbox's own thread, never on
  the thread that posts it: a device that asks for passes between two
  batches only queues the request, so no device waits on a send.
- **The fold, double-buffered.** Each chunk folds from the product film's
  current film into its second film, pixel by pixel, as its plane's fold
  kind says (`device::FoldPixels`): a count is the sum of both films',
  and a mean takes the film's m samples of the pixel into the n folded
  (`device::UpdateMean`), the pixel's m being the second film's count less
  the current's. The result is the mean of the films weighted by their
  counts of each pixel, in any order, and no buffer holds a whole film as
  it arrives; a chunk that ends within a pixel is refused
  ([0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)).
  Once the film's last chunk has folded, the two films swap and
  the next film waiting is let go. Films fold in arrival order, one product
  at a time on the coordinator's thread. A film whose connection drops
  halfway is discarded with the second film: the current one is intact,
  and the interrupted film's passes are given back to be rendered again,
  so that no pass is counted twice or lost. Once the product frame holds
  every pass, it is denoised and written from its current film, which the
  next frame then starts over.
- **Frames one after another, one synced ahead**
  ([0036](adr/0036-frames-render-one-after-another.md)). The coordinator
  announces frame N+1 (`kFrame`, with its products' prim paths) once every
  product of N is folded, and denoises and writes N on a thread of its own
  while N+1 renders: a product film stays N's until its write ends, and
  no film of N+1 of that product is let go (`kFilmSend`) until then. The
  render node's host syncs N+1 while its devices render N, its session
  holding the frame from the devices (`delegate::Session::CommitFrame`),
  and commits it on every device only on N+1's announcement, once it has
  checked the products announced against its own sync's, leaving
  (`kLeave`) on a mismatch. A device that runs out of memory at its commit
  (`kResourceExhausted`: Embree's or CUDA's out of memory, or OptiX's,
  through the GPU module's `ModuleOutcome::kOutOfMemory`) sits the frame
  out, which is no error, and every frame after it: its commit stopped
  halfway, and the host copies that could make it whole again are freed,
  so the frames in progress retire it and give it no change set and no
  pass again (`src/delegate/frames_in_progress.h`); the CPU device drops
  what it holds then. `kCommitted` reports each device's fit and the
  memory it holds, a retired device sitting out each frame, and only the
  devices that fit count toward the render node's requests and its
  blocks. A frame that no device of any render node in the run
  fits, every one of them having committed it, would be asked for by none:
  the coordinator fails the run with `kResourceExhausted`, naming the
  frame, rather than wait.
- **Display and progress, from the coordinator's side alone.** The display
  (`include/umbra/render/display.h`, the interface tev implements) shows the
  coordinator's own film of one product frame at a time, the oldest of the
  frame not yet whole: `Begin` as its turn comes, an `Update` after each
  film of it folds, `End` once it holds every pass. The film it folds into
  swaps at every fold, so between two folds the current film is copied into
  the display's own buffers (`src/coordinator/film_display.h`); it asks no
  render node for anything. A denoised var shows nothing there: the frame is
  denoised once it is whole, after its products have left the display. Each
  product frame's "Rendering <file>" line counts the passes folded plus, per
  render node, the passes its heartbeats say its devices finished that no
  product film holds yet (`include/umbra/coordinator/product_progress.h`): a
  render node's feeds count each batch its devices render
  (`device::PassFeed::Rendered`), and its heartbeat, every second, carries
  the counts of the current frame's product frames, cumulative. So the line
  moves between two films, at most a heartbeat behind, counts each pass
  once, whether its heartbeat or its film comes first, and takes a lost
  render node's finished, unsent passes back off. The lines show in the
  display's order. A render node's rate is measured from its films only.
- **Figures, from the render nodes to the coordinator.** The coordinator
  alone sums a frame up, reports it and reads its hints
  ([0023](adr/0023-phases-are-timed-and-reported.md),
  [0025](adr/0025-a-run-ends-with-measured-hints.md)). Each render node
  sends its raw figures of frame N once N is over for it, as N+1 is
  announced or the run ends (`kFigures`,
  `include/umbra/remote/render_node_figures.h`): the sync of N, which ran
  while N−1 rendered, the commit and render of N, each device's fit,
  commit, passes, batches and render time per product frame, each device's time
  waiting for work (its waits for a block or a product's end, counted by
  `device::BatchLog` around the feed's waits, and the time from its frame's
  finish to its end), the time its devices waited while a film of theirs
  went out, its peak RSS, its machine's state over the frame and the
  scene's file system; the load with its first frame. A clean leave
  carries them with `kLeave`. After `kEnd` the render node waits for the
  coordinator to close the connection, and the coordinator waits at most
  5 s for the last frame's figures. The coordinator keeps them by frame
  and render node, measures each render node over the frame itself (the
  passes and films folded, the bytes received, its rate, the passes that
  returned, whether it was lost or left), and once the frame's write has
  ended and every render node still in the run has sent its figures,
  reports it (`include/umbra/coordinator/frame_report.h`): the summary line
  at info, the hints, `HintsOf` once for itself and once per render node on
  that render node's figures, the network rules once per connection and
  `too-few-passes` once, and the request's `frame_ended`, which writes the
  frame's `stats.<frame>.json`, `render_nodes` holding every render
  node's raw figures, device by device; a lost render node's entry holds
  the coordinator's measures alone, with `lost: true`. The objects of the
  frame statistics in that file are `include/umbra/render/report_json.h`'s.
  Once the run ends, after the last frame's summary, the coordinator logs
  the cluster map at info
  (`include/umbra/coordinator/cluster_map.h`), read from every frame's
  report: each render node's passes folded, its percentage of the render's
  and its rate, and under it each device's share, split as its figures
  split them, its rate and its time waiting for work; the percentages are
  rounded by Hamilton's method (`include/umbra/core/apportion.h`) so that
  they add up. The `cluster` component's debug lines
  name each join, assignment (with the rate that sized it and the passes
  left), commit and leave (with the passes returned).

## 6. Runtime view

### A render

`umbra render` is a coordinator and a render node, as two processes on
one machine
([0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)): it
forks a render node of its own, which joins the coordinator over TCP on the
loopback, as a render node of a cluster joins over the network.

```text
umbra render scene.usda                                     apps/umbra
  read the options; a usage error costs nothing
  listen on the loopback; with --cluster, on --interface's  cluster
    address or every address, and open the mDNS sockets
  fork, before any thread, unless --devices=none ─────────┐
                                                           │
 coordinator (the parent)                                  │ render node (the child)
  start oneTBB, initialize the libraries; read the         │  ignore SIGINT, SIGTERM,
    hardware, refuse a --devices that names none           │    SIGTSTP; hide progress
  read the render settings, the products' names and the    │  start oneTBB, initialize
    time codes from the stage's layers, without payloads   │    the libraries, resolve
  check the frames' file names and classify the run        │    --devices
    directory <root>/<scene>/<settings>/<frames>: empty,   │  connect to 127.0.0.1 ──┐
    resumable, or refused                       [resume]   │                         │
  with --cluster: probe for the cluster's name and         │                         │
    announce it (see Finding the coordinator)              │                         │
  create the run directory, if it is missing               │                         │
                                                           │                         │
  handle the stop signals                                  │                         │
  Coordinate: open the stage, read the settings ◄──────────────── kRun ─────────────┤
    through UsdRender, reserve the films                   │  open the stage [load],  │
                                                           │    sync the first frame  │
    accept it when its stage is the coordinator's ◄──── kJoin: identity ────────────┤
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

The fork comes before anything starts a thread: a child forked from a
process with threads may only call async-signal-safe functions until it
execs, since a lock another thread held stays held in it, and oneTBB,
OpenUSD and CUDA all start threads and take locks as they initialize. So
the parent reads its options and opens its listening sockets, which start
none, and forks; each process then starts oneTBB and initializes the
libraries it uses itself. The child runs `umbra join`'s entry point
(`apps/umbra/commands/join.h`), given the coordinator's loopback
endpoint instead of a cluster to search, with the options already read,
`-q` and `UMBRA_LOG` among them; it closes its copies of the parent's
sockets. It waits for its welcome as long as its parent lives, not
`kHandshakeTimeout`: the parent starts accepting only once it has read the
stage's plan and begun the run, which a large stage makes slow, and a
parent that ends first closes its listening socket, which resets the
connection waiting there, or refuses one not yet made: the child then ends
with no warning of its own, since the parent says why it ended. It ignores
the signals a terminal sends to its foreground process group, which reach
the coordinator too: the coordinator alone decides whether the run suspends
or cancels, and tells the render node as it tells any. It writes on the
inherited stderr what a standalone render node writes, each line in one
`write(2)`, but no progress, which the coordinator shows. It ends when its
connection closes, and the coordinator reaps it; a child that dies is a
render node lost. One that ends before it joins, as when it cannot reach the
coordinator or create its devices, closes no connection the coordinator
holds: the coordinator asks the parent each round whether its child still
runs (`RunRequest::awaited`), and fails the run without a cluster once it
has ended and no other render node is in the run or joining it, rather than
wait for one that never comes.

`--dry-run` stops the flow after the options are read: it listens on
nothing, forks nothing and reads no hardware. It initializes the
libraries, reads the render settings, the products' names and the time
codes as the coordinator does, without payloads, checks the frames' file
names, and names the run directory without classifying it, which is the
business of whatever runs the render, such as penumbra
([0056](adr/0056-a-tasks-run-directory-decides-its-state.md)). It prints
the version of its fields (`schema`), then what it resolved, the scene,
the settings, the settings' directory and the time codes, as one line of
JSON on stdout, serialized by `ext::json`, and creates nothing; its fields
are in
[apps/umbra/README.md](../apps/umbra/README.md#checking-a-render-without-rendering-it).
penumbra refuses a line of a `schema` it does not read ([Formats that
outlive a build](#formats-that-outlive-a-build)).

`--devices=none` forks no render node: the coordinator then renders with
the render nodes that join its cluster alone, so without `--cluster` it is
a usage error at start. The coordinator reads the hardware too, after the
fork, only to refuse a `--devices` that names no device of the machine,
which the child would refuse and never join, and to show the devices.

The render node renders as a cluster's does (see
[A distributed render](#a-distributed-render) and
[Level 2: a coordinator and its render
nodes](#level-2-a-coordinator-and-its-render-nodes)): its session syncs each
frame through Hydra while the frame before renders, commits it on its
devices once announced, takes each product's passes from the blocks it is
handed, and sends back partial films. The first frame builds the chain of
Hydra scene indices from the stage to the render index; every later frame
only applies the edits made to the stage since the last, which usdImaging
queued, and moves that chain to its time, so only what was edited or varies
over time syncs again. A prim that depends on others is dirtied with them
through Hydra's dependency forwarding: the render settings, flattened with
their products and vars, sync again when a product's or var's attribute
changes or varies. Its session prepares no product's file: the coordinator
writes them, on its own machine.

The render settings are also read without Hydra, through the UsdRender
schema, by `ext::usd` (`include/umbra/ext/usd/render_settings.h`): the
RenderSettings prim a render uses, its products with the framing they
inherit, their vars and the stage's time codes, at a given time code, as
umbra's plain types. The coordinator, which has no render index, reads its
products through it. The rules that turn the settings into render products
(the implicit product, the vars umbra renders, the samples per pixel and
their default, the data window and every check of a product) are one
function of `render` (`include/umbra/render/settings_products.h`), which
takes a plain description of the settings prim: the delegate describes its
synced Hydra prim, and the coordinator what `ext::usd` read. A test feeds
one stage to both at several time codes and holds the coordinator's
products equal to the delegate's, so that the coordinator converts the
settings its render nodes render. What only a camera gives, each product's
worldToCamera and worldToNDC and its file's pixel aspect ratio, comes from
the commit of the frame (`kCommitted`) by the first render node to commit
it.

Each bracketed step is a phase, timed once where it runs, from its start to
its end, by the `ProgressPhase` of core, which reports it to the app's sink
that writes its line on stderr
([0023](adr/0023-phases-are-timed-and-reported.md)). A render node's phases
go into its session's frame statistics
(`include/umbra/render/frame_statistics.h`), which it sends the coordinator
once the frame is over (`kFigures`; what they hold is in **Figures**, in
[Level 2: a coordinator and its render
nodes](#level-2-a-coordinator-and-its-render-nodes)). The sync's figures
come from its prims: each prim's sync is timed by two reads of the clock and
summed per type of prim across Hydra's threads, as work, by the counter the
prims share (`src/delegate/sync_counter.h`), which also sums the dicings.
The coordinator times what it does itself: each product frame's render, from
its first pass handed out to its last folded, its denoise and its write,
whose IO comes from an `IoMeter` of core (`include/umbra/core/io_wait.h`).
Once a frame is written and every render node that rendered it has sent its
figures, or is gone, the coordinator reports it
(`include/umbra/coordinator/frame_report.h`): its summary line, at info, its
hints, and its file of the stats report (`apps/umbra/stats_report.h`),
serialized by `ext::json` and written to `stats.<frame>.json` in the run
directory, beside the frame's images: whole to a temporary file, then
renamed over its name, so that no reader sees half a frame and a resumed run
replaces only the files of the frames it renders again.

The same figures feed the hints
([0025](adr/0025-a-run-ends-with-measured-hints.md)): when they show that
the render waited on something outside umbra, a hint says which setting of
the system would lift it. The rules live in `render`
(`include/umbra/render/hints.h`), as one pure function from a frame's
statistics and the state of the system to the hints they fire. The state
of the system comes from a `SystemMeter` of core
(`include/umbra/core/system_figures.h`), started as the frame starts and
read as it ends: the major faults, the cgroup's memory and CPU limits, the
times it reached them and the time they throttled umbra, and the CPUs umbra
may run on, each from a file of umbra's cgroup v2 or a system call, never
on a device's thread. The coordinator evaluates them on its own machine's
figures and on each render node's, which the hint then names; it reads the
network rules per render node's connection: the TCP segments sent to it
and sent again, from its connection's `TCP_INFO` (`Connection::link`), and
the largest each end's kernel lets the connection's buffers grow, against
the time the render node's devices waited while its films went out (see
**Figures** in
[Level 2: a coordinator and its render
nodes](#level-2-a-coordinator-and-its-render-nodes)); and `too-few-passes`
on the frame's passes against the devices it fit. The frame's line of the
report carries what fired, under `hints`, and each finding is logged once.
umbra never changes the system and runs none of the commands a hint
suggests. Each hint, with what fires it, is in
[apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#hints-at-the-end-of-a-run).

### Suspending, cancelling and checkpoints

`umbra render` suspends, cancels and checkpoints its run on the
coordinator's side ([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md),
[0035](adr/0035-only-the-render-node-renders.md)): its signal handlers set
the run's `RunControl` (`include/umbra/render/checkpoint.h`), which the
coordinator reads each round, and the render node of its fork ignores the
signals. The coordinator holds the checkpoint's films itself, and asks no
render node for one. What the user sends and sees is in
[apps/umbra/README.md](../apps/umbra/README.md#suspending-and-cancelling-a-render).

```text
 signal handler ── SIGTERM, SIGTSTP: suspend ─┐   RunControl, atomics: the
                ├─ SIGINT: count ─────────────┤   first request wins; once
                └─ once the run stops: write  │   it stops, signals change
                   "already suspending; Ctrl-\ │   nothing
                   ends at once", or          │
                   "already cancelling; …"    │
                                              ▼
 coordinator's thread, each round (between two folds):
   CancelConfirmation, on the coordinator's clock: a new interrupt starts
     a pending cancel for 5 s, its countdown on the progress line ─► a
     second within them requests the cancel; none, and it lapses
   RunControl: cancel ─► kEnd, close ─► delete `checkpoint`
               suspend ─► no block from now on; kStop to every render
                 node, and to each that joins ─► each sends its films,
                 which fold, and leaves (kLeave), or is lost ─► none left:
                 the frame before written ─► write `checkpoint`
   last render node gone, no cluster ─► the frame before written
     ─► write `checkpoint` ─► the run fails, resumable
   the frame before could not be written ─► write `checkpoint`, of that
     frame ─► the run fails, resumable
   interval past, the frame before written whole ─► copy each product's
     current film and its folded ranges ─► checkpoints' thread
     (src/coordinator/checkpoints.h) writes `checkpoint` while the
     coordinator answers its render nodes
```

A run is running until it completes, is suspended or is cancelled, or
fails. The signal handlers, installed once the run directory exists, only
store the request in the `RunControl`, an atomic: SIGTERM and SIGTSTP
request a suspend, while SIGINT is only counted. Each round, the
coordinator's `CancelConfirmation`
(`include/umbra/coordinator/cancel_confirmation.h`) reads the count on the
coordinator's clock: a first SIGINT starts a pending cancel, shown for 5
seconds as a countdown, the progress notice
(`core::SetProgressNotice`), which the app shows at the end of the progress
line, or as one log line off a terminal; a second
within them requests the cancel; without one, the cancel lapses, and the
next SIGINT asks again. Once the run suspends or cancels, a signal changes
nothing, and the handler says so with `write(2)`; only SIGQUIT
ends umbra at once. Suspended, the coordinator writes the checkpoint once
more, says that the same command resumes the run, and the app exits with
75; cancelled, it deletes the checkpoint and the app exits with 130. From
the moment a suspend is asked, no block goes out, not even one the fold that
ends a product would answer: render nodes stop on what they hold, each
device finishing the batch it renders, and leave once their films have gone
(`kStop`, then `kLeave`).

A checkpoint is each product film's current film (`ProductFilm`, the
passes folded into it with their ranges), its count plane a part of its
own beside its vars' (`umbra:samples`), copied between two folds on the
coordinator's thread, which alone folds; the render nodes hear nothing of it. Every film
carries the ranges of passes its means average (`PassRanges`,
`include/umbra/device/pass_ranges.h`), so a checkpoint knows exactly which
passes it holds. Frames render one after another
([0036](adr/0036-frames-render-one-after-another.md)), and a checkpoint
holds one frame, the current one: a periodic one due while the frame before
is written waits for the write to end, and the checkpoints of a suspend and
of a run without render nodes are written once it has. A product whose
product film the write still held holds no pass then, or its resumed
checkpoint's.
A frame is thus in its files or in the checkpoint, and a write that fails
keeps it so: the write's thread frees a product film only once the
product is in its file, so no periodic checkpoint of the next frame
replaces the last, the coordinator finds the failure at its next round,
reports no such frame, and ends the run with the write's error, having
written the checkpoint of the frame that failed
(`FrameWrite::CheckpointOfFailed`, `src/coordinator/frame_write.h`). In it
the products written before the failure hold no pass, their films the next
frame's by then, and are rendered again; the product that failed and those
after it hold their films, folded whole, and are only written. What the next
frame had rendered is given up. `resume`
(`include/umbra/resume/checkpoint_file.h`) writes the parts through
`ext::oiio`, beside the last and renamed over it, with the run's identity in
every header: umbra's version and commit, the scene and settings, and the
SHA-1 of every layer the coordinator digested as it opened the stage; no
texture, since it reads none. `RunRequest::checkpoints` says where and how
often, every 15 minutes of the coordinator's clock
(`coordinator::kCheckpointInterval`), and `RunRequest::control` is the
`RunControl`; `RunFigures::stopped` says how the run ended, which the app
maps to 75 or 130, and `RunFigures::checkpoints` holds the writes' figures.

### Resuming a run

`umbra render` continues the run whose checkpoint is in the run
directory, which it finds there before anything slow
([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md),
[0030](adr/0030-a-run-writes-into-its-own-directory.md),
[0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)), on
the coordinator's side (`RunCheckpoints::start`). Before it renders, the
coordinator logs, at info, the run directory, the frame it resumes at and
how many passes of each of that frame's products the checkpoint holds.
What the user sees of it is in
[apps/umbra/README.md](../apps/umbra/README.md#resuming-a-render).

```text
 coordinator: read `checkpoint` ─► CheckSameRun, FirstFrameToRender
   ─► refusal: kFailedPrecondition, "the checkpoint cannot be resumed: ..."
 each product frame of the checkpoint's frame:
   check its file, samples, data window and vars ─► PassLedger(spp, held)
   its films start ─► ProductFilm::Resume: the checkpoint's counts, means
   and ranges are the current film ─► the render nodes' films fold into it
```

`resume` (`include/umbra/resume/resume.h`) reads the checkpoint back
through `ext::oiio`'s multipart reader, and the coordinator refuses it, with
no override, at the first part of the run's identity that differs from the
run's now, since the films' samples are of the scene as it was, and
refuses a checkpoint it cannot read the same way. A refusal is a usage
error that says to remove the run directory; the run directory,
the checkpoint included, is left as it was. The plan's frames before the
checkpoint's are skipped, and the checkpoint's frame is the current frame
every render node's `kRun` names; the stats report writes the files of the
frames it renders, replacing the checkpoint's frame's. The run
directory is found again by its name, which the command line's frames give,
so each task of a render farm resumes its own.

Each product frame's ledger (`include/umbra/coordinator/pass_ledger.h`)
starts with the checkpoint's passes folded, so that its counter hands out
only the others: when the passes missing are one range up to the samples
per pixel, as after a suspend, it starts there; when they have gaps, as a
crash's periodic checkpoint leaves them, each block is cut at the end of
the gap it falls in, by the `device::PassCounter` the ledger holds
(`include/umbra/device/pass_counter.h`), so no block spans a held pass.
Its fold (`include/umbra/coordinator/product_film.h`) starts from the
checkpoint's film, as if one film of those passes had folded; a product the
checkpoint holds whole ends at once, and its progress starts from them.
Every pass thus reaches the fold exactly once, and the count-weighted mean
is the image of a run that never stopped, up to the rounding of the fold.
The render nodes that render the rest, their number and the cluster need not
be the first run's.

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
commits the frame, which it does once the frame before is finished and
its coordinator announces this one
([0036](adr/0036-frames-render-one-after-another.md)). The change set is
read only during the commit: after it, a device holds everything it
renders from, and reads nothing else while it renders. The change set
views the host copies, so they live until every device has committed the
frame. The frame in progress that owns the change set
(`src/delegate/frames_in_progress.h`) releases them: the last device to
commit has it do so on its own thread; when some device never will, as when
the frame was not handed to the devices or the render halted, the next
frame releases them as it begins, once no device can still read them, and
before its sync writes them.

As it commits, each device counts its own figures
(`include/umbra/device/commit_figures.h`): the bytes its allocations hold
after the commit, those it copied, its structures kept, refitted and
rebuilt, its TLAS's instances, and the time of each part. A CPU device
counts what Embree allocates for it through Embree's memory monitor, which
charges each allocation to the device whose arena makes it, and to none
once that device has gone, though a oneTBB pool thread of its arena lingers; a
GPU device
counts the CUDA memory umbra allocates on its GPU, and hands its figures
back across the module's ABI as plain data. As each device commits, the
frame in progress keeps its figures, and the last device to commit reads
them into the frame statistics, on its own thread: the commit's info line
ends with the bytes held, summed over the devices, and each device's figures
go to the debug log, one line per device.

### Sample passes from one counter

```text
 coordinator: each product frame's ledger hands out blocks of passes,
   0 up to the product's samples per pixel

 render node: the product's counter, fed by its blocks (BlockFeed)
 cpu0 ── take batch (~100 ms) ─► render into its device film ─► take batch ─► …
 cpu1 ── take batch (~100 ms) ─► render into its device film ─► …
 gpu0 ── take batch (~100 ms, one launch) ─► render into its device film ─► …
              │ a partial film due, or a device waiting for passes:
              │ after the batch rendering, each hands its device film over
              ▼   and restarts it at zero passes
 partial film: the hand-overs merged, weighted by count ─► coordinator,
   which folds it into the product film
```

A sample pass is one sample of every pixel; pass s draws sample s of each
pixel's sequence at the frame, so a pass computes the same on any device
and on any render node
([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)). Each
device takes batches of passes from its product's counter, fed by the
blocks the coordinator hands its render node, so a faster device simply
takes more. Each device film holds the running mean of its device's samples and
each pixel's count of them; the merge into a partial film, and the
coordinator's fold of the partial films, weigh each pixel by its counts,
which makes the mean of every sample of it.

A batch lasts about 100 ms on every device (`kBatchTarget`,
`include/umbra/device/batch_size.h`): a device's first batch of a product is
one pass, and each later one is the target over its time per pass, smoothed
by an exponential moving average, at least one pass and at most what its
feed holds at hand, and, while D devices take from the product, at most one
part in 2D of that, so that no device takes the last passes while the others
wait ([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
The cut of the passes thus changes from run to run, and with it how the
running means round: an image is the same up to rounding, on one device too.

The products of a frame overlap on the devices:

```text
 cpu0 ── product 0 ─────────┐── product 1 ──────────────────┐── product 2 ── …
 gpu0 ── product 0 ───────────────┐── product 1 ─────────────────┐── …
                                  └─► host: product 0's last partial film
                                      goes, while the devices render
                                      product 1
```

Each product has its own counter, and each device its own film of it, so
a device that finds no pass left in a product moves to the next at once,
while the devices that hold the product's last batches finish them, rather
than every device waiting out the product's tail
(`src/delegate/frame_render.h`). Each device's host thread renders the
products in order, and leaves a product whose feed holds nothing for one
whose feed holds passes, coming back to it when it is given passes again,
as a lost render node's return; the render node finishes the products in
order: once every device has left a product for good, its feed ended,
its last partial film goes, while the devices render the later ones. A
product's render phase starts on the first device that reaches it, and its
line shows once the products before it are finished, so one line is drawn at
a time; its time runs from that start to the last device's return. A device
that fails halts the frame: every product's counter stops, and no device
starts a product it has not started; the error names the device. It is
decided and not built that a GPU that fails sits out the rest of the run
instead, its lost passes going back to the coordinator
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

Frames do not overlap on the devices
([0036](adr/0036-frames-render-one-after-another.md)):

```text
 host ── sync N+1 ───────────────┐            ┌─ sync N+2 ─ …
 cpu0 ── N: product 0 ── product 1 ─┐ commit N+1 ── N+1: product 0 ── …
 gpu0 ── N: product 0 ── product 1 ─┘ commit N+1 ── N+1: …
```

The host syncs frame N+1 while the devices render N, and holds it from
them; once N is finished and the coordinator announces N+1, the render
node commits it on every device, through the frame pipeline
(`FramePipeline`, `src/delegate/frame_render.h`), whose device threads
persist across the frames. No device ever holds two frames. Each frame in
progress owns its own passes, films and render buffers, created for it and
destroyed once it is finished (`src/delegate/frames_in_progress.h`).

### A distributed render

```text
 coordinator: umbra render --cluster=studio   render node: umbra join --cluster=studio
 ──────────────────────────────────────────   ───────────────────────────────────────────────
 listen on every address, or --interface's    search for the coordinator of studio by mDNS
   and the loopback; announce studio          (see Finding the coordinator); one at an
                                                address of its own: connect to 127.0.0.1
 accept: welcome, number 1, 2, ...  ◄──────── hello: build
 challenge: has a token, nonce Nc   ────────► answer: has a token, nonce Nr,
 check the proof in constant time   ◄────────   HMAC(token, Nc ‖ Nr ‖ hello)
 verdict: accepted, HMAC(token,     ────────► check the coordinator's proof
   Nr ‖ Nc); or refused, saying why
 kRun: scene, settings, frames,     ────────► open the stage by the same path [load]
   the frame in progress
 accept when its stage is the       ◄─kJoin── host, devices, the stage's identity
   coordinator's (kAccepted), refuse
   saying what differs (kRefused)
 kFrame N, its products' paths      ────────► commit N, synced ahead, on each device
                                    ◄─kCommitted─ each device fit or sat out; each
                                                product's view of N
 blocks of rate × T passes, and T,  ◄─request─ while it holds fewer passes than its
   T chosen from its films' costs   ──block──► devices that fit; devices render them
 kFilmSend once the product film   ◄─ready─── a partial film due every T of its
   is free                          ──send───► last block, by swap and zero, header
 fold it; its cost, from kFilmSend  ◄─chunks──   then chunks
   to its fold, chooses T again
 kFrame N+1, and N's write          ────────► commit N+1, sync N+2
                                    ◄─kFigures─ N's figures
 heartbeats both ways, every second
 kEnd, after the last frame         ────────► its last figures; destroy the devices;
                                                search for the next coordinator
 SIGINT or SIGTERM on the render node: its devices finish their batches, its
   films go out, then kLeave with its figures; it exits
```

A distributed render is one coordinator and the render nodes that join
it, on one machine and on several alike: `umbra render` forks one of its
own, unless `--devices=none`, and every render node of its cluster,
`umbra join`, joins it. What each side does, the identity check, the blocks,
the films and their fold, losses and leaving, figures and progress, is in
[Level 2: a coordinator and its render
nodes](#level-2-a-coordinator-and-its-render-nodes); the messages are in
`include/umbra/remote/protocol.h`.

Before the run, a cluster with a token admits only the machines that hold
it ([0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)):
after the welcome, each end proves it holds the cluster token by the
HMAC-SHA-256 of the other's nonce, drawn for this connection, so the token
never crosses the network and an answer recorded on one connection is
worthless on the next (`include/umbra/cluster/token.h`). A token on one end
alone, or a wrong proof, is refused by both, each naming why; without a
token on either end, the cluster is open, and both commands warn of it at
startup. The token comes from `UMBRA_CLUSTER_TOKEN` or from the file of
`--cluster-token-file`, which only its owner may access; `umbra render`
reads it before its fork, and its render node holds it too. The traffic
after the handshake is neither encrypted nor authenticated per message: a
cluster on an untrusted network runs inside a private network or VPN. How
a cluster is set up and what its commands print is in
[apps/umbra/README.md](../apps/umbra/README.md#clusters).

`umbra join` (`apps/umbra/commands/join.h`) runs until
SIGINT or SIGTERM. For each coordinator it finds, it connects, creates its
devices, opens the stage through the render delegate
(`apps/umbra/node_stage.h`) and serves the run
(`include/umbra/remote/render_node.h`); then it destroys its devices, with
the stage, which frees the run's render data, and searches again, whether
the run ended, it left, or its coordinator was lost; which coordinator it
tries next, and which it does not try again, is in
[Finding the coordinator](#finding-the-coordinator). A signal during a
run asks it to leave cleanly: its films go out first, and the coordinator
hands out again what no film holds; a second signal ends it at once.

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
  for each movie: read every frame's header; one rate,      movie, ext::oiio
    window and aspect ratio, even size, evenly spaced,
    the layer present
  for each movie:
    each frame: read its layer into the     [measuring]     movie, ext::oiio
      display window, convert it through                    ext::ocio
      the ACES 2.0 HDR view to PQ, and
      measure its light levels
    open <product>.mp4.tmp with MaxCLL and MaxFALL          ext::ffmpeg
    each frame: read and convert it again,  [encoding]      movie, ext::ocio
      into Y′CbCr 4:2:0, and append it                      ext::ffmpeg
    finish the movie, renamed over <product>.mp4            ext::ffmpeg
    the movie's summary line                                apps/umbra
```

Every check runs before the first frame is converted, so a usage error
costs a read of the headers. The frames are read twice rather than kept,
since the movie's static metadata must be in its header, before the first
picture, and is known only once every picture is seen; a long movie needs
the memory of one picture. The rate is `framesPerSecond` over the time
codes between two frames, as exact fractions; frames missing between the
first and the last are listed. libaom encodes on its own threads, at a
fixed constant quality. The two bracketed steps are phases of the progress,
"Measuring <movie>" and "Encoding <movie>"
([0023](adr/0023-phases-are-timed-and-reported.md)). The command's options
and what makes a sequence of frames a movie are in
[apps/umbra/README.md](../apps/umbra/README.md#making-a-movie).

### Finding the coordinator

```text
 coordinator: umbra render --cluster=studio     render node: umbra join --cluster=studio
 ───────────────────────────────────────────     ───────────────────────────────────────────────
 open the mDNS sockets, listen on a TCP port     open the mDNS sockets
   and on the loopback
 probe for studio._umbra._tcp.local ×3, 250 ms   query _umbra._tcp.local after
   an answer: fatal, naming its machine            20-120 ms, then 1, 2, 4 s ... 1 h
 announce ×2, 1 s apart (SRV port, A, TXT) ────► found: SRV host and port,
 answer queries from a thread of its own           the source address to connect to,
 while the frames render                           127.0.0.1 when it is its own
                                                 refresh at 80-95% of the SRV's TTL
 the run ends: goodbye, TTL 0 ─────────────────► withdrawn; search for the next
```

Both halves live in `discovery`, each a state machine that takes the time
and the messages heard as arguments and says what to send and when, run
over the sockets of `ext::mdns` by a driver
([0024](adr/0024-workers-find-their-coordinator-by-mdns.md),
[0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).
The coordinator probes on the main thread, before it opens the stage, so a
taken name stops it early; then the announcer's thread announces and
answers until the render returns, and the goodbye leaves as it is
destroyed, whether the render succeeded or not. Probing follows RFC 6762:
two coordinators that probe at once break the tie by comparing their
records, and the loser, probing again, draws the winner's answer.

The render node's search, the finder, runs on its main thread until
SIGINT or SIGTERM. It hands back a coordinator once one is known and its
wait has passed: after a failed try it waits 1 s, then 2 s,
4 s and so on up to 30 s, while it listens on, and a new coordinator is
tried at once. A coordinator it joined is not offered again until it
leaves it or the coordinator withdraws or expires. The records do not say
which build of umbra a coordinator is, and the render node tries every
coordinator of its cluster; the handshake tells builds apart, and a
coordinator of another build refuses the render node there, each end
naming both builds ([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md),
[0057](adr/0057-the-protocol-has-no-version-of-its-own.md));
so do a coordinator of another cluster token, and one whose stage the
render node's is not, after it has opened it. The render node warns once and
does not offer that coordinator again until it withdraws or expires or
another takes its place.

The coordinator always listens on the loopback, 127.0.0.1: without
`--cluster` there alone, at a port the system chooses, for the render node
of its fork; with `--interface`, on a second socket at the port it
announces (`cluster::TcpListener`); on every address otherwise, which
holds it. A render node that finds the coordinator at one of its own
machine's addresses connects to 127.0.0.1 instead, so a render node beside
its coordinator, forked or started by hand, is reached over the loopback.

### The farm's engine

penumbra's engine holds a render farm's queue
([0054](adr/0054-penumbra-is-umbras-render-farm-manager.md),
[0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). A job
comes to it resolved, its image digest, its tasks, their frames and their
run directories given; the engine refuses only what its own state shows, a
job whose run directories belong to a job still in the queue. Every change
to its state is one transaction under one lock, in one process; nothing
else connects to its database. How a farm is set up and used is in
[apps/penumbra/README.md](../apps/penumbra/README.md).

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

A task's queue position is its job's id, then whether it was queued again
after a suspend or a loss, which puts it first of its job, then its place in
the job's frames: there are no priorities and no preemption. A stop takes a
job's queued tasks out of the queue and marks its running ones, whose
agents learn it from the answer to their next heartbeat and suspend them
with SIGTERM: a 75, or a death by SIGKILL after the grace period, then
leaves the task stopped, never queued again. A job's state follows its
tasks': running while one runs, queued while one waits, completed when all
completed, failed when one failed or was cancelled, stopped otherwise; it
is finished once none is queued or running, and only a finished job is
forgotten. Every task done, retried, lost, stopped or refused, every host
joined, quarantined, disabled or enabled, is an event of the engine,
recorded with its job, task and host. `GET /api/v1/output` streams the
invocations' output and those events as they come, reading what the farm
recorded every half second.

### A host's agent

`penumbra agent` runs on each host, as a container of its own, with the
rootless podman socket of a user of the host's own
([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). The
engine never connects to it: it calls the engine, every heartbeat period
H, one step at a time.

```text
agent (penumbra/agent/agent.py)          podman                     engine
  introduce, until the engine answers ──────────────────────────────► refuse another version
  every H:
    list its containers by label  ───► ps --filter label=penumbra.invocation
      exited: report the status ──────────────────────────────────► acknowledge
              remove it ─────────────► rm
      running: the invocation it runs (one an agent restarted finds)
    heartbeat: its new output ───────► logs --timestamps ──────────► append; stop?
      stop ordered ──────────────────► stop -t <grace>: SIGTERM, then SIGKILL
      images no active job uses ─────► rmi
    no answer for F: fenced; stop ───► stop -t <grace>
    runs none, not fenced, no mount
      missing: take ─────────────────────────────────────────────────► an assignment
        pull the job's image by digest ► pull (failed: a host fault) ► report the fault
        start it ────────────────────► run -d --network=host --device nvidia.com/gpu=all
                                         -v <mount>:<mount> --label ... <image> render ...
  SIGTERM: stop the invocation (75), report it, goodbye ────────────► the host offline
```

A container keeps its exit status until it is removed, which the agent does
only once the engine acknowledged its report: so an agent that restarts
loses no exit status, and one that cannot reach the engine reports it later.
An invocation runs as the container's root, which rootless podman maps to
the host's user, so the files umbra writes on the farm's mounts are that
user's.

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

- **A render farm** run by penumbra has one engine, `penumbra engine`, on
  any machine the hosts reach over HTTP, with its database and its
  invocations' output in its data directory, and an agent,
  `penumbra agent`, on every host, as a container with the rootless podman
  socket of a user of the host's own, the host's GPUs and the farm's mounts.
  The agent runs each invocation as a container of the release image above,
  pinned by digest, on the host's network, with its GPUs through their CDI
  specification and the farm's mounts at the same paths
  ([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)).
  The users submit with the command line, installed from the release's
  wheel with pipx on their machines, which need podman for the job's
  dry-run.
- **The penumbra image**, `ghcr.io/sergioffpc/penumbra`, tagged as the
  release image is (`X.Y.Z`, `X.Y`, `X`, `latest`), holds the engine and
  the agent: penumbra, from the release's wheel, in a virtual environment
  of its dependencies pinned by hash, on Ubuntu with its Python and the
  podman client, running as UID 65532 from `/var/lib/penumbra`, the
  engine's data directory (`docker/penumbra.Dockerfile`). It compiles
  nothing, so the release workflow builds its `linux/amd64` and
  `linux/arm64` images in one build, the arm64 one under QEMU, which
  [0029](adr/0029-linux-arm64-is-a-native-target.md) allows an image that
  compiles nothing; their image index is signed with cosign and carries its
  SLSA provenance and SPDX SBOM.
- **The release image** holds umbra, the libraries it loads and their
  license texts, with no shell and no package manager. FFmpeg's libraries
  come with their corresponding source, which their LGPL asks for, and
  umbra with its bash completion, for an image built on it that has a
  shell. Its
  Ubuntu libraries are cut with Chisel slices
  ([0005](adr/0005-releases-are-a-chiseled-image.md)). It is a manifest
  list of two platform images, `linux/amd64` and `linux/arm64`, each built
  natively by the release workflow on a runner of its architecture, from
  which `podman run` pulls the one of its machine
  ([0029](adr/0029-linux-arm64-is-a-native-target.md)). Each platform image
  is signed with cosign and carries its SLSA provenance and SPDX SBOM; the
  manifest list, which the tags name, is signed and carries its SLSA
  provenance. Both platform images carry the GPU module, with the CUDA
  runtime linked into it
  ([0062](adr/0062-gpu-devices-on-both-architectures.md)).
- **The GitHub Release** of each `vX.Y.Z` tag carries no build of umbra: its
  notes are the version's section of `CHANGELOG.md`, and its assets the
  Sigstore bundles of the manifest list's build provenance
  (`umbra-X.Y.Z.intoto.jsonl`) and cosign signature
  (`umbra-X.Y.Z.sigstore.json`) and, for each platform image, those of its
  build provenance (`umbra-X.Y.Z-<arch>.intoto.jsonl`) and signature
  (`umbra-X.Y.Z-<arch>.sigstore.json`), and its SBOM
  (`umbra-X.Y.Z-<arch>.spdx.json`); then the penumbra image's
  (`penumbra-X.Y.Z.intoto.jsonl`, `penumbra-X.Y.Z.sigstore.json`,
  `penumbra-X.Y.Z.spdx.json`), and penumbra's command line, its one binary
  asset: the wheel `penumbra-X.Y.Z-py3-none-any.whl`, which `pipx install
  <url>` installs.
- **Targets**: umbra and its toolchain and dependency layers build natively
  for two targets, each with one baseline, chosen by the processor of the
  build machine ([0029](adr/0029-linux-arm64-is-a-native-target.md),
  [0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)):
  x86-64 at `x86-64-v3`, and arm64 at `armv8.2-a+fp16+dotprod+rcpc`, the
  Neoverse N1's features with generic tuning, which ISPC gets as
  `--cpu=cortex-a78` for Open Image Denoise's kernels. The deps workflow
  fails when a library of the arm64 image uses SVE, which the baseline
  lacks and the arm64 runners have, outside the functions it selects at run
  time. The toolchain, deps and release images are each a manifest list of a
  `linux/amd64` and a `linux/arm64` image, built on runners of each
  architecture, and the devcontainer pulls the one of its host. CI builds
  and tests umbra on both, on the hosted runners of each architecture.
  Before any library initializes, umbra checks that the CPU has every
  feature of its target's baseline, from CPUID on x86-64 and from the
  kernel's HWCAP bits on arm64, and stops with a fatal line that names what
  is missing instead of an illegal instruction. The toolchain image carries
  the NVIDIA development stack on both, from the redist archives of
  `linux-x86_64` and `linux-sbsa`, and LLVM's NVPTX backend; the GPU module
  and the dependencies' GPU backends are built on both, and CI compiles them
  on both without running them
  ([0062](adr/0062-gpu-devices-on-both-architectures.md)).
- **CPU devices**: one per NUMA node. Each binds the memory policy of its
  oneTBB arena's threads to its node, so its copies, BVHs, film and
  everything else its batches read live in the node's memory; a
  container's default seccomp profile allows it only with `--cap-add SYS_NICE`, and
  without it umbra warns and renders with its memory where the kernel
  places it.
- **GPU devices**: one per usable GPU. umbra links only the loader; the
  loader opens `libumbra-gpu.so`, from `lib/` next to umbra's `bin/`, with
  `dlopen` when it is installed and a usable GPU exists, and refuses one
  whose ABI version is not its own: a hash of the headers that define the
  ABI, `module_abi.h` and every header of umbra's it includes, which the
  build computes (`cmake/UmbraModuleAbi.cmake`), so a module left over
  from another build, or from before a change to one of those headers, is
  not loaded. The module links
  the CUDA runtime statically and calls the driver's OptiX, which compiles
  the module's embedded PTX when a device first renders. No other binary
  needs the CUDA driver.
- **tev** runs outside umbra, on the host (`--display=tev`) or wherever
  `--display` points by a URL, `--display=tev://<host>[:<port>]`.
- **Clusters**: a coordinator, `umbra render --cluster=<name>`, and its
  render nodes, `umbra join --cluster=<name>`, each run umbra on
  their own machine, on one local network that carries multicast; a
  coordinator's machine also runs the render node of its fork, a second
  process, unless `--devices=none`. mDNS runs on UDP port 5353, to the
  group 224.0.0.251, on every interface with IPv4 multicast but loopback,
  or the one `--interface` names; its sockets set `SO_REUSEPORT`, so umbra
  shares the port with an `avahi-daemon` on the same machine. The
  coordinator listens on the TCP port `--port` names, or on one the system
  chooses, on every address or on the address of `--interface` and on the
  loopback, and announces it. Each render node opens one connection to it
  there, or on the loopback from the coordinator's own machine, and renders
  on its own machine's devices, which it creates for each run and destroys
  at its end. Every render node opens the scene itself, by the path the
  coordinator gives, so the scene's files must be at the same paths on
  every machine, on a file system they share; the coordinator alone writes
  the images. Multicast does not cross a container's own network, so umbra
  in a container joins a cluster with `--network host`.

## 8. Crosscutting concepts

### Host copies, change sets and device memory

The render delegate is the only place where scene data has umbra's types
and lives on the host. A host copy lives until every device has committed
the frame it was synced for, since the change set views it. A device never
reads a host copy while it renders:
it copies what a change set hands it into its own memory at the commit, and
renders only from there, so a CPU device on another NUMA node or a GPU never
reaches across the machine
([0013](adr/0013-devices-render-from-their-own-memory.md)). Dense ids per
kind of prim let every device hold its prims in flat tables.

No allocator is passed around: no type is parametrized by one and no
function takes one
([0064](adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md)).
Allocations use the C library's allocator. Where they land is the thread's
memory policy: a CPU device binds its arena's threads to its node, so what
they allocate and first touch is on the node. What a device holds is counted
by the device: its copies count their own bytes, Embree's memory monitor
counts Embree's, and a GPU counts its CUDA buffers, all into `held_bytes`. A
CPU device keeps the copy of each group of a prim's members an update
replaces together in a monotonic arena (`src/device/cpu/copies.h`), which
hands its arrays out of a few chunks and frees them at once, so that a
commit of many small prims makes one allocation per group rather than one
per array.

### The hot path

The hot path is the integrator, from a pixel's camera ray to its color in
the film. Everything that allocates (copies, acceleration structures,
films, samplers' caches) happens at the commit or at a device's first
render, or between two batches, where the ranges of passes a film holds
grow as it gains them rather than being reserved for the samples per pixel
asked for. Within a batch of sample passes, the render of a tile of pixels,
from its first pixel to its last, is declared `[[clang::nonblocking]]`
(`src/device/cpu/render.cc`), with every function it calls; the hand-out of
a batch's tiles to a device's threads is the scheduler's work, outside the
hot path ([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).
clang rejects a call to anything not declared so, and the `rtsan`
preset fails if one allocates, locks or blocks at run time
([0003](adr/0003-no-allocations-on-the-hot-path.md)). A bridge redeclares
nonblocking the library functions the hot path calls.

### Errors and diagnostics

Errors are values: an operation that fails returns
`std::expected<T, Error>` and does not log; the caller that gives up reports
it once, as `fatal:`. Diagnostics go to stderr, one line each, filtered by
level and component with `UMBRA_LOG`; stdout carries only results. umbra
exits with 0 on success, 1 on failure and 2 on a usage error
([0002](adr/0002-cli-diagnostics-on-stderr.md)). Libraries' own diagnostics
are routed into the same log by their bridges, each as its component, and
the GPU module's through the log function the loader hands it
(`core::LogHook`). `core` only reports: each enabled message and each
phase's begin and end go to a sink installed at run time, and without one
nothing is written; the sinks that present them on stderr are `apps/umbra`'s
([0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)).
How each phase of a render is timed and reported, at info, at debug and in
a JSON file per frame, is decided in
[0023](adr/0023-phases-are-timed-and-reported.md).

A fatal signal (SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT) is reported on
stderr before it ends umbra: the signal and its reason, the version and
build, and the stack, each frame with its object, its offset there and the
function it lies in, with the frame's offset in it, and each object's build
ID, from which `llvm-symbolizer` adds the file and line offline. Abseil's
symbolizer names the functions inside the handler, from each object's symbol
table, which umbra's builds keep though its symbols are hidden, and
demangles them without allocating; `dladdr` names those it does not find,
when the object exports them
([0034](adr/0034-stack-reports-name-their-functions.md)). `main` installs
the handler once for every command. It runs on the thread's alternate signal
stack, so a stack overflow is reported too, and it uses only calls that are
safe in a signal handler. It formats into a fixed buffer, unwinds with
LLVM's libunwind, which reads the call frame information and so walks
through code without frame pointers, starting from the registers the signal
interrupted rather than through the handler and the kernel's sigreturn
trampoline, and finds the objects with `_dl_find_object`; only `dladdr` and
the unwinder may wait on the loader's lock, and a ten-second watchdog bounds
the report. Then it restores the signal's default action and raises the
signal again, so the core dump, the exit status and the run's checkpoint
state stay what they would be.

SIGUSR1 writes the stacks of every thread on stderr, and umbra carries on;
SIGQUIT (Ctrl-\) writes the same, then dies of the signal
([0033](adr/0033-diagnostic-signals-are-handled-in-process.md)). `main`
installs this handler beside the crash report's, and both write their
frames and objects alike (`stack_trace.h`). A thread can unwind only its
own stack, so the thread that receives the signal asks each other thread,
listed from `/proc/self/task`, with a signal of its own
(`rt_tgsigqueueinfo`); each walks its stack into a slot of its own, and the
first thread writes them all once they have answered, or after three
seconds, listing a thread that has not with `no answer`. No lock is taken,
and the request carries the report's generation, so that a late answer
never overwrites a later report's slot. The signals interrupt blocking
calls, which return `EINTR` even with `SA_RESTART`: umbra's own calls retry
it, so asking for the stacks never breaks a connection
([CONTRIBUTING.md](../CONTRIBUTING.md#interrupted-system-calls)).

### Bridges to third-party libraries

A bridge, `umbra::ext::<dependency>`, makes one dependency ergonomic for
umbra: it shares among the modules the work of keeping umbra's rules at
that dependency's calls, such as turning a call that throws into one that
returns `std::expected`. It is not a gateway: any module may call a
dependency directly, and uses its bridge when the bridge offers what it
needs ([0032](adr/0032-a-bridge-is-not-a-gateway.md)). Only the bridges and
the render delegate are built with exceptions and RTTI. umbra's logic stays
outside the bridges
([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)). Each bridge
is described in [src/ext/README.md](../src/ext/README.md).

### Color

ACEScg is the reference color space. OpenColorIO, through its bridge,
converts every color the delegate syncs from the color space it was authored
in, with the config `$OCIO` names or OpenColorIO's built-in CG config
([0007](adr/0007-spectral-rendering-from-acescg.md)).

Light is carried as spectra. Each sample of a pixel draws the four
wavelengths of its path
([0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)), and
the ACEScg color it meets is uplifted to its spectrum at them. The observer
reduces them to the CIE XYZ that the film's `color` holds: on every device,
on the wire, in the product film and in a checkpoint, which says
so, so that a film of RGB is never resumed into one of XYZ. Each device
holds its own copy of the tables this reads, the uplift's and the
observer's, about 1.2 MB, computed as umbra builds and embedded in the
executable and in the GPU module (`src/spectrum/README.md`). The coordinator
turns XYZ into ACEScg in one place, `render::ShowPlane`
(`include/umbra/render/film_color.h`), before the denoise, the display and
the product's file, whose `chromaticities` say that its colors are ACEScg.
The render vars that hold no light, the albedo, the depth and the normal,
are kept as they are.

Movies leave ACEScg
through the config's display `Rec.2100-PQ - Display` and its view
`ACES 2.0 - HDR 1000 nits (P3 D65)`
([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). Color
spaces, the config and the transforms between them are explained in
`include/umbra/ext/ocio/ocio.h`.

### Materials

A material reaches the delegate as a Hydra material network of MaterialX
nodes, UsdPreviewSurface or OSL shaders, and leaves it as a neutral network:
nodes, parameters and connections in umbra's types, its colors in ACEScg. A
mesh without a material, or with one that does not translate, renders with
its `displayColor` or 18% gray
([0008](adr/0008-materials-cross-as-neutral-networks.md)). The material
model is explained in `src/delegate/material.h`.

### Math

umbra's code names umbra's math types, the `math` module's: points,
vectors, directions, normals and transforms typed by their coordinate space
([0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)),
and 2D values, projections, boxes and rotations typed so too
([0067](adr/0067-the-rest-of-imath-carries-its-space.md)).
Imath is the framework underneath, from the delegate down to the GPU
kernels, which compile Imath's `IMATH_HOSTDEVICE` functions with nvcc;
no module but `math` and the bridges names it, which `checks/imath.py`
checks. Gf
types stay at the Hydra boundary: the delegate converts them where it reads
them. Where a library fixes a layout (Embree's, OptiX's, OpenEXR's), umbra
converts at that crossing ([0019](adr/0019-imath-is-the-math-framework.md)).
The rules are in [CONTRIBUTING.md](../CONTRIBUTING.md#math).

### Single-source code

The code every device runs (the sampler, a path's wavelengths and their
reduction to a color, camera rays, the pixel filter and the film's
accumulation, light shapes and their sampling, the path tracer's light) is
written once, marked `UMBRA_HOST_DEVICE`, and compiled by clang for the CPU devices and by
nvcc for the GPU module.
It lives in modules of its own, `sampling`, `spectrum`, `camera`, `film`,
`light`, `material` and `integrator`, between `device` and the devices'
backends; each backend supplies only the trace of a ray
([0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)). The path tracer is written so too, as
wavefront stages joined by path queues
([0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)):
what a stage computes for one path is single-source, but for intersection
and OSL shading, and how the paths are laid out, queued and scheduled is
each backend's own code
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

### Determinism

A frame's image depends on the stage, the frame and the frame's number in
the run alone, not on the history of the session that renders it: a frame
synced after the frames before it, in order, and one jumped straight to
give the same image on one CPU device, up to the order of the running means
(`tests/delegate/session_test.cc`). The sampler is seeded by the pixel, the
pass and the frame's number alone: the coordinator numbers the run's frames
from 0, in the order of their time codes, and announces each by its number,
so every render node and a resumed run draw the same samples of a frame,
and two frames of a run draw different ones. The number is the run's own:
the first frame of every run is number 0, so the first frames of two runs,
such as two tasks of a penumbra job, of one frame each by default, draw the
same samples, and a frame rendered by a run over other frames may draw
others. Dicing is a function of the frame's view. An id means something
only inside the process that gave it, and nothing a pass computes depends
on its value or its order.

OpenUSD names a stage's native instance prototypes (`/__Prototype_1`, ...)
in the order composition registers them, which varies from process to
process, unless `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` is 1. Render nodes
that open the same stage must agree on those names, so umbra requires the
variable: before a command that does work (`devices`, `render`, `join`,
`encode`), `main` (`apps/umbra/main.cc`) checks that the environment holds
1, and stops with a usage error that says why and how to set it otherwise.
umbra cannot set it itself: OpenUSD reads each of its settings once, as its
libraries load, before `main`, and keeps the value, so a variable set in
`main` reaches neither the process nor the child of its fork. The
devcontainer, the deps and release images, every test (`umbra_add_test`)
and the macro benchmarks set it.

### Threads

oneTBB is the one thread pool: each CPU device renders on an arena bound to
its node, and OpenImageIO and Open Image Denoise run on oneTBB too
([0001](adr/0001-onetbb-thread-pool.md)). Hydra syncs the prims in parallel
on oneTBB, and the sync of a subdivision mesh refines its faces in parallel
within it. On a render node, every device commits and renders from a host
thread of its own, which lives for the whole render (`frames` runs them);
it is decided and not built that a GPU's sleeps while a batch runs, rather
than spin on a core the CPU device could use
([0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md));
the render node reads its connection on the thread that serves the run,
syncs and commits each frame from a second (`frame`), sends its partial
films from a third (`films`), posts its heartbeats from a fourth
(`heartbeat`), and sends every small message posted, its devices' block
requests and film requests included, from a fifth (`outbox`), so that no
device waits on a send. The coordinator answers its render nodes from the
thread that runs the render, accepts them on a thread of its own (`accept`),
sends its heartbeats from another (`heartbeat`), taking turns with that
thread to send, one whole message at a time, watches its sends from
another (`send watch`), writes each frame from
another while the next renders (`write`) and its periodic checkpoints from
another (`checkpoint`), and announces its cluster from another
(`announcer`). Each phase whose progress line is shown has a timer thread
of the app's sink that writes it (`progress`). Every
thread, and every oneTBB pool thread as it enters a device's arena, first
configures itself (`core`'s `thread_setup.h`): its floating-point
configuration (flush-to-zero, denormals-are-zero) and the alternate signal
stack (`signal_stack.h`) the crash report of `apps/umbra` runs on. Each
thread umbra starts names itself then, after what it does (`progress`,
`accept`, `device-0`), and the oneTBB pool threads are named `tbb-worker-<n>` as
they first enter the main thread's implicit arena or a device's, by an
observer of that arena (one that only ever serves another thread's arena,
or a library's, keeps `umbra`); the main thread keeps the program's name.
`top -H`, a debugger and the thread stacks show these names.

`umbra render` forks its render node before any thread starts, oneTBB's
included, and each of the two processes starts its own threads after the
fork; [A render](#a-render) says why.

### Safety

The compiler and the analyzers enforce the code's safety guarantees:
no unchecked buffer access outside regions justified by a `// SAFETY:`
comment, lifetime and nullability annotations, Clang Thread Safety Analysis,
explicit conversions, and sanitizers in CI. What none of them sees, the
invariants that hold between structures, such as the passes a ledger holds
and the render nodes that hold them, or a film and the write or send that
reads it, is asserted where it lives with `UMBRA_ASSERT`, on in every
build: a broken one ends the process with its line and a crash report,
rather than a frame corrupted silently or a run that hangs; the hot path
uses `UMBRA_DEBUG_ASSERT`, compiled out of Release, and the public functions
of the rendering modules state their contracts with it, as `UMBRA_EXPECTS`
and `UMBRA_ENSURES`: uniforms within [0, 1], directions of unit length,
densities above 0, finite values
([0059](adr/0059-invariants-no-type-expresses-are-asserted.md)). umbra's own
parsers of bytes from outside its build are fuzzed by ClusterFuzzLite: of the
network, the mDNS records decoder, the framing, handshake and cluster token's
messages of a cluster's connections, and the decoders of the messages of a run
that cross them (`include/umbra/remote/protocol.h`); of files, the photometry
and the TILT data of IES profiles, and the parts of a checkpoint
([CONTRIBUTING.md](../CONTRIBUTING.md#fuzz-targets)). The rules are in
[CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules); the security
requirements they serve, the threat model and the assurance case are in
[docs/security.md](security.md).

### Formats that outlive a build

A cluster runs one build, and the handshake refuses a peer of another
([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)), so the protocol
between a coordinator and its render nodes has no version: any change to
its messages takes nothing but a new build
([0057](adr/0057-the-protocol-has-no-version-of-its-own.md)). A few formats
are read by another build, or by another program, than the one that wrote
them; they stay still from one build to the next, and a change to one is a
decision of its own:

| Format | Read by | Where | A change |
| --- | --- | --- | --- |
| The greeting's layout: the frame's header, the numbers of `kHello` and `kWelcome`, and the greeting's magic, role, session and build | Every build, to refuse another naming both | `include/umbra/cluster/frame.h`, `include/umbra/cluster/message.h` | One-way: builds on either side of it no longer refuse each other clearly |
| The mDNS service type, `_umbra._tcp` | Every build that browses the link | `include/umbra/discovery/cluster.h` | One-way: a render node no longer finds a coordinator of an earlier build |
| The TXT keys of a coordinator's build, `version` and `commit` ([0070](adr/0070-the-txt-record-says-the-build.md)) | People and their scripts, through `avahi-browse`; no program of umbra's | `include/umbra/discovery/cluster.h` | Two-way: no build reads them |
| The run directory's file names: `checkpoint`, `stats.<frame>.json`, and the directory's own, `<a>-<b>` or `<a>-<b>x<step>` | penumbra, which reads a task's run directory ([0056](adr/0056-a-tasks-run-directory-decides-its-state.md)) | `src/resume/`, `apps/umbra/stats_report.cc`, `apps/penumbra/penumbra/commands/run_directory.py` | Two-way: penumbra is released with umbra |
| The stats file's schema, its `schema` field | Scripts, run after run | `apps/umbra/stats_report.cc`, [apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#reporting-a-renders-figures) | Two-way: `schema` is bumped |
| The dry-run line, `umbra render --dry-run`'s JSON, its `schema` field | penumbra, from whichever release a job's image holds | `apps/umbra/commands/run_plan.cc`, `apps/penumbra/penumbra/commands/render.py` | Two-way: `schema` is bumped, and penumbra refuses one it does not read |

A checkpoint is not among them: a resume demands the build that wrote it
([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)), and penumbra pins
each job's image by digest so that its resumes run that build
([0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)).

### Builds and CI

Development and CI run through forge (`python3 -m forge`, `forge/`): one
command per domain (build, check, bench, image, release, ...), each way to
run it a flavor that an option selects, such as `check --all` or
`bench --compare`. One table (`forge/commands.py`) holds the commands, their
flavors and options; the command line, its help and the bash completion
are written from it.
`check --since BASE` runs only the tests a change can affect
(`forge/test_selection.py`): the include graph that `lint --since` uses
(`checks/affected.py`) leads from the changed files to the targets that
compile them, and the target graph CMake writes to the test executables
that depend on those; a narrowed run is never the gate.
The checks (`checks/`) report each failure as prose on
stderr and, on request (`lint --json`), as a JSON record of its file, line,
rule and message, both from one structured failure (`checks/report.py`);
the clang-tidy, clang-query, pylint and actionlint findings are read back
from the tools' output into the same record. ctest writes the tests' JUnit
report (`check --junit`). A lint or test job that fails turns them into its
summary and keeps them as artifacts.

Every CMake preset compiles through ccache, which the toolchain image
carries, so a build recompiles only the files whose source, flags or
compiler changed. CI runs through forge in the deps image, and a pull
request runs only the jobs the kinds of files it changes need
(`forge/changes.py`). Each build job keeps its preset's compiler cache
between runs, and the lint job clang-tidy's results
(`checks/clang_tidy_cache.py`), so that a change to one file recompiles and
reanalyzes little more than that file. Every test and every CI job has a
time limit, so that a hang ends it. The coverage, the benchmarks of
`benchmarks/` and the weekly scan for known vulnerabilities inform, and
gate nothing. The commands and the tests' limits are in CONTRIBUTING.md
([Daily commands](../CONTRIBUTING.md#daily-commands),
[Testing policy](../CONTRIBUTING.md#testing-policy)), the jobs, their caches
and the dependencies in maintaining.md
([Continuous integration](maintaining.md#continuous-integration),
[Third-party dependencies](maintaining.md#third-party-dependencies)), and
the benchmarks in [benchmarks/README.md](../benchmarks/README.md).

### Code that teaches

Each C++ file opens with a description that teaches the theory it
implements, and each shared concept has one owner file the others point at
([0020](adr/0020-code-teaches-rendering-theory.md); see
[CONTRIBUTING.md](../CONTRIBUTING.md#documentation)). Every comment and
document is plain and in the present tense: short sentences, the answer
first, and intuition before formula
([0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md); see
[Writing](../CONTRIBUTING.md#writing)).
