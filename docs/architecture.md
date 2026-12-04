# Umbra architecture

How umbra works and how it is built, in the sections of
[arc42](https://arc42.org/) that umbra has content of its own for: 1 to 8.
The decisions behind it are recorded in [docs/adr/](adr/), and its terms are
those of [GLOSSARY.md](../GLOSSARY.md). Each module's detail lives in its
README, and the rendering theory in the C++ file that owns it
([0020](adr/0020-code-teaches-rendering-theory.md)).

## Contents

- [1. Introduction and goals](#1-introduction-and-goals)
- [2. Constraints](#2-constraints)
- [3. Context and scope](#3-context-and-scope)
- [4. Solution strategy](#4-solution-strategy)
- [5. Building block view](#5-building-block-view)
- [6. Runtime view](#6-runtime-view)
- [7. Deployment view](#7-deployment-view)
- [8. Crosscutting concepts](#8-crosscutting-concepts)

## 1. Introduction and goals

umbra is a command-line path tracer for USD scenes. It opens a USD stage,
reads it through Hydra, renders the render products its `UsdRender` settings
describe on every CPU NUMA node and NVIDIA GPU of the machine at once, and
writes each product as an OpenEXR file, its color optionally denoised. It
can show the frames in tev as they render. Its integrator is a placeholder
today: the pipeline from the stage to the files is complete, but `color`
shows the unlit base color of what each camera ray meets first (see the
README's Status).

### Quality goals

| Priority | Goal | What it means |
| --- | --- | --- |
| 1 | Physical realism | Lights are physical and light everything; controls with no physical meaning are ignored, with a warning ([0009](adr/0009-lights-light-everything.md), [0010](adr/0010-lights-are-physical.md)). Every color is converted to one reference color space, ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)). |
| 2 | Throughput on all the hardware | Every CPU NUMA node and GPU renders the same frame at once, each from its own memory, so no device waits on another's memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)). |
| 3 | A predictable hot path | Rendering never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)). |
| 4 | Safety | C++ gets as many safety guarantees as it allows: memory, lifetime, thread, nullability and conversion safety, enforced by the compiler, the analyzers and CI. |
| 5 | Teachability | The code teaches the rendering theory it implements to a reader learning computer graphics ([0020](adr/0020-code-teaches-rendering-theory.md)). |

## 2. Constraints

| Constraint | Why |
| --- | --- |
| Linux on x86-64, at `x86-64-v3` (AVX2, FMA, BMI2) | The platform built, tested and released. |
| Linux on arm64, at the features of the Apple M2 (`-mcpu=apple-m2`, Armv8.6-A), CPU devices only | umbra and its dependency layers build natively there, for Podman on Apple silicon ([0029](adr/0029-linux-arm64-is-a-native-target.md)). |
| An NVIDIA GPU of compute capability `sm_120` or newer, with a driver of R590 or newer, is optional, on x86-64 | The GPU device runs on CUDA and OptiX 9.1, which are not built for arm64. |
| Scenes enter only through Hydra | umbra has no scene format of its own ([0006](adr/0006-scenes-enter-through-hydra.md), [0012](adr/0012-umbra-is-a-hydra-renderer.md)). |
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
  with its layers, textures,        read through   │              │     one per render
  IES profiles, .oso shaders)       Hydra          │              │     product and frame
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

| Neighbour | What crosses |
| --- | --- |
| User | The command and its options in; on stderr, the devices a render runs on, its progress, warnings and errors ([0002](adr/0002-cli-diagnostics-on-stderr.md)); the exit status. |
| USD stage | The prims Hydra syncs: meshes, lights, cameras, materials, instancers, render settings, products and vars. |
| OpenColorIO config | The color spaces colors are converted from; OpenColorIO's built-in `ocio://cg-config-latest` when `$OCIO` is not set. |
| OpenEXR files | Each render product of each frame, one layer per render var, with its frame and the stage's frame rate (`frame`, `framesPerSecond`); `umbra encode` reads them back. |
| MP4 movies | `umbra encode`'s movie of each product of a run: HDR10 AV1, its rate from the frames' `framesPerSecond` and spacing ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). |
| tev | Each product's whole image every few hundred milliseconds as its samples come in, over tev's TCP protocol. |
| Other machines of a cluster | With `--cluster`, by multicast DNS on the local network: the coordinator's probes for its cluster's name, its announcement and answers, and its goodbye; a worker's queries for the coordinator ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)). Over each worker's two TCP connections to the coordinator: its join and the change sets, blocks of sample passes and frame parameters it renders from, one merged film per render product back, its leave with the passes it returns, and heartbeats both ways ([0022](adr/0022-remote-devices-are-reached-over-tcp.md)). |
| CPUs and GPUs | The devices: one per NUMA node, one per usable GPU. |

Out of scope: an interactive viewport, a scene format or editor of umbra's
own, and other operating systems or GPU vendors.

## 4. Solution strategy

| Decision | How umbra realises it |
| --- | --- |
| umbra is a Hydra renderer ([0006](adr/0006-scenes-enter-through-hydra.md), [0012](adr/0012-umbra-is-a-hydra-renderer.md)) | Its render delegate syncs the stage's prims into host copies; it has no scene of its own. |
| Devices are CPU NUMA nodes and GPUs, each rendering from its own memory ([0004](adr/0004-render-devices.md), [0013](adr/0013-devices-render-from-their-own-memory.md)) | At each commit the delegate hands every device a change set; each device builds its own render data from it, in its own memory. |
| The hot path never allocates, locks or blocks ([0003](adr/0003-no-allocations-on-the-hot-path.md)) | Allocation happens at the commit; render functions are `[[clang::nonblocking]]`, checked by clang and by RealtimeSanitizer. |
| A frame renders in sample passes taken from one counter ([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md), [0027](adr/0027-devices-run-one-frame-ahead.md), superseded for render nodes by [0036](adr/0036-frames-render-one-after-another.md)) | Devices of any speed share the work of a product without a scheduler, and a display shows the whole image as its samples accumulate. |
| Subdivision surfaces are diced in the sync ([0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)) | Devices only ever receive triangles. |
| Materials cross as neutral networks ([0008](adr/0008-materials-cross-as-neutral-networks.md)) | A material reaches the devices as nodes, parameters and connections, with no type of OpenUSD, MaterialX or OSL. |
| Colors are converted to ACEScg ([0007](adr/0007-spectral-rendering-from-acescg.md)) | OpenColorIO converts every color as the scene syncs, from the color space it was authored in. |
| Lights are physical ([0009](adr/0009-lights-light-everything.md), [0010](adr/0010-lights-are-physical.md)) | Light linking and artistic controls are ignored, with a warning. |
| oneTBB is the one thread pool ([0001](adr/0001-onetbb-thread-pool.md)) | The CPU devices, the libraries that thread (OpenImageIO, Open Image Denoise) and umbra share it. |
| A bridge makes a dependency ergonomic, and is not a gateway to it ([0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md), [0032](adr/0032-a-bridge-is-not-a-gateway.md)) | Any module may call a dependency directly, through its bridge where the bridge offers what it needs. |
| Imath is the math framework ([0019](adr/0019-imath-is-the-math-framework.md)) | One set of vector and matrix types from the delegate to the GPU kernels; Gf stays at the Hydra boundary. |
| Diagnostic signals are handled in-process ([0033](adr/0033-diagnostic-signals-are-handled-in-process.md), [0034](adr/0034-stack-reports-name-their-functions.md)) | SIGUSR1 writes every thread's stack and umbra carries on; SIGQUIT writes it and dies; every blocking call retries `EINTR`; every frame is named with its function, in the handler. |
| Releases are a chiseled image ([0005](adr/0005-releases-are-a-chiseled-image.md)) | No shell, no package manager; only what umbra loads. |
| Remote devices are reached over TCP ([0022](adr/0022-remote-devices-are-reached-over-tcp.md)) | A coordinator's workers render as one more device of its render: each holds a replica of the render data, built from the change sets it receives, takes blocks of passes from the product's counter, and sends back one merged film; the coordinator merges and denoises. |
| Only the render node renders ([0035](adr/0035-only-the-render-node-renders.md)) | A distributed render's coordinator reads the render settings without Hydra, hands out passes and folds films, with no scene and no devices; each render node opens the stage itself, syncs and commits it on its own devices, and renders the passes it is handed. It runs beside the workers' path, which it is to replace. |
| A cluster runs one build of umbra ([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)) | Two builds may compute a sample pass differently, so every machine of a cluster runs the same one, and the protocol between them is internal to it: a change to it is not a breaking change. |
| Workers find their coordinator by mDNS ([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)) | The coordinator announces its cluster as a DNS-SD service, after probing that the name is free; a worker browses for it. umbra speaks mDNS itself, with no daemon. |
| Movies are encoded by FFmpeg with libaom ([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md), [0030](adr/0030-a-run-writes-into-its-own-directory.md)) | `umbra encode` reads a completed run's frames from its run directory, through the stage's render settings, and encodes each product's into one HDR10 AV1 MP4 in two passes, through OpenColorIO's ACES 2.0 HDR view. |

## 5. Building block view

### Level 1: the executable and its modules

```text
┌──────────────────────────────────────────────────────────────────────┐
│ apps/umbra   command line, device choice, OpenEXR output, tev display│
└───────┬───────────────────────────┬─────────────────────┬────────────┘
        │ opens a session           │ creates the devices │ announces or
        │                           │ and the workers     ▼ finds its cluster
        │                           │         ┌───────────────────────────┐
        │                           │         │ discovery  the cluster by │
        │                           │         │ mDNS: responder, browser  │
        │                           │         └───────────────────────────┘
        │                           │         ┌───────────────────────────┐
        │                           ├────────►│ remote  a distributed     │
        │                           │         │ render: the workers as    │
        │                           │         │ one device, a worker's    │
        │                           │         │ service, blocks of passes │
        │                           │         └─────────────┬─────────────┘
        │                           │◄──────────────────────┤ implements Device,
        │                           │                       │ drives a worker's
        │                           │                       │ devices, over cluster
        ▼                           ▼
┌────────────────────┐   ┌─────────────────────────────────────────────┐
│ delegate           │   │ device            interface, render data    │
│ Hydra render       │──►│                   views, change sets,       │
│ delegate: sync,    │   │                   single-source render code │
│ commit, render     │   │  ┌───────────────┐   ┌────────────────────┐ │
│ passes, denoise    │   │  │ device/cpu    │   │ device/gpu         │ │
└──────┬─────────────┘   │  │ one per NUMA  │   │ loader ─ dlopen ─► │ │
       │                 │  │ node, Embree, │   │ libumbra-gpu.so    │ │
       │                 │  │ oneTBB        │   │ CUDA, OptiX        │ │
       │                 │  └───────────────┘   └────────────────────┘ │
       │                 └──────────┬───────────────────────▲──────────┘
       │                            │ device/cpu and the    │ ext::embree, for
       │                            │ GPU module: their     │ the light shapes
       ▼                            ▼ bridges               │ it converts
┌───────────────────────────────────────────────────────────┴──────────┐
│ ext   one bridge per library: usd, embree, cuda, optix, oidn, oiio,  │
│       ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg             │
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
│         denoise, the products' files, the frame's figures, its       │
│         summary and the hints, over the ext bridges oidn and oiio;   │
│         the stage's identity, its layers' and its OCIO config's      │
│         digests                                                      │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ movie  for `umbra encode` of apps/umbra: a product's frames into an  │
│        HDR10 AV1 movie, PQ, Y′CbCr 4:2:0 and MaxCLL, over the ext    │
│        bridges oiio, ocio and ffmpeg                                 │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ resume  for `umbra render` and `umbra encode` of apps/umbra: the run │
│         directory, its checks and its emptying, and the checkpoint   │
│         file, written, read back and compared with the run's now,    │
│         over the ext bridge oiio                                     │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ cluster  the transport between a coordinator and its workers: two    │
│          connections each, framed messages, handshake; TCP or memory │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ core  version and build information, errors, log and progress,       │
│       number formats, IO figures of a phase, system figures, CPU     │
│       topology, NUMA memory policy, floating-point configuration,    │
│       thread setup, safety macros                   (used by all)    │
└──────────────────────────────────────────────────────────────────────┘
```

Each module is a static CMake library that sees only the headers of the
modules it depends on, and the graph between them is acyclic. A device
module depends on `device`, never the reverse. The bridges depend on
`core` and on one another, and `ext::embree` on `device` too, for the light
shapes it converts into Embree's user geometry; `device` itself depends on
no bridge, so `device/cpu`, which depends on both, closes no cycle.

| Block | Responsibility | Detail |
| --- | --- | --- |
| `apps/umbra` | Parses the command line, chooses the devices, reads the scene's render settings and has `resume` find the run directory it writes into and refuse one that holds files unless `--overwrite` empties it or `--resume` continues the run whose checkpoint is there, which it does only once the cluster, the devices and the session are ready, opens a session of the render delegate, writes each render product as an OpenEXR file in the run directory and streams it to tev as it renders, and writes each frame's figures to the JSON Lines report of `--stats` there. It turns SIGTERM, SIGTSTP and SIGINT into a suspend or a cancel of the run, and its thread of checkpoints has `resume` write the checkpoint of the frames in progress there every interval and as the run suspends. With `--cluster`, it listens for workers, adds them to the render's devices and announces the cluster while it renders, and `--devices=none` leaves the render to them; `umbra worker` searches for the coordinator of its cluster, renders its run on its own devices, and searches for the next. `umbra encode` reads the render settings again, has `resume` refuse a run directory that is missing or holds a checkpoint, finds each product's frames there through its `productName`, and has `movie` encode them beside them. `main.cc` sets up the process before any command runs: it configures the main thread as every thread is, has oneTBB's workers named, and installs the diagnostic signals: the crash report on the fatal signals (`crash_report.h`), and the thread stacks on SIGUSR1 and SIGQUIT (`thread_stacks.h`), which share how a stack is walked and written (`stack_trace.h`). Then it parses the command line (`command_line.h`) and hands it to the command, each of which has a file of its own in `apps/umbra/commands/`, with its options, its help and its run. The help and the bash completion that `umbra completion bash` prints (`bash_completion.h`) are written from the same tables (`program.h`). | `apps/umbra/main.cc`, `apps/umbra/commands/` |
| `movie` | The encoding of one product's frames into an HDR10 AV1 movie: the checks of a sequence and its rate, the conversion of each frame through OpenColorIO's ACES 2.0 HDR view into PQ, then 10-bit Y′CbCr 4:2:0, the MaxCLL and MaxFALL of a first pass, and the second pass through `ext::ffmpeg`. | [src/movie/README.md](../src/movie/README.md) |
| `resume` | What decides whether a run continues or starts over, and which files are deleted: the run directory, `<root>/<scene>/<settings>/`, the checks that a new run may start there, that `--resume` finds a checkpoint there and that `umbra encode` finds a completed run there, and its emptying for `--overwrite`, every entry in it and nothing outside it; and the checkpoint file, one multipart OpenEXR of the frames in progress with the run's identity in every header, written beside the last and renamed over it, read back, and compared with the run's now, refusing a resume whose run changed by naming what changed. What a checkpoint holds is `render`'s; `resume` owns the file, and depends on no render delegate, so that the coordinator, which links no Hydra, writes and reads it too. | [src/resume/README.md](../src/resume/README.md) |
| `discovery` | How a coordinator and its workers find each other by mDNS: the coordinator's probe, announcement, answers and goodbye, and the worker's queries, the coordinator it keeps, the backoff of its tries and the coordinator it ignores once refused at the handshake, each a state machine with no network or clock of its own, run over the sockets of `ext::mdns` by a driver. | [src/discovery/README.md](../src/discovery/README.md) |
| `delegate` | umbra's Hydra render delegate: its prims sync the stage into host copies, it commits them to every device, renders each product through a render pass and has `render` denoise its color. No OpenUSD type leaves it. | [src/delegate/README.md](../src/delegate/README.md) |
| `coordinator` | A distributed render's coordinator, which holds no scene, builds no render index and creates no device ([0035](adr/0035-only-the-render-node-renders.md)): it opens the stage through `ext::usd` only to read the RenderSettings prim through UsdRender, converts its products by the render module's rules, accepts the render nodes that connect at any time, sends each the run and accepts it only when the identity of the stage it opened, its layers' digests and its color configuration's (`render::StageIdentity`), is the coordinator's, refusing it otherwise, then frame by frame announces the frame, to each render node as it joins too, answers each render node's block request from the ledger of the oldest product not yet folded, passes returned by a render node lost or gone first, a block of the passes the render node renders in T at the rate measured from its partial films (with no rate, one pass per device that fit the frame), reserves two films per product at the start for its largest frame, lets each render node's film of a product frame go one at a time (`kFilmReady`, `kFilmSend`), folds it chunk by chunk into the product's films, double-buffered, and denoises and writes each frame's products once every pass is folded, while the next frame renders. It writes the run's checkpoint through `resume` from its own films, every interval and as it suspends or loses its last render node without a cluster, asking no render node for a copy; a suspend asks every render node to stop and waits for their films, a cancel ends the run and deletes the checkpoint, and a resumed run starts each product frame from the checkpoint's film and passes. It sends each render node a heartbeat every second, and survives losing one, silent, stalled, sending no film or closed, or one leaving: the passes it held and sent in no folded film are handed out again. Today it serves its render nodes over `InMemoryTransport` in tests, beside the workers' path, which `umbra render` still runs. | [src/coordinator/README.md](../src/coordinator/README.md) |
| `render` | What a render product and its render vars are, and what a render does with a frame once its sample passes are rendered, and what it measures of it, with no OpenUSD and no Hydra, so that the render delegate and a coordinator that holds no scene can share it: the render vars table and how a RenderVar prim's source, channels and channel type are read, the render buffers a product renders into, the writing of a product's OpenEXR file, the denoise of a product's color through `ext::oidn` and the GPU it runs on, the names of the products' files and the check that they can be written, the frame statistics and their JSON in the report, the summary lines of a frame and of a render, the hints, and the identity of a stage, a digest of each of its layers and of the OpenColorIO config through `ext::ocio`, which a checkpoint records and a coordinator compares with each render node's; and a run's stop requests and what its checkpoint holds. | [src/render/README.md](../src/render/README.md) |
| `remote` | A distributed render's two ends: `Workers`, the coordinator's workers as the last device of its render, which sends them each change set, a snapshot of its copy of the stage to a worker that joins while the run renders, hands them blocks of the product's passes, takes back the passes a worker that leaves did not render, and merges their films in the order of their session ids; and `Serve`, a worker's service of its coordinator, whose devices commit each change set and render from the blocks it asks for, and which leaves the run cleanly when stopped. The messages of a run and the change set's wire format. Beside them, the render node of [0035](adr/0035-only-the-render-node-renders.md): `ServeRun`, which opens the stage itself through a `NodeStage` its caller opens with the render delegate, joins with the stage's identity, or leaves saying why it cannot open it, syncs each frame while the one before renders and commits it once announced, checking its products against the announcement, asks for passes while it holds fewer than its devices, feeds them to its devices through one `BlockFeed` per product frame, and sends a partial film of each product frame every T, made by swap and zero, in chunks once the coordinator lets it, its other messages going out between two chunks, and at once when a device waits for passes; it leaves cleanly, its films sent first, on `kStop`, when asked to stop or when a device fails; once a frame is over it sends its figures of it (`render_node_figures.h`), each device's time waiting for work included; and the messages it exchanges with the coordinator (`protocol.h`). | [src/remote/README.md](../src/remote/README.md) |
| `device` | The `Device` interface and the frame parameters, the views of render data and change sets it is handed and the check of a change set, the pass counter, the hand-off and merge of the devices' films, and the rendering code every device shares (camera rays, pixel filter, sampler, film). | [src/device/README.md](../src/device/README.md) |
| `device/cpu` | The CPU device, one per NUMA node: Embree's BVHs built in the node's memory, rendered on a oneTBB arena bound to the node. | [src/device/cpu/README.md](../src/device/cpu/README.md) |
| `device/gpu` | The GPU device: a loader linked into umbra, and the module `libumbra-gpu.so`, over CUDA and OptiX, loaded at run time. Built on x86-64 only: an arm64 build has no GPU devices. | [src/device/gpu/README.md](../src/device/gpu/README.md) |
| `ext` | The bridges that make third-party libraries ergonomic for umbra, one thin layer over each library bridged. | [src/ext/README.md](../src/ext/README.md) |
| `cluster` | The transport between a coordinator and its workers: each worker's control and data connections, the framing of their messages by length and kind, and the handshake that refuses a peer of another build of umbra or another protocol version, naming both; over TCP, or in memory with no network. A coordinator listens for its workers through its `TcpListener`, and announces its port; `remote` accepts their connections and runs the render over them. | [src/cluster/README.md](../src/cluster/README.md) |
| `core` | The foundation: version and build information, errors, the log and progress on stderr and the number formats they show, the IO figures of a phase and the system figures a run's hints read, CPU topology, NUMA memory policy, floating-point configuration and what every thread sets up first, the bell a thread waits past, and the safety macros. | [src/core/README.md](../src/core/README.md) |

### Level 2: inside the render delegate

```text
 Hydra render index
        │ syncs
        ▼
 prims ─────────────► host copies ─────────► committer ──────► every device
 (mesh, instancer,    (umbra's types,        (diffs against       (change set
  light, material,     meters, Imath,         the ledger:          by dense id)
  camera, render       ACEScg; subdivision    what each device
  settings)            surfaces diced)        already holds)
                                                   │
 render task ── per product ─► render pass ─► render buffers ─► denoiser
                                (frame          (merged         (Open Image
                                 parameters,     films)          Denoise)
                                 pass counter)
```

- **Prims** convert what Hydra hands them into **host copies**, in umbra's
  types: lengths in meters, Imath vectors and matrices, ACEScg colors,
  subdivision surfaces diced to triangles.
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
  sync, and hands each frame's render products, each through a **render
  pass**, to the devices, which commit the frame as each moves to it, at
  most one frame ahead of the oldest frame not written.
- A **frame in progress** (`FrameInProgress`,
  `src/delegate/frames_in_progress.h`) owns everything of one frame from its
  sync to its write: its change set and the host copies it views, its
  render settings, its render passes and render buffers, its statistics and
  its progress for a checkpoint. The session, the render task and the
  checkpoint reach a frame only through `FramesInProgress`, which holds two
  at most.
- The render task creates, for the frame, the render buffers of each
  product's render vars. The **render pass** hands every device the frame
  parameters and a fresh pass counter, merges the devices' films into the
  render buffers once they have finished, and runs the **denoiser** on
  them.

### Level 2: inside a device

```text
 change set ─► commit ─► own copies ─► acceleration structures ─┐
 (views of     (ids      (in the       (per prototype, per       │
  host copies)  applied)  device's      light shape, one top     │
                          memory)       level)                   ▼
 pass counter ─► render a batch of passes ─► after the last batch (or a
                 into the film's running       batch after a display or a
                 means (camera rays,           checkpoint asks): copy the
                 sampler, trace, integrator)   film and its count of passes
                                               to the host
```

Both devices follow the same shape. The CPU device builds Embree BVHs and
renders a few passes per batch over every pixel on its arena's threads; the
GPU device builds OptiX GAS and IAS, and renders a batch of passes per
launch over the whole data window. Both run the same
single-source code for camera rays, the pixel filter, the sampler and the
film, compiled by clang for the CPU and by nvcc for the GPU.

### Level 2: a coordinator and its render nodes

```text
 coordinator (no Hydra, no device)                 render node
 ─────────────────────────────────                 ───────────
 ext::usd: RenderSettings by UsdRender;            delegate: OpenSession with
   the stage's identity (render)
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
 fold each chunk into the product's second film (FilmFold), swap at the end;
 measure a rate per render node and product; blocks of rate × T passes
 progress: folded + finished not yet folded (ProductProgress)
 display: the folded film, copied between two folds (FilmDisplay)
 render: denoise, write frame N's products while N+1 renders
 report N once written and its figures in: summary, hints, frame_ended
```

- The **coordinator** (`include/umbra/coordinator/coordinator.h`) reads
  the products of each frame through `ext::usd` and converts them by the
  render module's rules (`include/umbra/coordinator/products.h`), so that
  its film of a product lays its planes out as a render node's does. It
  holds a ledger of passes per product frame
  (`include/umbra/coordinator/pass_ledger.h`), and two films per product
  (`include/umbra/coordinator/film_fold.h`), reserved at the start for the
  product's largest frame over every frame of the run, the data window's
  pixels times the channels of the vars a device renders times 4 B; it logs
  the memory reserved at info, and a reservation that fails ends the run
  before any render node joins.
- **Joining, and the identity check.** Any number of render nodes take
  part in a run, each joining at any time: the coordinator accepts their
  connections on a thread of its own (`src/coordinator/members.h`) and
  sends each the run (`kRun`), with the frame in progress. The render node
  opens the stage itself, which may take minutes while the others render
  on, and joins (`kJoin`) with the identity of the stage it opened
  (`include/umbra/render/stage_identity.h`): each layer it used, by its
  identifier and the SHA-1 of its contents, as a checkpoint records them,
  and the SHA-1 of its OpenColorIO config's text, named by `$OCIO`. The
  coordinator computed its own as it opened the stage, and accepts the
  render node (`kAccepted`) only when the two are the same, the order of
  the layers aside; otherwise it refuses it (`kRefused`), naming the first
  layer that differs or is missing, or both configs, warns naming the
  render node, and closes its connection, and the render node warns of
  the reason once. One that cannot open the stage, or read a layer, leaves
  (`kLeave`) instead of joining, saying why, and the coordinator warns as
  of a refusal; one of another build or protocol version is refused before,
  by the greetings. An accepted render node is announced the current frame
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
  hand-overs, weighted by their passes, into the partial film the render
  node sends, instead of merging and denoising the films as a local
  render does.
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
  some render node may still render, returned passes first: no pass is
  kept for anyone. When that product has none left to hand out, the
  request waits, since a pass handed out may still come back; once every
  pass of the product is folded, none can, and every render node is sent
  an empty block of it, which ends its feeds of that product and those
  before it, and the requests that waited are answered from the next. A
  device that waits for passes hands its film over first
  (`device::FeedIdle`), and that film goes at once, whatever T says, so
  that the product's last passes fold without waiting for T. A request
  once every product is folded waits for the next frame's `kFrame`. A
  render node announced a frame while still on the one before, as one
  that joined at its end is, gives that one up: its feeds end, and its
  devices leave it. A product's end thus waits for its last films, up to
  about T on every render node at each product's end: the price of being
  able to hand a lost render node's passes to the others, whose devices
  cannot go back to a product they have left.
- **The film interval, T**, is the coordinator's, given in `kRun`: 1 s by
  default (`RunRequest::film_interval`). A partial film of a product frame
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
  goes at once, as its last film.
- **The protocol** (`include/umbra/remote/protocol.h`), under protocol
  version 2, carries the run, the frames, the blocks and the partial films,
  each film's planes in chunks; no scene crosses it.
- **Losses and leaving.** Each pass of a product frame is, in its ledger
  (`include/umbra/coordinator/pass_ledger.h`), not yet handed out, held by
  the render node it was handed to, returned, or folded: a render node
  holds a pass until a film of its holding it has folded. A render node is
  lost when its connection closes or fails; when it has been silent for
  5 s, the coordinator sending each a heartbeat (`kHeartbeat`) every
  second and judging silence only when nothing waits on the connection
  (`include/umbra/remote/liveness.h`); when a send to it makes no progress
  for 5 s, which a watchdog thread of the coordinator's watches, closing
  the connection to end the send; and when it holds passes and has sent no
  film for max(3·T, 3 passes at its slowest rate on what it holds), the
  rule that catches devices that hang while the heartbeat goes on, judged
  only once it has a rate and while no film of its waits on the
  coordinator. The coordinator closes its connection and every pass it
  held returns, to be handed out before any new one; its film arriving, if
  any, is discarded with the second film (`FilmFold::Drop`), the next film
  waiting is let go, and its finished, unsent passes leave the progress
  (`ProductProgress::Lost`). A render node leaves cleanly on `kStop`, when
  asked to stop (`ServeRun`'s stop token, which SIGINT and SIGTERM on
  `umbra render-node` request), or when a device fails with an error other
  than "the frame does not fit", which halts its render: its feeds hand out
  no more batches, its devices finish theirs, the film of every product
  frame in progress goes as at the product frame's end, and then `kLeave`,
  with the reason and, for a failure, the error; it then waits for the
  coordinator to close the connection. The coordinator returns what no
  film holds, warns of a leave for a failure, naming the render node and
  the error, and logs any other at info; the render goes on. Once the last
  render node is gone, the run waits for another with `--cluster`
  (`RunRequest::cluster`), saying so, and fails without. A render node
  whose coordinator is gone ends its run (`RunEnd::kCoordinatorLost`); its
  caller destroys its devices with the stage, and searches again.
- **A film's authorization.** A render node whose film of a product frame
  is due says so (`kFilmReady`) and sends it only once the coordinator
  answers `kFilmSend`, which it gives when no other film of the product is
  arriving, the others waiting in the order they asked. At most one film of
  a product is in flight, so no film waits whole in memory on either side,
  and a slow link stretches the interval between films by itself. The
  render node sends the film from its merged planes where they lie, header
  then chunks of at most 256 KiB, through its outbox (`src/remote/outbox.h`),
  which sends the block requests and heartbeats posted meanwhile between two
  chunks, so that none waits behind a whole film.
- **The fold, double-buffered.** Each chunk folds from the product's
  current film into its second film, float by float, as a batch of the
  film's passes taken into the mean of those folded
  (`device::UpdateMean`): the result is the mean of the films weighted by
  their passes, in any order, and no buffer holds a whole film as it
  arrives. Once the film's last chunk has folded, the two films swap and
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
  while N+1 renders: a product's films stay N's until its write ends, and
  no film of N+1 of that product is let go (`kFilmSend`) until then. The
  render node's host syncs N+1 while its devices render N, its session
  holding the frame from the devices (`delegate::FrameCommit::kWhenAsked`),
  and commits it on every device only on N+1's announcement, once it has
  checked the products announced against its own sync's, leaving
  (`kLeave`) on a mismatch. A device the frame's render data does not fit
  (`kResourceExhausted` at its commit) sits the frame out, which is no
  error; `kCommitted` reports each device's fit and the memory it holds,
  and only the devices that fit count toward the render node's requests
  and its blocks.
- **Display and progress, from the coordinator's side alone.** The display
  (`include/umbra/render/display.h`, the interface tev implements for a
  local render too) shows the coordinator's own film of one product frame
  at a time, the oldest of the frame not yet whole: `Begin` as its turn
  comes, an `Update` after each film of it folds, `End` once it holds every
  pass. The film it folds into swaps at every fold, so between two folds
  the current film is copied into the display's own buffers
  (`src/coordinator/film_display.h`); it asks no render node for anything.
  A denoised var shows nothing there: the frame is denoised once it is
  whole, after its products have left the display. Each product frame's
  "Rendering <file>" line counts the passes folded plus, per render node,
  the passes its heartbeats say its devices finished that no folded film
  holds yet (`include/umbra/coordinator/product_progress.h`): a render
  node's feeds count each batch its devices render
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
  commit, passes and render time per product frame, each device's time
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
  frame's line of `stats.jsonl`, `render_nodes` holding every render
  node's raw figures, device by device; a lost render node's entry holds
  the coordinator's measures alone, with `lost: true`. The objects of the
  frame statistics in that line are `include/umbra/render/report_json.h`'s,
  which the local report writes too. Once the run ends, after the last
  frame's summary, the coordinator logs the cluster map at info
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

```text
umbra render scene.usda                                     apps/umbra
  read the render settings, the products' names and the     delegate
    time codes from the stage's layers, without payloads
  check the frames' file names and the run directory        resume
    <root>/<scene>/<settings>: with --resume, that it
    holds a checkpoint
  with --cluster: listen, probe for the cluster's name and  discovery
    announce it (see Finding the coordinator)
  open the stage                          [load]            ext::usd
  create the run directory, or empty it for --overwrite     resume
  open the --stats report in it, appending with --resume    apps/umbra
  handle the stop signals; digest the stage's layers and    apps/umbra
    start the checkpoints' thread
  with --resume: read the checkpoint, refuse it unless the  resume
    run's identity is the same, hand its frames in
    progress to the session (see Resuming a run)
  for each frame, from the checkpoint's with --resume,
    until the run is asked to stop, once the frame two
    before it is written, while the frame before renders:
    sync the prims that changed into host [sync]            delegate
      copies (subdivision surfaces are diced here)
    build the change set                  [commit]          delegate
    each device, once it finds no pass left in the frame    device::cpu, device::gpu
      before, commits the change set on its own thread:
      it updates its render data in its own memory
    each device renders the render products in order,       device::cpu, device::gpu
      moving to the next as it finds no pass left:
      it takes sample passes from the     [render]
        product's counter and renders them into its film
    on the host, each product in order, once every device   delegate
      has returned from it, while they render the next:
      the display thread merges copies of the films and     delegate
        shows the whole image (tev)                         apps/umbra
      the films are merged into the       [merge, no line]  delegate
        render buffers
      the denoised color is denoised from [denoise]         delegate
        the whole image
    each product is written as an         [write]           apps/umbra
      OpenEXR file in the run directory
    the frame's summary line, and its hints' rules          delegate
    the frame's line of the --stats report                  apps/umbra
  completed or cancelled: delete the checkpoint;            resume
    suspended: write it            [checkpoint]
  the render's summary line, for more than one frame,       delegate
    then each hint the frames fired, once
  with --cluster: withdraw the announcement                 discovery
```

The first frame builds the chain of Hydra scene indices from the stage to
the render index; every later frame only applies the edits made to the
stage since the last, which usdImaging queued, and moves that chain to its
time, so only what was edited or varies over time syncs again. A prim that
depends on others is dirtied with them through Hydra's dependency
forwarding: the render settings, flattened with their products and vars,
sync again when a product's or var's attribute changes or varies.

The render settings are also read without Hydra, through the UsdRender
schema, by `ext::usd` (`include/umbra/ext/usd/render_settings.h`): the
RenderSettings prim a render uses, its products with the framing they
inherit, their vars and the stage's time codes, at a given time code, as
umbra's plain types. The session resolves the settings' path and the
stage's time codes through it; a test holds what it reads equal to what the
delegate commits at each frame, so that code with no render index, such as
a coordinator, reads the settings a render node renders.

Each bracketed step is a phase, timed once where it runs, from its start to
its end, by the `ProgressPhase` of core that writes its line on stderr
([0023](adr/0023-phases-are-timed-and-reported.md)); the merge's writes
none. The sync's phase ends in the committer, as the commit's begins, so
each has its own time. The commit's phase ends on the thread of the last
device to commit; since each device commits as it leaves the frame before,
its time is the change set's build and then the slowest device's commit,
not the render of the frame before that falls between. As a phase ends, its time and sizes go into the
frame statistics (`include/umbra/render/frame_statistics.h`), which the
session owns: the session fills the load, the sync and the commit, the
render pass each product's render, merge and denoise, and `apps/umbra` each
product's write, each product's after the devices have returned from it,
never from their render. The load and each write also keep the time they were blocked on
IO and the IO umbra caused, from an `IoMeter` of core
(`include/umbra/core/io_wait.h`) read as the phase starts and as it ends,
on the thread that times it; no library's IO is wrapped. The sync's figures
come from its prims: each prim's sync is timed by two reads of the clock and summed per type of prim across Hydra's
threads, as work, by the counter the prims share
(`src/delegate/sync_counter.h`), which also sums the dicings, with the CPU
time the process used while they ran; as the commit starts, the session
counts the triangles and the bytes the host copies hold, by kind. Each
device's passes come from its host film, and its time from two reads of the
clock around its render on the thread that drives it; when
the device component is traced, in a debug build, each device also records
every batch it renders into a `BatchLog` of its own, sized before the
render starts and allocated by the device as its batch loop starts, in its
own memory, which the render pass lists once the devices have returned. The
GPU's batch loop runs in the loader, on the host, so no record crosses the
module's boundary. Once the products are written, the session reads the
host's peak RSS and logs the frame's summary from those figures, and after
the last frame, for more than one, the render's: its whole time, the
load's, and each other phase's mean per frame. With `--stats`, `apps/umbra`
then writes the frame's line of the JSON Lines report
(`apps/umbra/stats_report.h`) from the same figures, the load's and the
run's identity included, serialized by `ext::json` and written to
`stats.jsonl` in the run directory in one `write(2)`; the file is opened
once the stage has loaded, as the run directory is prepared, before the
first frame.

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
on a device's thread. For a distributed render, the coordinator reads the
network rules per render node's connection: the TCP segments sent to it and
sent again, from its connection's `TCP_INFO` (`Connection::link`), and the
largest each end's kernel lets the connection's buffers grow, against the
time the render node's devices waited while its films went out (see
**Figures** in *A coordinator and its render nodes*). `EndFrame`
evaluates the rules, after the frame's summary, with the file system of the
scene's file and of each product's, from `statfs`; the frame's line of the
report carries what fired, under `hints`, and `EndRender` logs each finding
once, at info, after the render's summary. umbra never changes the system
and runs none of the commands a hint suggests.

### Suspending, cancelling and checkpoints

```text
 signal handler ── SIGTERM, SIGTSTP: suspend ─┐   RunControl, one atomic:
                └─ SIGINT: cancel ────────────┴─► the first request wins
                                                       │
 session: before each frame ◄──────────────────────────┤
 frames' render: a thread polls it every 20 ms ◄───────┘
                └─► halts both frames: stops every product's pass counter,
                    no new batch, no product or frame started; ends the
                    workers' waits for a worker and for a send
 devices ── finish the batch each renders, hand off their films ─► return

 checkpoints' thread, every interval:
   raise the copy request ─► each device copies its film and the ranges
   of passes it holds after its next batch ─► merge the copies, with their
   ranges ─► write `checkpoint.tmp`, flush, rename over `checkpoint`
```

A run is running until it completes, is suspended or is cancelled
([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)), or fails. The
signal handlers, installed once the run directory exists, only store the
request in a `RunControl` (`include/umbra/render/checkpoint.h`, named in
`include/umbra/delegate/checkpoint.h` too), an atomic the session reads; a
second signal calls `_exit`. The session
checks it before each frame; while the products render, a thread of the
frames' render polls it and stops the pass counter of every product of
both frames in progress, which hands out nothing more, so each device
returns after the batch it renders and hands off its film as at the end of
a product, and starts no product, nor frame, it has not started. A product
stopped is neither denoised nor written, and its frame ends stopped, and
the frame after it with it: the app writes nothing of them. A frame every
product of which had rendered whole is still written. Suspended, the app writes the checkpoint once
more, from the films the devices handed off, and exits with 75; cancelled,
it deletes the checkpoint and exits with 130.

A checkpoint holds the frames in progress, at most two, each from its own
`FrameProgress` (`src/delegate/frame_progress.h`), which the frames in
progress hold (`src/delegate/frames_in_progress.h`) from the frame's commit
until it is written; of each, the products rendered, from their
render buffers; those rendering, from their devices' films, a device that
has not begun a product holding none of it; and those not started, empty.
The parts of the oldest frame are named after the product and the var; those
of the frame after it carry the prefix `next/` and the header attribute
`umbra:frameInProgress`. Every film carries the ranges of passes its means
average (`PassRanges`, `include/umbra/device/pass_ranges.h`), written with them
under the film's lock, so a merge of copies taken while the devices render
knows exactly which passes it holds. A device copies its film when a
`CopyRequest` (`include/umbra/device/host_film.h`) has been raised since its
last copy, between two batches, the check one atomic read, so the devices
never wait for the checkpoint and the hot path allocates nothing for it
([0003](adr/0003-no-allocations-on-the-hot-path.md)). The display asks
through the same request, every 250 ms; a request says who raised it, a
copy answers every request raised before it, the display's and a
checkpoint's alike, and a device that nothing asks copies its film once,
after its last batch. The checkpoints'
thread (`apps/umbra/checkpoint_thread.h`) raises the request, waits until every
device has copied or returned, woken by a bell each rings as it does
(`include/umbra/core/bell.h`), merges, and has `resume`
(`include/umbra/resume/checkpoint_file.h`) write the parts through
`ext::oiio`, with the run's identity in every header: umbra's version and
commit, the scene and settings, the SHA-1 of every layer, and the size and
modification time of every texture. Each write is a phase with no line,
whose time and bytes go into the frame statistics, and is warned about
past 5% of its interval.

On a cluster, the coordinator's devices include `Workers`, which answers a
checkpoint's request as any device does, and a display's not at all, since
each answer crosses the network. It asks each worker that renders the
product for its film so far (`kFilmRequest`, on the control connection);
the worker raises a copy request of its own, its devices copy their films
after the batch each renders, and it sends their merge with the ranges of
passes it holds (`kFilmCopy`, on the data connection), while its devices
render on; a device that has not copied within a second, waiting for a
block in the product's tail or rendering a long batch, answers with its
last copy. Once every worker asked has answered, sent its film or is lost,
`Workers` merges the films it has taken in and the copies of the others
into its own film, with their ranges, so a periodic checkpoint holds the
passes the workers have rendered, as it holds those of the coordinator's
own devices; a worker whose data connection carries nothing for 5 s after
the request is lost, and the copy is written without it. A copy is no film
of the product: it holds back none of the worker's passes, and the
product's end merges the films alone. A worker lost once its copy is in
`Workers`' film gives its passes back to the others: the film is emptied
first, so that no pass reaches a checkpoint twice. Stopping the counter stops
`Workers`' feed, so each worker finishes the blocks it holds and sends its
film, as when a product ends, and `Workers` merges it with the ranges of
the blocks the worker rendered, which the checkpoint of a suspend holds.
As the render returns, `Workers` tells them the run is over, and they look
for the next coordinator.

The coordinator of a distributed render
(`include/umbra/coordinator/coordinator.h`,
[0035](adr/0035-only-the-render-node-renders.md)) holds the checkpoint's
films itself, and asks no render node for one:

```text
 coordinator's thread, each round (between two folds):
   RunControl: cancel ─► kEnd, close ─► delete `checkpoint`
               suspend ─► no block from now on; kStop to every render
                 node, and to each that joins ─► each sends its films,
                 which fold, and leaves (kLeave), or is lost ─► none left:
                 the frame before written ─► write `checkpoint`
   last render node gone, no cluster ─► the frame before written
     ─► write `checkpoint` ─► the run fails, resumable
   interval past, the frame before written whole ─► copy each product's
     current film and its folded ranges ─► checkpoints' thread
     (src/coordinator/checkpoints.h) writes `checkpoint` while the
     coordinator answers its render nodes
```

A checkpoint is each product's current film (`FilmFold`, the passes folded
into it with their ranges), copied between two folds on the coordinator's
thread, which alone folds; the render nodes hear nothing of it. Frames
render one after another ([0036](adr/0036-frames-render-one-after-another.md)),
and a checkpoint holds one frame, the current one: a periodic one due while
the frame before is written waits for the write to end, and the
checkpoints of a suspend and of a run without render nodes are written once
it has. A product whose films the write still held holds no pass then, or
its resumed checkpoint's. The run's identity is the coordinator's: the
digests of the layers it computed as it opened the stage, and no texture,
since it reads none. `RunRequest::checkpoints` says where and how often,
and `RunRequest::control` is the `RunControl`
(`include/umbra/render/checkpoint.h`, the render module's, shared with the
session); `RunFigures::stopped` says how the run ended, which the app maps
to 75 or 130 as for a local run, and `RunFigures::checkpoints` holds the
writes' figures. From the moment a suspend is asked, no block goes out,
not even one the fold that ends a product would answer: render nodes stop
on what they hold.

### Resuming a run

```text
 resume (resume.h): read `checkpoint` ─► compare its identity with the
   run's now: version, commit, scene, settings, every layer's SHA-1, every
   texture's size and mtime ─► first difference: usage error naming it
   ─► find its oldest frame among the plan's: the frames before it are
   skipped, and its next frame, if any, must be the plan's next
 session (Session::Resume): holds each checkpoint frame until it syncs it
 render pass, each product of those frames:
   checkpoint's film ─► one more HostFilm, its watch done, its ranges held
   PassCounter(spp, held) ─► hands out only the passes not held
   devices' films + checkpoint's film ─► MergeFilms: count-weighted mean
```

`umbra render --resume` continues the run whose checkpoint is in the run
directory ([0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md),
[0030](adr/0030-a-run-writes-into-its-own-directory.md)). `resume`
(`include/umbra/resume/resume.h`) reads the checkpoint back through
`ext::oiio`'s multipart reader, and refuses it, with no override, at the first part of the run's identity that
differs from the run's now, since the films' samples are of the scene as
it was. A refusal is a usage error; the run directory is left as it was.
The plan's frames before the checkpoint's are skipped; `--stats` appends
to the report.

The session hands each of the checkpoint's frames to the frame it syncs at
the same time (`Session::Resume`), and its render pass seeds each product
from the product's checkpoint: the means go into one more `HostFilm`, after the
devices', with the ranges of passes they average, and its `DeviceWatch`
starts done, so the display, the checkpoints and the final merge take it
as any device's film. The product's `PassCounter` is built from those
ranges (`include/umbra/device/pass_counter.h`): when the passes missing are one
range up to the samples per pixel, as after a suspend, it starts there and
takes batches with one `fetch_add`, as any counter; when they have gaps,
as a crash's periodic checkpoint leaves them, a compare-and-swap loop cuts
each batch at the end of the gap it falls in, so no batch spans a held
pass. Every pass thus reaches the merge exactly once, and the count-weighted
mean is the image of a run that never stopped, up to the rounding of the
merge. On a cluster, `Workers` takes its blocks from the same counter, so
a resumed coordinator hands its workers only the missing passes.

The coordinator of a distributed render resumes on its own side
(`RunCheckpoints::start`): it reads the checkpoint, compares its identity
with its own, as above, and starts at the checkpoint's frame, which the
`kRun` of every render node names as the current frame.

```text
 coordinator: read `checkpoint` ─► CheckSameRun, FirstFrameToRender
   ─► refusal: kInvalidArgument, "the checkpoint cannot be resumed: ..."
 each product frame of the checkpoint's frame:
   check its file, samples, data window and vars ─► PassLedger(spp, held)
   its films start ─► FilmFold::Resume: the checkpoint's means and ranges
   are the current film ─► the render nodes' films fold into it
```

Each product frame's ledger (`include/umbra/coordinator/pass_ledger.h`)
starts with the checkpoint's passes folded, so that its counter hands out
only the others, and its fold
(`include/umbra/coordinator/film_fold.h`) starts from the checkpoint's
film, as if one film of those passes had folded; a product the checkpoint
holds whole ends at once, and its progress starts from them. The render
nodes that render the rest, their number and the cluster need not be the
first run's.

### A commit

```text
 delegate                          device (each, on its own host thread,
 ────────                          as it finds no pass left in the frame
                                   before)
                                   ─────────────────────────────────────
 build the change set
   from host copies and ledger
 update the ledger
 the frame in progress takes the
   change set, and is handed to ─► apply the ids: drop removed, check
   the devices' frames               updated, add new
                                   copy what changed into its own memory
                                   keep, refit or rebuild each
                                     acceleration structure
                                   rebuild the top level
                                   count its figures; the last device
                                     ends the commit's phase and has the
                                     frame release the host copies
 before the next sync, a frame ◄── done (or the render halted)
   no device will commit
   releases them
```

Every device commits on a host thread of its own, as it moves to the
frame: once it finds no pass left in the frame before, while other devices
may still render that frame from their own render data. The change set is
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
rebuilt, its top level's instances, and the time of each part. A CPU device
counts what Embree allocates for it through Embree's memory monitor, which
charges each allocation to the device whose arena makes it, and to none
once that device has gone, though a oneTBB worker of its arena lingers; a
GPU device
counts the CUDA memory umbra allocates on its GPU, and hands its figures
back across the module's ABI as plain data. As each device commits, the
frame in progress keeps its figures, and the last device to commit reads
them into the frame statistics, on its own thread: the commit's info line ends with
the bytes held, summed over the devices, and each device's figures go to
the debug log, one line per device.

### Sample passes from one counter

```text
 render pass: pass counter = 0, up to the product's samples per pixel

 cpu0 ── take batch (a few passes) ─► render into its film ─► take batch ─► …
 cpu1 ── take batch (a few passes) ─► render into its film ─► …
 gpu0 ── take batch (one launch) ─► render into its film ─► …
              │ with a display: after the batch rendering when the display
              │ asks, copy each film to the host
              ▼
 display thread: every 250 ms, ask for copies, merge those it holds, send the
                 whole image to tev

 counter exhausted ─► each device hands its film and count of passes to the
                      host ─► render pass merges them, weighted by count,
                      in device order, into the render buffers
```

A sample pass is one sample of every pixel; pass s draws sample s of each
pixel's sequence, so a pass computes the same on any device. Each device
takes batches of passes from the same atomic counter until the product's
samples per pixel are taken, the last batch cut there, so a faster device
simply takes more. Each film holds the running mean of its device's samples;
the merge weighs each by its count of passes, which makes the mean of every
sample. On one device the image is the same bit for bit from run to run.

The products of a frame overlap on the devices
([0027](adr/0027-devices-run-one-frame-ahead.md)):

```text
 cpu0 ── product 0 ─────────┐── product 1 ──────────────────┐── product 2 ── …
 gpu0 ── product 0 ───────────────┐── product 1 ─────────────────┐── …
                                  └─► host: merge and denoise product 0,
                                      while the devices render product 1
```

Each product has its own counter, and each device its own film of it, so
a device that finds no pass left in a product moves to the next at once,
while the devices that hold the product's last batches finish them, rather
than every device waiting out the product's tail
(`src/delegate/frame_render.h`). Each device's host thread renders the
products in order; the render task's thread finishes them in order: once
every device has returned from a product, it merges and denoises it while
the devices render the later ones. A product's render phase starts on the
first device that reaches it, and its line shows once the products before
it are finished, so one line is drawn at a time; its time runs from that
start to the last device's return. A checkpoint copies the films of every
product rendering. A run asked to stop, or a device that fails, halts the
frames: every product's counter stops, no device starts a product it has
not started, and `Workers` stops waiting for its workers' joins and
sends. `Workers` is one device that renders several products at
once: each worker moves to the next product on its own (see A distributed
render).

Frames overlap the same way, at most two at a time
([0027](adr/0027-devices-run-one-frame-ahead.md)):

```text
 host ── sync N+1 ─┐                        ┌─ write N ─ sync N+2 ─┐
 cpu0 ── N: product 0 ── product 1 ─┐ commit N+1 ── N+1: product 0 ── …
 gpu0 ── N: product 0 ── product 1 ──────────┐ commit N+1 ── N+1: …
```

The host syncs frame N+1 once frame N-1 is written, while the devices
render N, and hands it to the frames' render (`FramePipeline`,
`src/delegate/frame_render.h`), whose device threads persist across the
frames. A device that finds no pass left in N's last product commits N+1
on its own thread and renders its products, while the devices that hold
N's last batches finish them; frame N+2 is synced only once N is written.
Each frame in progress owns its own passes, films and render buffers,
created for it and destroyed once it is written
(`src/delegate/frames_in_progress.h`), and the host finishes the frames in
order. Since a pass
computes the same on any device, which frame a device is on changes when a
pass renders, not what it computes, and the frames are the images of
frames rendered one at a time, up to the rounding of the merge. A
device's failure, and its first error, halt both frames; the error names
the device. Each worker of `Workers` moves to N+1 on its own, once it finds
no pass left in N.

### A distributed render

```text
 coordinator: umbra render --cluster=studio      worker: umbra worker --cluster=studio
 ──────────────────────────────────────────      ────────────────────────────────────
 accept the worker's control and data ◄───────── finds the coordinator, connects
   connections: session id 1, 2, ...      join   its host and its devices' names
 for each frame N, as soon as its change set is built:
   Workers sends the change set,  ─────────────► kept until its devices move to
     with N (data)                               frame N's first product
 for each render product, once a worker has room for it:
   own devices take batches        ─product,N──► its devices commit what it kept up
     from the counter; Workers     ◄─committed── to frame N, then start, taking
     answers each block request    ◄─request──── batches from the worker's blocks;
       from the same counter       ──block─────► it asks for the next before they
                                                 run out
   no pass at hand for the worker,
     and one at hand in a later    ──empty─────► its devices finish; it merges
     product: an empty block         block       their films, sends one (data)
                                   ◄──film──────
                                   ─product,N+1► the next product, of frame N
                                                 or N+1, while others finish N
   Workers merges the workers' films in session order, the render pass merges
     them after its own devices', denoises and writes
 a periodic checkpoint while a product renders:
   Workers asks each worker on it  ─film────────► its devices copy their films
                                     request     after the batch each renders
   merges their copies, with their ◄─film copy── their merge, with the ranges
     ranges, into its film                       of passes it holds (data)
 a worker that joins while the run renders ◄─join── its host and its devices' names
   snapshot of the oldest frame in ─────────────► its devices commit it at once
     progress (data), then the      ◄─committed──
     change sets of later frames (data)           kept until they move to them
   once it has committed the snapshot ─product─► it renders a product of that
                                                 frame or a later one with a pass
                                                 at hand
 the run ends ─────────────────────── end ─────► destroys its devices, freeing
                                                 their render data; searches again
 both ends: a heartbeat every second on the control connection; either
 holds the other failed after 5 s of silence, or a connection that closes
 before the run ends; the coordinator also holds a worker failed once no
 byte of a send to it has left for 5 s

 SIGINT or SIGTERM on the worker, at any time:
                                                 asks for no block; its devices
                                                 finish the batch each holds
   Workers merges it as any film     ◄──film──── the passes it rendered (data)
   returns the rest of its blocks    ◄──leave─── the rest of its blocks
     as returned ranges              ─── end ──► closes, exits
```

`Workers` (`include/umbra/remote/workers.h`) is one device of the
coordinator's render, after its own, so the render delegate drives a
distributed render as any other. Every pass of a product goes to one device
of one machine: the coordinator's devices take batches from the product's
counter, and `Workers` cuts each worker's blocks from the same counter
([0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md)). A
worker's devices take their batches from a `BlockFeed` over its blocks
(`include/umbra/remote/blocks.h`), which asks for the next block once the
passes it holds fall below the last block asked for, each sized for about
half a second of the worker's measured rate. Its devices merge their films
on the worker, in their order, so one film and one count cross the network
per worker and product. The coordinator merges the workers' films in the
order of their session ids whatever order they arrive in, and the render
pass merges that after its own devices', so the coordinator's devices are
session 0. The merge is that of the devices' films, weighted by passes:
the image is the same as on one machine up to float32 rounding, and, as on
one machine with several devices, which passes each worker renders, and so
the rounding, varies from run to run.

Each worker moves through the products, and the frames, on its own
([0027](adr/0027-devices-run-one-frame-ahead.md)). The frames are numbered
by the commits, and `Workers` sends frame N+1's change set as soon as the
render delegate builds it: the frame pipeline commits each frame on
`Workers` from a thread of its own as soon as the frame is added, while the
products of frame N may still wait for room. A worker keeps it, in storage
of its own, and its devices commit it only as they move to the first
product of frame N+1, which carries its frame's number, given to
`AwaitRoomFor`: until then they render frame N from N's render data. A
worker sent no product yet, while no product of an earlier frame is in
progress or still to come, commits a change set at once instead. So a worker holds at most two
frames, the render data of the one it renders and the change set of the
next, and the render delegate commits N+2 only once N is finished. A
worker whose request finds no pass at hand of its product, while a later
product it may move to has one, gets an empty block: it sends its film and
moves to that product while the others finish theirs, so that the tail of
a product, the last blocks a few workers still render, keeps no other
worker idle. A worker goes back to a product it left only for passes
returned to it, as below. `Workers` is a device that renders several
products at once (`device::RemoteWorkers`): the render delegate's frame pipeline
calls `Render` for each product on a thread of its own, once `AwaitRoomFor`
finds a worker with nothing left to render, and each `Render` waits for
the films of its own product while the workers that left it render the
next. The passes a worker returns as it leaves, or fails, need a device
that holds their frame. With devices of its own, the coordinator's devices
come back for them: before each product it starts, and, while it waits
for the next frame, whenever `Workers` rings the bell of passes returned
(`RemoteWorkers::return_bell`), a device of the frame pipeline looks at the
products it has left, of its frame and of the one before, and renders the passes
returned to one into a film of its own, which it combines with its first
film of the product. When it holds a later frame and no other device of
the coordinator's still holds the product's, `RemoteWorkers::RebuildTo`
first commits to it, on its own thread, the snapshot of the product's
frame with every id it holds removed, and `MoveForward` commits the change
sets kept after it again once it is done; `Workers` keeps the copy of the
stage at that frame meanwhile. `Render` waits for the films of its
product until no worker may come back and no returned range is left for
the coordinator's devices. With `--devices=none`, a worker that finds nothing left
of its product goes back to an earlier product with passes returned that
no other worker is on or may move to, of a frame its devices hold or of
the oldest frame in progress, whose snapshot `Workers` keeps until that
frame is merged ([0027](adr/0027-devices-run-one-frame-ahead.md)). When
its devices hold a later frame, `Workers` first rebuilds its render data
to that frame, from a thread of its own: the snapshot, with every id the
worker's devices hold removed, committed at once, then the change sets
kept after it, which its devices commit again as they move forward. The worker renders the returned passes as a stint,
a product of a number of its own that shares the earlier product's
counter and returned passes, and `Render` combines its films of the
product into one, weighted by their passes, before the merge.

A worker leaves a run cleanly on SIGINT or SIGTERM
([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)): its feed
hands out no more batches, so its devices finish those they hold and the
passes it rendered are the first passes of its blocks; it sends their
merged film, then its leave, with the passes taken and the rest of its
blocks, and closes once the coordinator answers, however long that takes.
`Workers` answers once it has read the film, so that the close, which
resets the connection when bytes sent to the worker are unread, drops
nothing it still needs. `Workers` records the blocks it hands each worker
in the order it sends them, and returns the passes of that record after
those the worker took, blocks on their way included, as returned ranges.
They live in `ReturnedPasses` (`include/umbra/remote/returned_passes.h`),
beside the product's counter, with the passes held, under a lock of its
own: those of the blocks handed out that are neither returned nor in a
film taken in. A worker reporting passes taken counts them into the
progress; only its film, once taken in, stops holding them. `Workers` makes it as it opens the product, and
the counter keeps it, so that it lasts until every device has left the
product and is gone with it. A block takes a returned range
before new passes. The counter itself stays the lock-free atomic of
[0021](adr/0021-frames-render-in-sample-passes-from-one-counter.md):
`Workers` has it continue into `ReturnedPasses` once it is exhausted, so a
device of the coordinator takes a returned range once the counter has no
new pass, and leaves the product when there is none, coming back for the
ranges returned after, as above, while a local render,
or a worker's devices, end the product on the first empty batch, taking no
lock. A request no pass is at hand for is kept until a range is returned
or every pass held is reported taken, and a feed that holds nothing while
its request waits asks again with the passes it took, so the coordinator
knows when no pass can come back but through a worker's failure, and
answers with an empty block: every pass reaches the merge exactly once. A second signal ends the worker at once, as the
signal's default action, as a failure.

A change set is written once per commit, from the host copies, into bytes
that every worker's queue and the copy of the stage below share; it
crosses the data connection once per worker, and is read into storage
of the worker's own, which its devices commit from as the coordinator's do
from the host copies. It crosses member by member, each struct in the
order of the member list it declares beside its definition
(`include/umbra/device/members.h`), which the wire's encoder and decoder
walk and the change set check's digest too, so a member added to a prim
reaches each of them or fails to compile. Each commit and each product,
`Workers` keeps every worker's figures for the frame statistics
(`include/umbra/device/worker_figures.h`): the bytes and time its two
connections carried, the difference of their counters from the phase's
start to its end, apart from the worker's own work, which it measures on
its machine and sends with its film. A commit waits for no answer, so its
figures are those of the send; the worker's commit, done as its devices
move to the frame, counts in the work of the product it moved to. A film
also carries each of the worker's devices' time rendering the product's
batches, which its devices record as they render, since a device of a
worker that finds no block left waits, rendering nothing, until its feed ends.
The session reads them from every device once the phase has returned, as
it reads a device's commit figures, so that a render without workers has
none. A worker belongs to the run once its join, which it
sends first, has arrived, each read on a thread of the worker's own. The
workers that render a run are those joined, and still connected, at its
first commit, which waits for the joins on their way; a coordinator with
`--devices=none` waits there for one, saying so. A halt of the frames, as
the run is asked to stop, ends these waits, and a commit's wait for its
change set to go out, which no counter's stop ends
(`RemoteWorkers::Halt`): the run then stops with the exit status of the
request. One that left renders nothing more of the run.

A worker that joins later catches up from a snapshot
([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)): the change set
of the whole stage as of the oldest frame in progress, every prim added,
which its devices commit at once, followed on the same data connection by
the change sets of the later frames, kept until its devices move to them,
and that of every later commit, in order. The render delegate keeps no prim
beyond its commit, so `Workers`, as every device does, keeps its own copy of
the stage, in host memory (`src/remote/stage_copy.h`), and takes the
snapshot from it: beside the host copies of a commit, a cluster coordinator
holds the stage once more, and a change set twice only while its bytes are
read into prims or still go out after. It applies a commit's change set to
the copy once no product of an earlier frame is in progress, keeping its
bytes as sent until then, so that a worker joining while frames overlap may
render the older one, and the passes returned to it. The copy holds the
first change set, which adds every prim, as its bytes, the snapshot of its
frame as it was sent; once a later change set applies, or a rebuild needs
them, it reads them into prims of its own, each in storage of its own, read
apart from the bytes so that each array is copied once, and the bytes are
freed once no queue holds them. Each worker has a queue of what goes out on
its data connection, which a thread of the worker's own sends, so that a
worker that reads slowly, or not at all, holds up only itself. A lock, the
stage lock, orders the queues against the copy of the stage: a snapshot, a
rebuild and a commit's change set are written and queued under it, so one
that joins during a commit gets its snapshot before or after that commit's
change set, never both or neither, and the change sets after it in order. A
snapshot of the first change set is its bytes, shared; one taken from the
prims is written into bytes of its own under the lock, one more copy of the
stage for as long as it goes out, so that the copy of the stage may move on
meanwhile. A commit waits, outside the lock, for its change set to go out to
the workers that render, whose sends are the commit's figures, but not for a
worker catching up, nor for one lost meanwhile, as one whose send makes no
progress for 5 s is; a lost worker's queue is dropped. Once the worker has
answered the snapshot, and every change set of a commit since, it renders a
product of the snapshot's frame or a later one with a pass at hand, returned
ranges included.

`Workers::Render` therefore ends a product with one wait, on a condition
variable, until the passes are spent: nothing left to hand out, by the
counter or as a returned range, and no pass held, every film of the
product in. It is woken when a film arrives, a block is handed out or
counted, a worker
catches up, leaves, fails or closes, and when one of the coordinator's
devices, the counter exhausted, has taken from `ReturnedPasses` or found
nothing there. It stops waiting sooner only once no worker can take part in
the product any more: none renders it, none on an earlier product may move
to it, and none catches up. A worker that
renders and reports a failed commit or render fails the render with an
error naming it; one that fails while it catches up renders nothing of the
run, with a warning.

Each end knows the other is there by its heartbeats
(`include/umbra/remote/liveness.h`), with TCP keepalive as a backstop
under both connections. `Workers` holds a worker failed, lost, when its
reader has heard nothing from it for 5 s, counted from its join, when
something is to go out on its data connection and no byte of it has for
5 s, as of a worker whose heartbeat runs while nothing reads that
connection, or when either of its connections fails or closes before it
leaves, a send to it included. Progress counts, not completion: a
connection counts its bytes sent as each leaves, and a slow send that
keeps moving fails no one. The lost worker renders nothing more of the run,
and `Workers` closes its connections, so that nothing more of it is read,
its film included; a leave its reader read before the loss changes
nothing. Of its blocks of each product open, the passes of a film already
taken in stay merged, and every other pass is still held, so it goes back
as a leave's do, into the returned ranges, whenever in the product the
worker is lost: the passes it had reported taken are taken off the
progress, which counts them again as they render again. The render goes on without
the worker, which, should it come back, joins as a new one. A worker that
hears nothing from its coordinator for 5 s, or whose connections close
before the run ends, drops its product, destroys its devices and searches
again. Both silences are timed by a clock the caller gives, the steady
clock but in the tests, which step their own.

When the coordinator's render returns, `Workers` tells every worker the
run is over and closes the connections; the worker destroys its devices,
which frees their render data, and searches for the next coordinator.

### Encoding a movie

```text
umbra encode scene.usda                                     apps/umbra
  read the render settings and the products' names from     delegate
    the stage's layers, without payloads
  the run directory <root>/<scene>/<settings>: missing,     resume
    or holding a checkpoint: usage error
  for each product with a frame token: its frames, the      apps/umbra
    files its productName gives for some frame, its layer
    (its denoised var, else its color var), and its
    movie <product>.mp4 beside them, refused if it exists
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
([0023](adr/0023-phases-are-timed-and-reported.md)).

### Finding the coordinator

```text
 coordinator: umbra render --cluster=studio          worker: umbra worker --cluster=studio
 ───────────────────────────────────────────          ────────────────────────────────────
 open the mDNS sockets, listen on a TCP port          open the mDNS sockets
 probe for studio._umbra._tcp.local ×3, 250 ms        query _umbra._tcp.local after
   an answer: fatal, naming its machine                 20-120 ms, then 1, 2, 4 s ... 1 h
 announce ×2, 1 s apart (SRV port, A, TXT) ─────────► found: SRV host and port, TXT proto,
 answer queries from a thread of its own                the source address to connect to
 while the frames render                              another proto: warn once, ignore
                                                      refresh at 80-95% of the SRV's TTL
 the run ends: goodbye, TTL 0 ──────────────────────► withdrawn; search for the next
```

Both halves live in `discovery`, each a state machine that takes the time
and the messages heard as arguments and says what to send and when, run
over the sockets of `ext::mdns` by a driver
([0024](adr/0024-workers-find-their-coordinator-by-mdns.md)). The
coordinator probes on the main thread, before its devices are created, so
a taken name stops it early; then the announcer's thread announces and
answers until the render returns, and the goodbye leaves as it is
destroyed, whether the render succeeded or not. Probing follows RFC 6762:
two coordinators that probe at once break the tie by comparing their
records, and the loser, probing again, draws the winner's answer.

The worker's search, the finder, runs on its main thread until SIGINT or
SIGTERM. It hands back a coordinator once one of its protocol is known and
its wait has passed: after a failed try it waits 1 s, then 2 s, 4 s and so
on up to 30 s, while it listens on, and a new coordinator is tried at once.
A coordinator it joined is not offered again until it leaves it or the
coordinator withdraws or expires. The records do not say which build of
umbra a coordinator is; the handshake does, and a coordinator of another
build refuses the worker there, each end naming both builds
([0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)). The worker warns
once and does not offer that coordinator again until it withdraws or
expires or another takes its place.

## 7. Deployment view

```text
 ghcr.io/sergioffpc/umbra:X.Y.Z  (tags X.Y.Z, X.Y, X, latest)
 manifest list: signed, build provenance
 ┌──────────────────────────────────┬──────────────────────────────────┐
 │ linux/amd64 image                │ linux/arm64 image                │
 │ x86-64-v3                        │ -mcpu=apple-m2                   │
 │ libumbra-gpu.so                  │ no GPU module                    │
 │ signed, provenance, SBOM         │ signed, provenance, SBOM         │
 └────────────────┬─────────────────┴────────────────┬─────────────────┘
                  │                                  │
                  ▼ pulled on Linux x86-64 hosts     ▼ pulled by Podman on Macs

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

 host: Mac with Apple M2 or later ──────────────────────────────────────┐
 │  Podman machine: Linux arm64 virtual machine                         │
 │  ┌────────────────────────────────────────────────────────────────┐  │
 │  │ container of the linux/arm64 image  (chiseled Ubuntu)          │  │
 │  │ /opt/umbra/bin/umbra, /opt/umbra/lib/ without libumbra-gpu.so  │  │
 │  └───────────────┬────────────────────────────────────────────────┘  │
 │                  │ -v "$PWD:/work"                                   │
 │                  ▼                                                   │
 │   scenes and outputs on the Mac       cpu0: the VM's cores           │
 └──────────────────────────────────────────────────────────────────────┘
```

- **The release image** holds umbra, the libraries it loads and their
  license texts, with no shell and no package manager. FFmpeg's libraries
  come with their corresponding source, which their LGPL asks for, and
  umbra with its bash completion, for an image built on it that has a
  shell. Its
  Ubuntu libraries are cut with Chisel slices
  ([0005](adr/0005-releases-are-a-chiseled-image.md)). It is a manifest
  list of two platform images, `linux/amd64` and `linux/arm64`, each built
  natively by the release workflow on a runner of its architecture, from
  which `docker run` and `podman run` pull the one of their machine
  ([0029](adr/0029-linux-arm64-is-a-native-target.md)). Each platform image
  is signed with cosign and carries its SLSA provenance and SPDX SBOM; the
  manifest list, which the tags name, is signed and carries its SLSA
  provenance. The arm64 image has no GPU module, and so no CUDA runtime.
- **The GitHub Release** of each `vX.Y.Z` tag carries no binary: its notes
  are the version's section of `CHANGELOG.md`, and its assets the Sigstore
  bundles of the manifest list's build provenance
  (`umbra-X.Y.Z.intoto.jsonl`) and cosign signature
  (`umbra-X.Y.Z.sigstore.json`) and, for each platform image, those of its
  build provenance (`umbra-X.Y.Z-<arch>.intoto.jsonl`) and signature
  (`umbra-X.Y.Z-<arch>.sigstore.json`), and its SBOM
  (`umbra-X.Y.Z-<arch>.spdx.json`).
- **Targets**: umbra and its toolchain and dependency layers build natively
  for two targets, each with one baseline, chosen by the processor of the
  build machine ([0029](adr/0029-linux-arm64-is-a-native-target.md)):
  x86-64 at `x86-64-v3`, and arm64 at `-mcpu=apple-m2`, the ISA and tuning
  of the Apple M2's cores, which ISPC gets as `--cpu=apple-a15` for Open
  Image Denoise's kernels. The deps workflow fails when a library of the
  arm64 image uses SVE, which the M2 lacks and the arm64 runners have,
  outside the functions it selects at run time. The toolchain, deps and
  release images are each a manifest list of a `linux/amd64` and a
  `linux/arm64` image, built on runners of each architecture, and the
  devcontainer pulls the one of its
  host. CI builds and tests umbra on both, on the hosted runners of each
  architecture. Before any library initializes, umbra checks
  that the CPU has every feature of its target's baseline, from CPUID on
  x86-64 and from the kernel's HWCAP bits on arm64, and stops with a fatal
  line that names what is missing instead of an illegal instruction. On
  arm64 the devices are CPUs only: no GPU module is built, `umbra devices`
  lists no GPU, and `--devices=gpu0` is a usage error.
- **CPU devices**: one per NUMA node. Each binds the memory policy of its
  oneTBB arena's threads to its node, so its copies, BVHs, film and
  everything else its batches read live in the node's memory; Docker's
  default seccomp profile allows it only with `--cap-add SYS_NICE`, and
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
- **tev** runs outside umbra, on the host or wherever `--display` points.
- **Clusters**: a coordinator and its workers each run umbra on their own
  machine, on one local network that carries multicast. mDNS runs on UDP
  port 5353, to the group 224.0.0.251, on every interface with IPv4
  multicast but loopback, or the one `--interface` names; its sockets set
  `SO_REUSEPORT`, so umbra shares the port with an `avahi-daemon` on the
  same machine. The coordinator listens on the TCP port `--port`
  names, or on one the system chooses, on every address or on the address
  of `--interface`, and announces it.
  Each worker opens two connections to it there, control and data, and
  renders on its own machine's devices, which it creates for each run and
  destroys at its end; the coordinator alone reads the scene and writes
  the images.
  Multicast does not cross Docker's bridge network, so umbra in a container
  joins a cluster with `--network host`.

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

### The hot path

The hot path is the integrator, from a pixel's camera ray to its color in
the film. Everything that allocates (copies, acceleration structures,
films, samplers' caches) happens at the commit or at a device's first
render, or between two batches, where the ranges of passes a film holds
grow as it gains them rather than being reserved for the samples per pixel
asked for. Within a batch of sample passes, from its first pixel to its last, a
device's functions are declared `[[clang::nonblocking]]`: clang rejects a call to
anything not declared so, and the `rtsan` preset fails if one
allocates, locks or blocks at run time
([0003](adr/0003-no-allocations-on-the-hot-path.md)). A bridge redeclares
nonblocking the library functions the hot path calls.

### Errors and diagnostics

Errors are values: an operation that fails returns
`std::expected<T, Error>` and does not log; the caller that gives up reports
it once, as `fatal:`. Diagnostics go to stderr, one line each, filtered by
level and component with `UMBRA_LOG`; stdout carries only results. umbra
exits with 0 on success, 1 on failure and 2 on a usage error
([0002](adr/0002-cli-diagnostics-on-stderr.md)). Libraries' own diagnostics
are routed into the same log by their bridges, each as its component.
How each phase of a render is timed and reported, at info, at debug and in
a JSON Lines report, is decided in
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
SIGQUIT (Ctrl+\) writes the same, then dies of the signal, as a Go program
does ([0033](adr/0033-diagnostic-signals-are-handled-in-process.md)). `main`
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
([0007](adr/0007-spectral-rendering-from-acescg.md)). Movies leave ACEScg
through the config's display `Rec.2100-PQ - Display` and its view
`ACES 2.0 - HDR 1000 nits (P3 D65)`
([0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). Color spaces, the
config and the transforms between them are explained in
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

Imath's types and functions are used from the delegate down to the GPU
kernels, which compile Imath's `IMATH_HOSTDEVICE` functions with nvcc. Gf
types stay at the Hydra boundary: the delegate converts them where it reads
them. Where a library fixes a layout (Embree's, OptiX's, OpenEXR's), umbra
converts at that crossing ([0019](adr/0019-imath-is-the-math-framework.md)).

### Single-source code

The code every device runs (camera rays, pixel filter, sampler, film, light
shapes) is written once, marked `UMBRA_HOST_DEVICE`, and compiled by clang
for the CPU devices and by nvcc for the GPU module, so the CPU and GPU
devices render the same image.

### Determinism

A frame's image depends on the stage and the frame alone, not on the
history of the session that renders it: a frame synced after the frames
before it, in order, and one jumped straight to give the same image on one
CPU device, up to the order of the running means
(`tests/delegate/session_test.cc`). The sampler is seeded by the pixel and
the pass alone, and dicing is a function of the frame's view. An id means
something only inside the process that gave it, and nothing a pass computes
depends on its value or its order.

OpenUSD names a stage's native instance prototypes (`/__Prototype_1`, ...)
in the order composition registers them, which varies from process to
process, unless `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` is 1. Render nodes
that open the same stage must agree on those names, so umbra requires the
variable: before a command that does work (`devices`, `render`, `worker`,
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
within it. Every device commits and renders from a host thread of its own;
`Workers`, which renders several products at once, commits each frame from
a second and renders each product from a thread of its own. While a run
renders, the frame pipeline's stop watch polls the run's control every 20
ms from a thread of its own, and halts the frames once the run is asked to
stop, and `apps/umbra`'s checkpoint thread writes the checkpoint of the
frames in progress every interval and as the run suspends. The display runs
on a thread of its own while a product renders, each phase whose progress
line is shown has a timer thread that writes it, and a coordinator
announces its cluster from another. A coordinator accepts workers on a
thread of its own, sends heartbeats from another and queues the rebuilds of
workers' render data from a third, and gives each worker three, which read
its control and data connections and send what is queued for its data
connection; a worker reads its control connection on its main thread, its
data connection on a second, sends heartbeats from a third, and renders
each product from a fourth, which drives its devices' threads, while a
fifth, as long as the product renders, answers the coordinator's requests
for its film. Every
thread, and every oneTBB worker as it enters a device's arena, first
configures itself (`core`'s `thread_setup.h`): its floating-point
configuration (flush-to-zero, denormals-are-zero) and the alternate signal
stack (`signal_stack.h`) the crash report of `apps/umbra` runs on. Each
thread umbra starts names itself then, after what it does (`progress`,
`accept`, `device-0`), and the oneTBB workers are named `tbb-worker-<n>` as
they first enter the main thread's implicit arena or a device's, by an
observer of that arena (one that only ever serves another thread's arena,
or a library's, keeps `umbra`); the main thread keeps the program's name. `top -H`, a debugger and
the thread stacks show these names.

### Safety

The compiler and the analyzers enforce the code's safety guarantees:
no unchecked buffer access outside regions justified by a `// SAFETY:`
comment, lifetime and nullability annotations, Clang Thread Safety Analysis,
explicit conversions, and sanitizers in CI. The parsers of bytes from the
network, the mDNS records decoder and the framing, handshake and change
sets of a cluster's connections, are fuzzed by ClusterFuzzLite. The rules
are in [CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules); the security
requirements they serve, the threat model and the assurance case are in
[docs/security.md](security.md).

### Builds and CI

Development and CI run through forge (`python3 -m forge`, `forge/`): one
command per domain (build, check, bench, image, release, ...), each way to
run it a flavor that an option selects, such as `check --all` or
`bench --compare`. One table (`forge/commands.py`) holds the commands, their
flavors and options; the command line, its help and the bash completion
are written from it.

Every CMake preset compiles through ccache, which the toolchain image
carries, when the build finds it, so a build recompiles only the files
whose source, flags or compiler changed. CI runs in that image, and a pull
request runs only the jobs the kinds of files it changes need
(`forge/changes.py`): no build for documentation, the lint job alone for
Python and the workflows it does not build from, and the builds and
sanitizers for the rest. Every test has a time limit, and one that hangs
fails with the stacks of its threads, which a debugger prints from inside
the test process (`tests/main.cc`); every CI job has one too, so that a hang
ends it. Each build job keeps its preset's compiler cache
between runs, and the lint job clang-tidy's results, so that a change to
one file recompiles and re-analyses little more than that file. A push to
`develop` also measures the coverage of every source file, for information
and with no minimum. The jobs and their caches are in
[CONTRIBUTING.md](../CONTRIBUTING.md#daily-commands). The debug and release
presets also build the Google Benchmark executables of `benchmarks/`, one
per module, which time public seams on seeded synthetic scenes and gate
nothing. `forge bench` runs them on the release build, renders generated
scenes, and production scenes from a path the user gives, with
`umbra render --stats`, reading the report's figures as macro cases
without a timer of its own, and files the results
of each run by commit and machine under `build/bench/results/`, and
`forge bench --compare` compares two runs case by case
([CONTRIBUTING.md](../CONTRIBUTING.md#benchmarks)). A push to `develop`
also runs them in CI, for information: the results of each run are kept as
an artifact of it, and compared with those of the last successful run.

### Code that teaches

Each C++ file opens with a description that teaches the theory it
implements, and each shared concept has one owner file the others point at
([0020](adr/0020-code-teaches-rendering-theory.md); see
[CONTRIBUTING.md](../CONTRIBUTING.md#documentation)).
