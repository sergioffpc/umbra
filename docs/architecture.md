# Umbra architecture

This document says how umbra works and how it is built. It is for a developer
who knows modern C++, and has never met rendering or umbra. It follows
sections 1 to 8 of [arc42](https://arc42.org/), a template for documents of
this kind. It gives the whole picture, and points at the files that hold the
detail: each module's README, the C++ file that owns a concept, and
[docs/adr/](adr/), which records the decisions and their reasons.
[GLOSSARY.md](../GLOSSARY.md) defines every term.

## Contents

- [1. Introduction and goals](#1-introduction-and-goals)
  - [Quality goals](#quality-goals)
- [2. Constraints](#2-constraints)
- [3. Context and scope](#3-context-and-scope)
- [4. Solution strategy](#4-solution-strategy)
- [5. Building block view](#5-building-block-view)
  - [Level 1: the executable and its
    modules](#level-1-the-executable-and-its-modules)
  - [Level 2: inside the render delegate](#level-2-inside-the-render-delegate)
  - [Level 2: inside a device](#level-2-inside-a-device)
  - [Level 2: a coordinator node and its render
    nodes](#level-2-a-coordinator-node-and-its-render-nodes)
- [6. Runtime view](#6-runtime-view)
  - [A render](#a-render)
  - [Suspending, cancelling and
    checkpoints](#suspending-cancelling-and-checkpoints)
  - [Resuming a run](#resuming-a-run)
  - [A commit](#a-commit)
  - [Sample passes from one counter](#sample-passes-from-one-counter)
  - [A distributed render](#a-distributed-render)
  - [Denoising the frames](#denoising-the-frames)
  - [Encoding a movie](#encoding-a-movie)
  - [Finding the coordinator node](#finding-the-coordinator-node)
  - [The farm's engine](#the-farms-engine)
  - [A host's agent](#a-hosts-agent)
- [7. Deployment view](#7-deployment-view)
- [8. Crosscutting concepts](#8-crosscutting-concepts)
  - [Host copies, change sets and device
    memory](#host-copies-change-sets-and-device-memory)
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

umbra makes images from the description of a 3D scene. It runs from the
command line, as `umbra render scene.usda`. A few words name what goes in,
what comes out, and what does the work:

- **Stage.** A scene is written in USD, the format of the OpenUSD library, in
  one or more files. Once OpenUSD has opened them, the scene is a stage: a
  tree of objects, called prims.
- **Hydra** is the part of OpenUSD that hands a stage to a renderer, prim by
  prim. umbra reads the geometry, the lights and the materials through it.
- **Render product.** The render settings, prims of the stage too, say which
  images to make. Each image file is a render product. It holds one or more
  render vars: quantities with a value for each pixel, such as the color or
  the depth.
- **Sample.** For each pixel, umbra follows many random paths of light between
  the camera and the lights, from surface to surface. This is path tracing.
  Each path is one sample, and the pixel is the mean of its samples.
- **Sample pass.** One sample of every pixel of a product is a sample pass, or
  a pass. umbra shares out the work in passes.
- **Device.** A device is a part of the machine that renders: the cores of one
  NUMA node, or one NVIDIA GPU. A NUMA node is a group of CPU cores with
  memory of its own beside it.

From a stage to an image, umbra takes these steps:

1. It reads the stage's render settings, and so knows the products to render.
2. It reads the stage through Hydra, and gives every device a copy of what it
   needs.
3. All the devices render the same product at once. Each takes some of its
   passes.
4. umbra averages what the devices rendered. It can show the image in tev, an
   image viewer, as the samples add up.
5. It writes the product as an OpenEXR file. `umbra denoise` removes the noise
   that is left later, from the frames on disk
   ([Denoising the frames](#denoising-the-frames)).

The README's [Status](../README.md#status) lists the lights and the materials
that umbra renders.

### Quality goals

A quality goal says what umbra puts first when two good things compete. The
first goal of the table weighs the most:

| Priority | Goal | What it means |
| --- | --- | --- |
| 1 | Physical realism by default | Light behaves as real light does, unless the stage asks for something else. [ADR 0087](adr/0087-lights-take-artistic-controls.md) decides that umbra honors the artistic controls of UsdLux. umbra does not build this: it ignores them, with a warning. Every light lights everything. A stage may link a light to some prims only, and [ADR 0041](adr/0041-lights-link-and-prims-choose-their-rays.md) decides that umbra honors it. umbra does not build this: it ignores the link, with a warning. |
| 2 | Throughput on all the hardware | Every CPU NUMA node, or every GPU, renders the same frame at once. A run uses one of the two kinds ([ADR 0096](adr/0096-a-run-uses-one-kind-of-device.md)). Each device renders from its own memory, so no device waits on another's memory ([ADR 0004](adr/0004-render-devices.md), [ADR 0013](adr/0013-devices-render-from-their-own-memory.md)). |
| 3 | A predictable hot path | The hot path is the code that a device repeats for every sample. It never waits: it allocates no memory, takes no lock and does no IO ([ADR 0003](adr/0003-no-allocations-on-the-hot-path.md), [ADR 0086](adr/0086-nothing-on-the-hot-path-waits.md)). |
| 4 | Safety | C++ gets as many safety guarantees as it allows: memory, lifetime, thread, nullability and conversion safety. The compiler, the analyzers and CI enforce them. |
| 5 | Teachability | The code teaches the rendering theory that it implements. Its prose is plain, and explains each concept before its formula ([ADR 0020](adr/0020-code-teaches-rendering-theory.md), [ADR 0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md)). Its reader knows C++ and school mathematics, and nothing of graphics. |

## 2. Constraints

A constraint is a choice that every part of umbra has to live with:

| Constraint | Why |
| --- | --- |
| Linux on x86-64, at `x86-64-v3` (AVX2, FMA, BMI2) | umbra is built, tested and released for it. |
| Linux on arm64, at Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`, the features of the Neoverse N1, with generic tuning) | umbra and its dependencies build natively there. That serves Podman on Apple silicon and arm64 servers ([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md), [ADR 0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)). |
| An NVIDIA GPU is optional, on x86-64 and arm64. It has the compute capability `sm_120` or newer, and a driver of R590 or newer. | The GPU device runs on CUDA and OptiX 9.1, NVIDIA's libraries for computing and for tracing rays ([ADR 0062](adr/0062-gpu-devices-on-both-architectures.md)). Apple silicon has no GPU device: macOS has no NVIDIA driver, and Podman's virtual machine passes no GPU through. |
| Scenes enter only through OpenUSD, and prims only through Hydra | umbra has no scene format of its own ([ADR 0012](adr/0012-umbra-is-a-hydra-renderer.md)). |
| An LLVM-only toolchain: clang, libc++, compiler-rt, libunwind, lld | No binary depends on a GCC runtime. nvcc compiles device code only, with clang as its host compiler. |
| C++23, without exceptions or RTTI | Errors are values (`std::expected`). The bridges, which wrap the libraries that throw, are built with both. So are `delegate`, `ies`, `commit` and `session` of the render frontend, which stand on OpenUSD ([ADR 0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)). |
| Third-party code from pinned release tags, under permissive licenses | Dependencies are submodules, built from source. The NVIDIA stack is a pinned prebuilt download. FFmpeg is the one copyleft library that umbra links, under LGPL-2.1-or-later. It is built without its GPL and nonfree parts. umbra links it as shared libraries, which a user may replace, and its source ships in the release ([ADR 0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). penumbra has a second exception, psycopg, under LGPL-3.0-only ([ADR 0083](adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md)). |
| A release is one container image of umbra | It ships umbra with the libraries that umbra is tested with ([ADR 0005](adr/0005-releases-are-a-chiseled-image.md)). |

## 3. Context and scope

The drawing shows umbra as one box, with everything that it exchanges data
with:

```text
                                                 ┌─────────┐
 the user  ── command line, UMBRA_LOG ─────────▶ │         │
           ◀─ stderr: devices, progress, ─────── │         │
              warnings, errors                   │         │
           ◀─ stdout: results ────────────────── │         │
                                                 │         │
 USD stage ── .usda, .usdc, .usdz, with its ───▶ │  umbra  │ ──▶ OpenEXR files,
              layers, .abc files, IES profiles   │         │     one per product
                                                 │         │     and frame
 $OCIO     ── how to convert colors ───────────▶ │         │ ──▶ MP4 movies
 (optional)                                      │         │     (umbra encode)
                                                 │         │ ◀─▶ OpenEXR files,
                                                 │         │     denoised in place
                                                 │         │     (umbra denoise)
                                                 │         │ ──▶ tev (optional),
 other     ◀─ mDNS, TCP ───────────────────────▶ │         │     images over TCP
 machines     (--cluster)                        └────┬────┘
                                                      │ renders on
                 ┌──────────────────┬─────────────────┼────────────────┐
                 ▼                  ▼                 ▼                ▼
          CPU NUMA node 0  …  CPU NUMA node N       GPU 0      …     GPU M
          (cpu0)              (cpuN)                (gpu0)           (gpuM)
                                                    through the driver's CUDA
                                                    and OptiX
```

| Neighbor | What crosses |
| --- | --- |
| User | In: the command and its options. Out, on stderr: the devices that a render runs on, its progress, warnings and errors ([ADR 0002](adr/0002-cli-diagnostics-on-stderr.md)). Out, on stdout: results, such as the list of `umbra devices`. Out: the exit status. |
| USD stage | The prims that Hydra syncs: meshes, lights, cameras, materials, instancers, and the render settings, products and vars. A stage's layers are the files that it is made of: USD files, or Alembic archives (`.abc`, Ogawa only). OpenUSD's usdAbc plugin reads an archive as prims, and umbra builds that plugin against the Alembic submodule. A material may name texture files and `.oso` shaders. They cross as file paths, and no device reads them. |
| OpenColorIO config | How to convert each color space that the stage's colors are in. Without `$OCIO`, umbra uses OpenColorIO's built-in `ocio://cg-config-latest`. |
| OpenEXR files | One file for each render product of each frame, with one layer per render var. Each file records its time code and how many time codes pass in a second (`frame`, `framesPerSecond`). `umbra encode` reads the files back. `umbra denoise` adds the layer `umbraDenoise` to each, and keeps the rest of the file ([ADR 0100](adr/0100-umbra-denoise-denoises-the-frames-on-disk.md)). In the settings' directory, `stats.denoise.json` holds the figures of each frame denoised, which `umbra stats` shows. |
| MP4 movies | One HDR10 AV1 movie for each product, made by `umbra encode`. It joins the frames of the runs of one scene and settings. Its rate comes from `framesPerSecond` and the distance between the frames ([ADR 0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). Beside the movies, `stats.encode.json` holds their figures, which `umbra stats` shows. |
| tev | The whole image of the product that renders, over tev's TCP protocol. umbra sends it again each time that new samples join it. |
| Other machines of a cluster | How they find each other, and the work of a render (see below). |
| CPUs and GPUs | The devices: one per NUMA node, and one per usable GPU. A run renders on one of the two kinds. |

**The other machines of a cluster.** Several machines may share the passes of
each frame. Together they are a cluster, and a name, given with `--cluster`,
identifies it. One process directs the render, the coordinator node. The
others render, the render nodes. Two kinds of traffic join them:

- **Multicast DNS**, on the local network, by which a render node finds the
  coordinator node ([ADR
  0024](adr/0024-workers-find-their-coordinator-by-mdns.md)). The coordinator
  node asks whether its cluster's name is free, announces it, answers queries
  for it, and says goodbye. A render node sends queries.
- **One TCP connection** from each render node to the coordinator node
  ([ADR 0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)). It
  carries, in this order:
  1. the proofs that each end holds the cluster token, the secret of the
     cluster, but never the token itself ([ADR
     0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md));
  2. to the render node, the run: the scene's path, the settings and the
     frames. No scene crosses. The render node opens the stage itself, and
     answers with an identity of what it opened;
  3. to the render node, each frame and the passes to render;
  4. back from it, the pixels that it rendered, then its figures of the frame,
     and its goodbye when it leaves.

  Heartbeats go both ways meanwhile. By them, each end knows that the other is
  still there.

Out of scope: an interactive viewport, a scene format or editor of umbra's
own, and other operating systems or GPU vendors.

## 4. Solution strategy

Each row gives a decision that shapes umbra, and how umbra realizes it. The
decisions with more to say have a paragraph after the tables.

How a scene reaches the devices:

| Decision | How umbra realizes it |
| --- | --- |
| umbra is a Hydra renderer ([ADR 0012](adr/0012-umbra-is-a-hydra-renderer.md)) | Hydra calls a part of umbra, the render delegate, for each prim of the stage. The render delegate converts the prim into umbra's own types: a host copy. |
| Devices are CPU NUMA nodes and GPUs, each rendering from its own memory ([ADR 0004](adr/0004-render-devices.md), [ADR 0013](adr/0013-devices-render-from-their-own-memory.md)) | For each frame, a commit hands every device the same change set: the prims added, updated and removed. Each device copies what it needs, and builds its own render data from it. |
| A run renders on one kind of device ([ADR 0096](adr/0096-a-run-uses-one-kind-of-device.md)) | `--devices` gives the run CPU devices or GPU devices, and CPU devices unless told otherwise. Every render node has one kind, and takes no part in a run of the other. A checkpoint resumes on its own kind (**One kind of device**, below). |
| The hot path never waits ([ADR 0003](adr/0003-no-allocations-on-the-hot-path.md), [ADR 0086](adr/0086-nothing-on-the-hot-path-waits.md)) | A device allocates at the commit and at its first render. The functions that render are `[[clang::nonblocking]]`, which clang and RealtimeSanitizer check. |
| Subdivision surfaces are diced in the sync ([ADR 0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)) | A smooth surface is cut into triangles by its size on screen, before any device sees it. So devices only ever receive triangles. |
| Materials cross as neutral networks ([ADR 0008](adr/0008-materials-cross-as-neutral-networks.md)) | A material reaches the devices as nodes, parameters and connections, with no type of OpenUSD, MaterialX or OSL. |
| Colors are converted to ACEScg ([ADR 0007](adr/0007-spectral-rendering-from-acescg.md)) | OpenColorIO converts every color as the scene syncs, from the color space that the color was authored in. |
| Lights are physical by default ([ADR 0087](adr/0087-lights-take-artistic-controls.md)) | umbra ignores artistic controls, with a warning, though ADR 0087 decides to honor them. It ignores light and shadow linking too, though [ADR 0041](adr/0041-lights-link-and-prims-choose-their-rays.md) decides to honor it. |

How the devices render:

| Decision | How umbra realizes it |
| --- | --- |
| A product renders in zones of image tiles, each image tile through all its passes ([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)), and frames render one after another ([ADR 0036](adr/0036-frames-render-one-after-another.md)) | The coordinator node hands out zones of the image with all their passes, and each device takes the next zone when it is done with the last one. So devices of any speed share a product without a scheduler. On CPU devices, a thread takes an image tile from its first pass to its last, in steps of 16, so its textures stay in the caches. The display fills along the image tile order. |
| Paths are guided when the stage asks for it ([ADR 0095](adr/0095-path-guiding-learns-before-the-image-renders.md)) | A guided frame starts with a learning phase. The coordinator node's own render node traces a small image through each camera of the frame, and keeps a sample of the light at each bounce. The coordinator node trains a guiding field on those samples with Open PGL, and sends it to every render node. A bounce then draws its direction from the field and the material together. `umbra:pathGuiding = true` on the render settings turns guiding on, and a stage that does not author it renders unguided. Only the render node that `umbra render` forks learns. So a run with `--devices=none,cpu` or `none,gpu`, which forks none, fails when its stage turns guiding on, and renders any other stage. |
| The path tracer is a wavefront of single-source stages ([ADR 0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md)) | A device takes many paths at once through one step, a wavefront stage, before the next step. What a stage computes for a path is written once, for clang and nvcc (**The path tracer**, below). |
| CPU and GPU devices run their own execution strategy, and share the math ([ADR 0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)) | Each device backend lays out, queues and schedules its paths in the way that suits its hardware (**Two execution strategies**, below). |
| Densities are typed by their measure ([ADR 0068](adr/0068-densities-are-typed-by-their-measure.md)) | A density says how likely a random sample is to fall around a place, per steradian, per square meter or per nanometer. The type of a density says which. So comparing two densities of different measures does not compile (`include/umbra/render/backend/density/density.h`). |
| Films count samples per pixel, and each var folds by its kind ([ADR 0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)) | A film holds the mean of each pixel's samples. Every film starts with a plane of counts: how many samples each pixel's mean holds. The counts weigh the pixels when two films join (**Films**, below). |
| oneTBB is the one thread pool ([ADR 0001](adr/0001-onetbb-thread-pool.md)) | The CPU devices, the sync, OpenImageIO, Open Image Denoise and the training of Open PGL share it. |

How a run is directed:

| Decision | How umbra realizes it |
| --- | --- |
| Only the render node renders ([ADR 0035](adr/0035-only-the-render-node-renders.md)), reached over one TCP connection ([ADR 0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)) | `umbra render` is the coordinator node. It reads the render settings without Hydra, hands out passes, and joins what comes back. It has no devices, and closes the stage before the run begins. The render nodes are the one that `umbra render` forks and those of its cluster. Each opens the stage itself, and renders on its own devices. |
| A cluster runs one build of umbra ([ADR 0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)), and the protocol has no version of its own ([ADR 0057](adr/0057-the-protocol-has-no-version-of-its-own.md)) | Two builds may compute a pass differently. So the handshake compares the builds, and refuses another. A change to the protocol takes nothing but a new build. A few formats are read by other builds or programs, and are kept still ([Formats that outlive a build](#formats-that-outlive-a-build)). |
| The coordinator node chooses each render node's T ([ADR 0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)) | T, the film interval, is how often a render node sends what it rendered. The coordinator node takes the shortest T, from 1 s to 60 s, with which the films of all the render nodes cost at most a tenth of its time. Every zone that it hands out carries T (**The film interval, T**, in [Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). |
| Render nodes and coordinator nodes prove a shared cluster token ([ADR 0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)) | With a token, each end proves that it holds it, by challenge and response, through libsodium's HMAC-SHA-256. It does so before any run crosses, and never sends the token. The messages are not encrypted: the network has to keep them private. |
| Render nodes find their coordinator node by mDNS ([ADR 0024](adr/0024-workers-find-their-coordinator-by-mdns.md)) | The coordinator node announces its cluster as a DNS-SD service, once it knows that the name is free. A render node browses for it. umbra speaks mDNS itself, with no daemon. |
| A run directory's contents decide what a run does ([ADR 0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)) | A missing or empty run directory renders from the start. One with a checkpoint resumes. umbra refuses one that holds other files, and says to remove it. The coordinator node writes the checkpoint every 15 minutes, and a stats report for each frame. `--root` is the only option about the run directory. |
| A frame can be seen before it is finished ([ADR 0090](adr/0090-a-frame-can-be-seen-before-it-is-finished.md)) | Each unfinished frame has a checkpoint of its own, and may have its images too, with fewer passes. `--to-pass` stops every frame of a run at a pass, and a suspend leaves the images of the frame it stops. The same command goes on from the checkpoints. |

How umbra is written and shipped:

| Decision | How umbra realizes it |
| --- | --- |
| Quantities carry their unit ([ADR 0069](adr/0069-quantities-carry-their-unit.md)) | A length, a count or an identity is a type, not a bare number (**Typed quantities**, below). |
| Imath is the math framework ([ADR 0019](adr/0019-imath-is-the-math-framework.md)), under umbra's math types, which carry their space ([ADR 0063](adr/0063-points-vectors-and-transforms-carry-their-space.md), [ADR 0067](adr/0067-the-rest-of-imath-carries-its-space.md)) | One set of point, vector and transform types serves from the render delegate to the GPU kernels ([Math](#math)). |
| A bridge makes a dependency ergonomic, and is not a gateway to it ([ADR 0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md), [ADR 0032](adr/0032-a-bridge-is-not-a-gateway.md)) | Any module may call a dependency directly. It goes through the dependency's bridge where the bridge offers what it needs. |
| NVIDIA's libraries are used where they exist ([ADR 0091](adr/0091-nvidias-libraries-are-used-where-they-exist.md)) | GPU code calls NVIDIA's library where one does what it needs, such as the OptiX Toolkit's ShaderUtil. Each comes as a pinned download of the toolchain image's NVIDIA stack. |
| Diagnostic signals are handled in-process ([ADR 0033](adr/0033-diagnostic-signals-are-handled-in-process.md), [ADR 0034](adr/0034-stack-reports-name-their-functions.md)) | SIGUSR1 writes the stack of every thread, and umbra carries on. SIGQUIT writes them, and umbra dies ([Errors and diagnostics](#errors-and-diagnostics)). |
| Releases are a chiseled image ([ADR 0005](adr/0005-releases-are-a-chiseled-image.md)) | The image holds only what umbra loads, with no shell and no package manager. |
| Movies are encoded by FFmpeg with libaom ([ADR 0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md), [ADR 0030](adr/0030-a-run-writes-into-its-own-directory.md), [ADR 0084](adr/0084-color-samples-lie-on-the-top-left-pixel.md), [ADR 0090](adr/0090-a-frame-can-be-seen-before-it-is-finished.md), [ADR 0099](adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md)) | `umbra encode` finds the runs of a scene and settings, and joins their frames, finished or not. It encodes each product into one MP4 movie, in two passes: one measures the light, and one encodes. A movie has one name, and replaces one that exists only with `--overwrite`. |
| `umbra stats` shows a run's report ([ADR 0073](adr/0073-umbra-stats-shows-a-runs-report.md), [ADR 0080](adr/0080-umbra-stats-draws-a-runs-frames.md), [ADR 0081](adr/0081-umbra-stats-takes-the-scene.md), [ADR 0102](adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md), [ADR 0106](adr/0106-umbra-stats-names-the-frames-that-stand-out-by-rules-with-a-threshold.md)) | A render ends with a short summary, and names the command that shows the rest. `umbra stats` takes the scene as `umbra encode` does. It joins the stats files of every run, lays out their figures one per line, names the frames to look at, and can compare them with those of other runs. |

**The path tracer.** The problem: no path can visit every light and every
surface, so each path draws its way at random. At each surface that a path
meets, the device does this:

1. It chooses one light, a brighter one more often, and draws a point on it. A
   shadow ray tests whether the surface sees that point.
2. It draws the direction in which the path goes on, by the surface's BSDF:
   the function that says how much light goes from one direction to another.
3. Both steps may find the same light. Multiple importance sampling, MIS,
   gives each find a weight, so that the light counts once in all.
4. Russian roulette may end the path here, at random. The less light the path
   can still carry, the likelier that is.

A ray that meets nothing sees the dome lights and the distant lights, which are
infinitely far away. Two steps differ between the kinds of device. One is
intersection, which finds what a ray meets: Embree does it on a CPU, and OptiX
on a GPU. The other is OSL shading, which [ADR
0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md) decides
and umbra does not build. Every surface is matte.
[src/render/backend/integrator/README.md](../src/render/backend/integrator/README.md)
follows one path from start to end.

**Two execution strategies.** The two kinds of hardware are fast in different
ways:

| | A CPU device | A GPU device |
| --- | --- | --- |
| What is slow | Reading memory outside a core's caches | Threads of one group that do different things |
| How the work is cut | The image is cut into image tiles, small squares of pixels, and the coordinator node hands out zones of them. One thread takes an image tile through every pass of its zone, in steps of 16, then takes the next one. | The device takes larger zones of image tiles, and renders all their pixels at once, in steps of 16 passes, each cut into waves of at most 2²⁰ paths |
| Where the paths lie | In a buffer of each thread, a structure of arrays on its NUMA node, which holds what its paths need | In arrays of a fixed size, allocated at the first render |
| What runs a stage | The thread that has the image tile | One OptiX launch, over all the paths that wait for the stage |
| Owner | `src/device/cpu/zone_render.h`, `src/device/cpu/paths.h` | `src/device/gpu/backend/paths.h` |

Both kinds share out the image (`include/umbra/shared/pass/`). The
coordinator node hands each render node zones of a product's image tiles
([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)):

- On CPU devices and on GPUs alike, the coordinator node cuts a zone from the
  image as it hands it out: the next image tiles of the product, with every
  pass left of them. The zone holds at most the image tiles that the render
  node renders in its film interval T, by its rate. T is from 1 s to 60 s, so
  no render node holds more than a minute of work. Near the end of the
  product, the zone holds at most the render node's share by rate of what is
  left: half of its part by the rates, as for factoring
  (`include/umbra/shared/pass/share_by_rate.h`). The share counts the render
  nodes that have committed the frame with a device that fits. A render node
  that asks gets one image tile at least, the last one of the product
  included, however slow it is. The first zone, before the rate is known,
  holds 64 image tiles on CPU devices and 256 on GPUs.
- The CPU devices of the render node take smaller zones from the zones that it
  holds, by the same share, each by its own rate. A GPU takes at most 256
  image tiles at a time, so that 16 passes of its zone fill one wave.
- A CPU device's threads take the image tiles of a zone one at a time. Between
  two steps of an image tile, a thread pauses while the device hands its film
  over, and gives the image tile back when the run stops. So a thread waits at
  most one step. At the end of a product, a thread with nothing left to take
  helps a thread that still renders: that image tile splits into parts of 8 ×
  8 pixels, which the threads render a step at a time.
- A GPU renders every pixel of its zone at once, 16 passes at a time. A step of
  a whole zone of 256 image tiles fills one wave of 2²⁰ paths, and the GPU
  waits for it once (`src/device/gpu/zone_steps.h`). Between two steps it may
  hand its film over, or stop.
- A GPU that fails as it renders sits out the rest of the run, while another
  device is left. The passes that it lost are the last ones of its image
  tiles. They go back to be rendered once no render node holds earlier passes
  of those image tiles, and another GPU takes them.

`BM_Render` measures a CPU device and a GPU device, each alone
([bench/README.md](../bench/README.md)).

**One kind of device.** A run renders on CPU devices or on GPU devices, never on
both. Embree and OptiX do not find quite the same hits, for example at the edge
of a curve. So a frame that both rendered could show a seam, and an animation
could flicker. The kind belongs to the run, as its scene does
(`include/umbra/shared/metric/device_kind.h`):

- `--devices` gives it, also when it names no device (`none,gpu`). It is CPU
  without the option. `include/umbra/device/pipeline/device_choice.h` owns the
  values.
- The coordinator node sends it to each render node that joins (`kRun`). A render
  node of the other kind leaves before it opens the stage.
- The checkpoint holds it, and a resume on the other kind is refused.
- umbra never changes it on its own. A run on GPUs without a usable GPU is an
  error, and a cluster that loses its last render node of the kind waits for
  another. A run on CPUs beside an idle GPU ends with the `idle-gpu` hint.

**The image tile order.** A CPU device numbers the image tiles of a product
along a path, a zone is a run of consecutive numbers, and its threads take the
image tiles of a zone in order. The path decides
which image tiles render one after another, and so which textures a device
needs at once. The stage chooses it with `umbra:imageTileOrder` on its render
settings: `hilbert`, the default, `scanline` or `spiral`
([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)). The
coordinator node reads it, refuses any other value before the run begins, and
sends it to each render node with the run (`kRun`). The render node gives it to
its devices in the frame parameters. The numbering and the size of an image
tile are in `shared/product` (`include/umbra/shared/product/image_tiles.h`),
where the coordinator node and the devices both reach them. The image is the
same in every order, up to rounding.

A machine offers both kinds to a cluster with two render nodes.

**Films.** A product's samples are rendered in many places, and have to become
one image. So means travel, and join by weight. Say that one film holds the
mean 0.5 of 8 samples of a pixel, and another the mean 0.7 of 8 more. The two
join into 0.6, of 16 samples. Three things keep this right:

- Every film, partial film and checkpoint holds the count of each pixel's
  samples, which is the weight.
- Each var has a fold kind, which says how its plane of the film joins another.
  Every var that umbra renders is a running mean: each number joins on its
  own. The other kind, ranked entries, is a list per pixel that joins by
  name. No film holds it.
- A film crosses the network in chunks, and each chunk ends on a pixel. So no
  fold splits the numbers of one pixel.

`include/umbra/shared/film/film_layout.h` explains the layout of a film.

**Typed quantities.** The problem: a function that takes a `float` takes
meters, centimeters and degrees alike, and the image comes out wrong with no
error. So a value with a unit or an identity has a type of its own, and a
mix-up does not compile:

| What the value is | Its type | Examples |
| --- | --- | --- |
| A quantity with a unit | `quantity::Quantity` | `Meters`, `Radians`, `Bytes`, `Nits`, `Kelvins`, `Stops` |
| A place in a sequence, or how many there are | `quantity::Index`, `quantity::Count` | a frame, a pass, a product, a device, a prim's id, a mesh's points |
| A share of a whole | `quantity::Fraction` | the share of a render that a device waited |
| An exact ratio | `quantity::Rational` | a frame rate of 24000/1001 |
| A time | a `std::chrono` duration, `ShutterFraction`, `FrameOffset`, `TimeCode` | a time limit, a ray's instant in the shutter, the shutter's opening, a place on the stage's timeline |
| A name or a number that only identifies | an `enum class`, or a type of `identity` | a render node's id, a NUMA node, a port, a host's name |
| A color | `colorimetry::Color` | the color of a light |

Three rules go with the types:

- A raw number stands only as a local, at a boundary, or where a value has no
  dimension. A boundary is a dependency, a file format or the wire.
- The values are converted once, where they enter. The render delegate turns
  the stage's units and degrees into meters and radians. A bridge takes and
  gives typed values.
- The rules `umbra-unit-*` and `umbra-raw-arithmetic`, custom checks of
  clang-tidy, find raw numbers where a type belongs.
  [CONTRIBUTING.md](../CONTRIBUTING.md#integers-conversions-and-booleans) says
  where each one fails the build and where it warns.

[src/base/quantity/README.md](../src/base/quantity/README.md) lists the types.

## 5. Building block view

### Level 1: the executable and its modules

umbra is one executable. A process of it takes one of two roles. A render node
renders. A coordinator node directs a render, and writes the images. The
drawing shows which modules each role runs, and what both stand on:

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
│ │ │ commit      │ │ pixel    guiding │ │ │        │ └──────────────┘ │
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
│ shared  what umbra's parts agree on                                  │
│    product  film  pass  metric  stage_identity  stage_digest  prim   │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ base  under every module                                             │
│    core  quantity  identity  diagnostic  machine  thread  math       │
│    colorimetry  bridge                                               │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ movie  for `umbra encode`: a product's frames into an MP4 movie      │
└──────────────────────────────────────────────────────────────────────┘
┌──────────────────────────────────────────────────────────────────────┐
│ denoise  for `umbra denoise`: the frames on disk, each denoised into │
│          its own file                                                │
└──────────────────────────────────────────────────────────────────────┘
```

**Modules and groups.** A module is a directory of code with one
responsibility. A directory of `src/` is a group of modules, and `movie` and
`denoise` are modules of their own. A module's directory, namespace and CMake target are one
name: `src/render/backend/sampler`, `umbra::render::backend::sampler` and
`umbra_render_backend_sampler`. `include/umbra/`, `tests/` and `bench/`
mirror the tree ([ADR 0075](adr/0075-modules-are-grouped-by-component.md),
[ADR 0105](adr/0105-the-contract-group-is-named-shared.md)).

**The two roles.** A render node runs `network`, `render` and `device`. The
coordinator node runs `network` and `coordinator`. Both run `shared` and
`base`. `apps/umbra` is both: `umbra render` forks its render node and is the
coordinator node of its run, and `umbra join` is a render node.

**What `shared` holds.** Two parts that work together have to mean the same
by the same data. `shared` holds two kinds of agreement:

- the two processes agree on `product`, `film`, `pass`, `metric` and
  `stage_identity`. `stage_digest` computes the identity that
  `stage_identity` holds;
- inside a render node, the render frontend, the render backend and the devices
  agree on `prim`: the render data and the change sets.

**Two backends.** The word names two things. The render backend is the group
`render/backend`: the rendering code that is written once for CPUs and GPUs. A
device backend is the code of one kind of device, the module `cpu` or `gpu`.

**Who may use whom.** If any module could use any other, nobody could read,
test or change one without the rest. So the groups are layers. An arrow leads
from a group to the one it stands on, and a group may use every group along
its arrows:

```text
render/frontend      denoise
       │                │
       ▼                ▼
    device         coordinator
       │                │
       ▼                ▼
render/backend       network      movie
       │                │           │
       └───────┬────────┘           │
               ▼                    │
            shared                  │
               │                    │
               └──────▶ base ◀──────┘
```

`network` and `coordinator` use nothing of `render` or `device`. `movie`
stands on `base` alone. `denoise` stands on `coordinator`, whose `directory`
finds the frames, and holds the denoiser itself.

Each module is a static CMake library, or an interface library when it has
headers alone. The graph between the modules has no cycle. A module links its
dependencies publicly, since its public headers include theirs. So the
compiler also shows it the headers of their dependencies: `delegate` sees
those of `bridge::json` through `metric`. But a module may include only its own
headers and those of the modules that it depends on directly.

The GPU module, `libumbra-gpu.so`, is loaded as umbra runs. It links
`bridge::cuda` and `bridge::optix`, and no other module. It sees the headers of
the modules in its `HEADERS`, and compiles some of their sources into itself.
Each of those modules is an edge of the graph, as a link is.

`apps/umbra` builds the executable `umbra` and two libraries it links,
`umbra_app_diagnostics` and `umbra_app_stats`. They stand above every group and
may reach any module. A file of `apps/umbra` includes the headers of the
modules that its own target depends on directly, as a module's file does.

`forge lint --only modules` ([forge/modules.py](../forge/modules.py)) checks
the graph against these rules, and the includes of the modules and of
`apps/umbra`:

- A module reaches its own group and the groups that it stands on, and no
  other ([ADR 0075](adr/0075-modules-are-grouped-by-component.md)).
- Hydra lies in the render frontend alone. `delegate` links it, and so do
  `commit` and `session`, which stand on `delegate`. `ies`, `scene` and
  `subdivision` reach none.
- OpenUSD lies in the render frontend, in `bridge::usd` and in `run`
  ([ADR 0019](adr/0019-imath-is-the-math-framework.md)). `run` reads the stage's
  render settings through that bridge, and reaches no Hydra
  ([ADR 0035](adr/0035-only-the-render-node-renders.md)). `shared`, `network`,
  `device`, the render backend, `movie`, `denoise`, and the other modules of
  `base` and `coordinator` reach neither OpenUSD's libraries nor that bridge.
- The render backend reaches no bridge. Both clang and nvcc compile its code
  ([ADR
  0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)).
- What a device's code reads of `shared` reaches no bridge: `film`,
  `pass`, `prim` and `product`. Neither do `validation` and `memory`.
  `metric` is the exception. It reaches `bridge::json`, which writes the
  report's figures. So `pipeline`, `cpu` and `gpu`, which return a commit's
  figures, reach that bridge through `metric`.
- `stage_identity`, the stage identity's values, reaches no bridge, so
  `protocol` and `service`, which carry an identity, reach none through it.
  `stage_digest` computes an identity, and reaches `bridge::oiio` and
  `bridge::ocio`. `run` and `apps/umbra` depend on it.
- No bridge reaches Hydra.
- A module of `base` other than a bridge reaches no bridge. `math` depends on
  Imath, `core` and `quantity` alone
  ([ADR 0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)).
- A bridge depends on modules of `base` alone. `bridge::embree`,
  `bridge::openpgl` and `bridge::optix` depend on `math`, whose typed values
  they convert.
- The render frontend and `network` do not depend on each other.
  `apps/umbra` joins them (`apps/umbra/node_stage.h`).
- Only tests and benchmarks reach code that exists for the tests.

The lint fails on an edge that breaks a rule, and on a cycle. It fails in two
more cases:

- A module includes a header of a module that it reaches only through another.
  The build would lose the header when the other drops it.
- A rule names no target of the graph. Such a rule matches nothing, and so
  protects nothing.

**The program, `apps/umbra`.** The modules do the work, and `apps/umbra` puts
them together. It parses the command line, runs the command, and shows the
user what happens. [apps/umbra/README.md](../apps/umbra/README.md) is its
manual. Each command has its own file in `apps/umbra/commands/`:

| Command | What it does with the modules |
| --- | --- |
| `umbra render` | It finds the run directory with `directory`, and has `run` direct the render. It forks the render node of its machine. With `--cluster`, it announces its cluster through `discovery`. It turns the stop signals into a suspend or a cancel, and the end of the run into an exit status ([A render](#a-render), [Suspending, cancelling and checkpoints](#suspending-cancelling-and-checkpoints)). |
| `umbra join` | It searches for the coordinator node of its cluster through `discovery`, and renders its run through `service` ([A distributed render](#a-distributed-render)). |
| `umbra encode` | It finds the run directories of a scene and settings with `directory`, gathers each product's frames, refuses a run that lacks the image of a frame, and has `movie` encode them ([Encoding a movie](#encoding-a-movie)). |
| `umbra denoise` | It reads the render settings, finds every run directory of a scene and settings with `directory`, and has `denoise` plan and denoise the frames on the devices of `--devices`, the CPU or GPUs ([Denoising the frames](#denoising-the-frames)). |
| `umbra check` | It opens a `session` without render passes on every device of the machine, or those of `--devices`, has it estimate each frame of `--frames`, and has `device/pipeline` judge and group the devices and lay out what takes the memory ([Host copies, change sets and device memory](#host-copies-change-sets-and-device-memory), [ADR 0101](adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md)). It writes nothing. |
| `umbra stats` | It finds every run directory of a scene and settings, those not completed included, and shows their figures ([apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#reporting-a-renders-figures)). |
| `umbra devices`, `version`, `help`, `completion` | They list the devices, as text or as JSON for the agents of a render farm, the version, the help, and the completion script of bash. The help and the script are written from the tables that the parser reads (`program.h`). |

Three things in the app belong to no module:

- **The stage of a render node.** `service` serves a coordinator node, and
  needs a stage to render. `session` renders a stage, and knows no network.
  `node_stage.h` shows a session to `service` as the `NodeStage` that it asks
  for. So neither module depends on the other.
- **The setup of the process.** `main.cc` configures the main thread, the log
  and the progress. It installs the handlers of the diagnostic signals, and
  checks the environment, before a command does any work.
- **The presentation.** The libraries report messages and progress to sinks,
  and the app's sinks write them
  ([ADR 0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)):
  - `log_output.h` writes the log's lines, on stderr or where `UMBRA_LOG` says;
  - `progress_output.h` shows a line for each phase of the work, drawn in
    place on a terminal, and written every 10% elsewhere;
  - `machine_lines.h` shows under it, on a terminal, what may hold the render
    back: the CPU, the memory, the GPUs, the disk, the network, and how long
    each device waits for passes
    ([ADR 0074](adr/0074-the-progress-shows-the-machines-io.md));
  - `stderr_output.h` is the one writer behind them, so that a log line never
    lands in the middle of the progress;
  - `tev.h` shows the products in tev;
  - `stats_report.h` writes each frame's stats file.

The app's tests run the executable end to end (`tests/end_to_end/`). They
compare its images of small scenes with reference images that the repository
keeps (`tests/references/`). They check the presentation and `umbra stats`
(`tests/umbra/`), and the check of the CPU on the features of other CPUs than
the host's (`tests/cpu_check/`).

**The farm manager, `apps/penumbra`.** A cluster makes one frame ready sooner.
A render farm renders many frames at once, each on one host. penumbra manages
such a farm: it splits a render into tasks, hands them to hosts, and follows
them ([ADR 0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)). It is a
Python project beside `apps/umbra`, released and versioned with umbra. It
builds none of umbra's C++, and CMake does not configure it.
`requirements.txt` pins its dependencies by hash, and its tests are its own
(`apps/penumbra/tests/`). The command `penumbra` has three parts:

| Part | What it does | Where |
| --- | --- | --- |
| `penumbra engine` | One process per farm. It holds the queue, the hosts and the history of every invocation, in an SQL database that Alembic migrates as the engine starts. The database is SQLite, PostgreSQL or MariaDB ([ADR 0083](adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md)). It keeps what each invocation prints in a file of its own. It serves the farm as JSON over HTTP ([The farm's engine](#the-farms-engine)). | `penumbra/engine/` |
| `penumbra agent` | One on every host. It asks the engine for tasks, and runs each as a container of umbra's release image, through podman's REST API ([ADR 0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md), [A host's agent](#a-hosts-agent)). | `penumbra/agent/` |
| `penumbra render`, `denoise`, `encode`, `status`, `log`, `stop`, `host`, `setup` | The user's commands. `render` checks a job, resolves its image to a digest, runs `umbra render --dry-run` in that image, and splits the frames into tasks. It reads each task's run directory, refuses work of the other kind of device, and queues the tasks that did not complete ([ADR 0056](adr/0056-a-tasks-run-directory-decides-its-state.md)). `denoise` checks a denoise job with `umbra denoise --dry-run`, and queues it, after the job of `--after` if given ([ADR 0104](adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md)). `encode` checks an encode job with `umbra encode --dry-run`, and queues it in the same way, as a CPU job ([ADR 0099](adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md)). `host add` installs the agent on a host over the administrator's SSH ([ADR 0103](adr/0103-penumbra-host-add-installs-the-agent-over-ssh.md)), and records the host's SSH destination with the engine. `host sync` runs the steps of `host add` again on every host at its recorded destination, one host at a time unless told otherwise, so that each agent has the engine's configuration. `setup` sets up the engine on its own machine, and shares its Quadlet steps with `host add` (`commands/quadlet.py`). | `penumbra/commands/` |

The engine's API has a public part and one for the agents alone, which is
internal to a release. The user's commands use the public part, through
`penumbra/client.py`. So a script can do through the API whatever the command
line does. Three things follow from this design:

- Every call of `/api/v1` needs the farm token (`penumbra/token.py`).
- The Pydantic models of `penumbra/models.py` are the contract between the
  engine and its callers. The engine describes the public part in OpenAPI, at
  `/openapi.json` and `/docs`.
- A job reaches the engine resolved. The engine does not open the scene or
  read the run directories again: whoever submits the job has done so.

[apps/penumbra/README.md](../apps/penumbra/README.md) is the manual.

**The modules.** The README of each module says what it depends on, and lists
its headers. In the order of the drawing:

| Block | Responsibility | Detail |
| --- | --- | --- |
| `network/protocol` | What a coordinator node and its render nodes say to each other: the messages, their order and their bytes. It also holds how each end notices that the other is gone, by heartbeats. The coordinator node links it, so it includes nothing of `render` or `device`. | [src/network/protocol/README.md](../src/network/protocol/README.md) |
| `network/service` | How a render node serves a run, and how a node sends on its connection without waiting, through an outbox. A render node joins with the identity of its stage. It asks for zones of image tiles, feeds them to its devices, and sends back partial films and figures. It leaves when the run is for the other kind of device, when the run ends, when it is asked to stop, or when it has a problem and cannot go on, such as a device that fails and halts its render. When a GPU fails and the others go on, it says how many passes the GPU lost in each zone ([Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). | [src/network/service/README.md](../src/network/service/README.md) |
| `network/transport` | The connection between the two, over TCP. It puts each message in a frame with its length and kind. Its handshake refuses another build, and has each end prove the cluster token, through `bridge::sodium` ([ADR 0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)). A coordinator node always listens on the loopback too. The tests run the transport in memory, with a double that no production target links. | [src/network/transport/README.md](../src/network/transport/README.md) |
| `network/discovery` | How a render node finds its coordinator node by the cluster's name, over mDNS. Each side is a state machine with no network and no clock, and a driver that runs it over the sockets of `bridge::mdns`. | [src/network/discovery/README.md](../src/network/discovery/README.md) |
| `render/frontend/delegate` | umbra's render delegate. Hydra calls its prims, which convert the stage into host copies. Its render pass prepares each product for the devices. It merges and writes nothing. | [src/render/frontend/delegate/README.md](../src/render/frontend/delegate/README.md) |
| `render/frontend/subdivision` | The dicing of subdivision surfaces by their size on screen, over OpenSubdiv ([ADR 0016](adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)). It includes no OpenUSD. | [src/render/frontend/subdivision/README.md](../src/render/frontend/subdivision/README.md) |
| `render/frontend/ies` | IES profiles, the measured light of real lamps. It parses the text of a profile into checked numbers. It compiles OpenUSD's IES parser into itself, and catches what that parser throws. | [src/render/frontend/ies/README.md](../src/render/frontend/ies/README.md) |
| `render/frontend/scene` | The host copies: what the stage becomes on the host, in umbra's types, meters and ACEScg. The rest of the render frontend works on them. | [src/render/frontend/scene/README.md](../src/render/frontend/scene/README.md) |
| `render/frontend/commit` | What changed since the last frame. It compares the host copies with the ledger, the record of what the devices hold, and builds one change set for all of them ([A commit](#a-commit)). | [src/render/frontend/commit/README.md](../src/render/frontend/commit/README.md) |
| `render/frontend/session` | The way in to the render frontend: a stage that stays open for the whole run. It syncs, commits and renders each frame on the render node's devices. It knows nothing of `network`, and no OpenUSD type leaves it. | [src/render/frontend/session/README.md](../src/render/frontend/session/README.md) |
| `render/backend/sampler` | The random numbers of a render: OpenQMC's PMJ02 with blue noise. Its header explains Monte Carlo estimation. | [src/render/backend/sampler/README.md](../src/render/backend/sampler/README.md) |
| `render/backend/density` | How likely each random sample was to be drawn, typed by its measure and space ([ADR 0068](adr/0068-densities-are-typed-by-their-measure.md)). It holds the MIS weight, and the choice of one element among several. | [src/render/backend/density/README.md](../src/render/backend/density/README.md) |
| `render/backend/spectrum` | Light by its wavelengths. It draws the four wavelengths of a path, turns an ACEScg color into a spectrum, and turns a path's light into CIE XYZ ([ADR 0007](adr/0007-spectral-rendering-from-acescg.md), [ADR 0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)). | [src/render/backend/spectrum/README.md](../src/render/backend/spectrum/README.md) |
| `render/backend/camera` | The camera of a render product, and the rays that it casts through its pixels: pinhole, thin lens or orthographic. | [src/render/backend/camera/README.md](../src/render/backend/camera/README.md) |
| `render/backend/pixel` | Where in a pixel each sample lands, and how a batch of samples goes into the device film. | [src/render/backend/pixel/README.md](../src/render/backend/pixel/README.md) |
| `render/backend/light` | The lights: where a ray meets one, how a point on one is drawn, how much light it sends, and how often it is chosen. The table of the lights is made by host code, at each commit. | [src/render/backend/light/README.md](../src/render/backend/light/README.md) |
| `render/backend/material` | How a surface scatters light. It finds the one base color of a material network, at each commit, and holds the BSDF of a matte surface, which shades every surface. | [src/render/backend/material/README.md](../src/render/backend/material/README.md) |
| `render/backend/guiding` | The reader of a guiding field, which Open PGL trains: the region of a point, the density of a direction there, and a direction drawn from it. Host code checks the field's bytes once, before any device reads them. It stands on no bridge. | [src/render/backend/guiding/README.md](../src/render/backend/guiding/README.md) |
| `render/backend/integrator` | How a path becomes light: the light at each of its vertices, how it goes on, and what it carries. A guiding field and the material draw a bounce together, weighed by the density of their mix. It uses every other module of the render backend. | [src/render/backend/integrator/README.md](../src/render/backend/integrator/README.md) |
| `device/validation` | The change set check. It finds a change set that does not fit what the devices hold, and names the prim. The committer runs it when the `device` component logs at debug level. | [src/device/validation/README.md](../src/device/validation/README.md) |
| `device/memory` | What a device keeps from one commit to the next ([ADR 0013](adr/0013-devices-render-from-their-own-memory.md)): its prims by id, how a change set applies to them, and whether a mesh's acceleration structure is kept, refitted or rebuilt. | [src/device/memory/README.md](../src/device/memory/README.md) |
| `device/pipeline` | The `Device` interface, and the frame pipeline: the host threads that take each device from product to product and from frame to frame. Between a frame's commit and its products, a device may take the frame's guiding field. It also reads `--devices`, and finds the devices that it chooses among a machine's. | [src/device/pipeline/README.md](../src/device/pipeline/README.md) |
| `device/cpu` | The CPU device, one per NUMA node. It finds what rays meet with Embree, in the node's memory, and renders on a oneTBB arena bound to the node. | [src/device/cpu/README.md](../src/device/cpu/README.md) |
| `device/gpu` | The GPU device: a loader linked into umbra, and the module `libumbra-gpu.so`, over CUDA and OptiX. It also reads each GPU's memory, slowdown and load from NVML, and renders on a machine without NVML too. | [src/device/gpu/README.md](../src/device/gpu/README.md) |
| `coordinator/run` | The coordinator node. It reads the render settings and the stage's identity through `bridge::usd`, and closes the stage before the run begins. It accepts the render nodes whose stage is its own, hands out passes and keeps the ledger of who holds which pass, and folds the partial films. It writes a frame while the next one renders ([Level 2: a coordinator node and its render nodes](#level-2-a-coordinator-node-and-its-render-nodes)). | [src/coordinator/run/README.md](../src/coordinator/run/README.md) |
| `coordinator/checkpoint` | A run's checkpoints, the files from which a stopped run goes on ([ADR 0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)). Each is one multipart OpenEXR of one unfinished frame. The module refuses a resume whose run changed, and names what changed ([Resuming a run](#resuming-a-run)). | [src/coordinator/checkpoint/README.md](../src/coordinator/checkpoint/README.md) |
| `coordinator/directory` | The run directory, `<root>/<scene>/<settings>/<frames>/`, whose contents decide whether a run starts, resumes or is refused ([ADR 0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)). It also lists the run directories of one scene and settings, and finds the frames of a product in them. It owns the frames of a run: the time codes that `--frames` and `--step` give. It deletes nothing. | [src/coordinator/directory/README.md](../src/coordinator/directory/README.md) |
| `coordinator/image` | How a whole product film becomes a file. It turns CIE XYZ into ACEScg and writes the OpenEXR file. It holds the display's interface, too. | [src/coordinator/image/README.md](../src/coordinator/image/README.md) |
| `shared/product` | What a render product and its render vars are, and how a described RenderSettings prim becomes products, with its defaults and checks. It numbers the image tiles of a data window in the image tile order. It has no OpenUSD, so a render node and a coordinator node share it. | [src/shared/product/README.md](../src/shared/product/README.md) |
| `shared/film` | The film: its layout, the running mean, the count of passes that it holds in each zone, and how films join. | [src/shared/film/README.md](../src/shared/film/README.md) |
| `shared/pass` | The sample passes of a product ([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)): the counter of image tiles that devices take zones from, the size of a device's zone, and the feed of the zones that a render node is handed. | [src/shared/pass/README.md](../src/shared/pass/README.md) |
| `shared/metric` | What a run measures of itself: the figures of each frame and their JSON, and the hints drawn from them ([ADR 0025](adr/0025-a-run-ends-with-measured-hints.md)). It also names the kinds of device, one of which each run renders on. | [src/shared/metric/README.md](../src/shared/metric/README.md) |
| `shared/stage_identity` | A stage's identity: a digest of each of its layers, and one of the OpenColorIO config. A coordinator node compares it with each render node's. A checkpoint records it too, and a resumed run compares it with its own. | [src/shared/stage_identity/README.md](../src/shared/stage_identity/README.md) |
| `shared/stage_digest` | How a process computes its stage identity: the SHA-1 of each layer, through `bridge::oiio`, and of the OpenColorIO config's text, through `bridge::ocio`. | [src/shared/stage_digest/README.md](../src/shared/stage_digest/README.md) |
| `shared/prim` | The render data and the change sets that a device is handed, as views: geometry, instances, cameras, lights, material networks and textures, each prim under its id. | [src/shared/prim/README.md](../src/shared/prim/README.md) |
| `base/core` | What every file is written with: errors, the safety macros, the marks of single-source code, the owner of a library's handle, and the build. | [src/base/core/README.md](../src/base/core/README.md) |
| `base/quantity` | The numbers that carry their unit or their role, and how they are written ([ADR 0069](adr/0069-quantities-carry-their-unit.md)). | [src/base/quantity/README.md](../src/base/quantity/README.md) |
| `base/identity` | The values that name a thing and only compare: a render node's id, a NUMA node, a CUDA ordinal, an IPv4 address, a port, a host's name. | [src/base/identity/README.md](../src/base/identity/README.md) |
| `base/diagnostic` | The log, and the progress of each phase, which is timed once. It hands both to the sinks that the app installs, and writes nothing itself. | [src/base/diagnostic/README.md](../src/base/diagnostic/README.md) |
| `base/machine` | What umbra reads of the machine: its NUMA nodes, how long umbra waits for files, the limits on its memory and CPUs, and the live figures of the devices. It binds a thread's memory to a NUMA node. | [src/base/machine/README.md](../src/base/machine/README.md) |
| `base/thread` | What every thread sets up first: its floating-point mode, its signal stack and its name. | [src/base/thread/README.md](../src/base/thread/README.md) |
| `base/math` | Points, vectors, directions, normals and transforms, typed by their coordinate space ([Math](#math)). | [src/base/math/README.md](../src/base/math/README.md) |
| `base/colorimetry` | A color as three numbers, in ACEScg or in CIE XYZ, and the step from one to the other. | [src/base/colorimetry/README.md](../src/base/colorimetry/README.md) |
| `base/bridge` | One thin layer over each third-party library bridged ([Bridges to third-party libraries](#bridges-to-third-party-libraries)). | [src/base/bridge/README.md](../src/base/bridge/README.md) |
| `movie` | The encoding of one product's frames into an HDR10 AV1 movie. It names the movie, chooses the layer that it shows, and refuses a movie that exists. It checks that the frames are one sequence and finds its rate. It measures how bright they are, as MaxCLL and MaxFALL, then encodes them through `bridge::ffmpeg`. It writes and reads `stats.encode.json`, the figures of the movies. | [src/movie/README.md](../src/movie/README.md) |
| `denoise` | The denoise of the frames on disk. It finds every frame of every product in the run directories, refuses a product whose frames lack the albedo or the normal, and adds the denoised color to each frame's file as the layer `umbraDenoise`, unless the file changed since it was read. It holds the denoiser, over Open Image Denoise. | [src/denoise/README.md](../src/denoise/README.md) |

### Level 2: inside the render delegate

**The problem.** The stage is OpenUSD's: its objects, the prims, come in the
stage's units, in any color space, and as smooth surfaces. A device renders
from plain numbers in its own memory. Something has to convert the one into
the other. And two frames in a row are nearly the same, so converting
everything again at each frame would waste time.

**The solution.** Hydra, OpenUSD's framework for renderers, finds which prims
changed. The render delegate is umbra's side of Hydra. It takes each frame
through two steps before the devices render it:

1. The **sync** converts each prim that changed into umbra's own form, its
   **host copy**. No device takes part.
2. The **commit** gives every device what changed.

```text
 Hydra render index
        │ syncs
        ▼
 prims ─────────────► host copies ─────────► committer ──────► every device
 (mesh, instancer,    (umbra's types,        (compares with    (change set
  light, material,     meters, base::math,    the ledger,       by dense id)
  camera, render       ACEScg; subdivision    what the devices
  settings)            surfaces diced)        already hold)
                                                   │ the frame
                                                   ▼
 render task ── per product ─► render pass ─► render buffers ─► partial films
                               (frame          (each partial    to the
                                parameters,     film merged)    coordinator node
                                image tile                      (ProductPasses)
                                counter, fed
                                by zones)
```

**Host copies.** A host copy
(`include/umbra/render/frontend/scene/host_copy.h`) holds a prim's data in
umbra's types:

- lengths in meters;
- points, vectors and transforms typed by their coordinate space;
- colors in ACEScg, umbra's one reference color space;
- subdivision surfaces **diced**, which is cut into triangles that look small
  from the camera.

**The committer** (`include/umbra/render/frontend/commit/commit.h`) works out
what the devices lack. It compares the prims synced with the **ledger**, the
host's record of what the devices hold after the last commit. The ledger has a
table per kind of prim. From the difference, the committer builds the **change
set**: the prims added, updated and removed, with what changed in each. The
change set names each prim by its **dense id**, a small number that is the same
on every device. It does not copy the host copies, but views them.

**The change set check.** A change set that does not fit the ones before it
gives a wrong image, and no error. So when the device component logs at debug,
`ChangeSetCheck` (`include/umbra/device/validation/change_set_check.h`) checks
each change set before any device commits it. An inconsistency fails the
commit, and the error names it. The check also logs a digest of all that it
holds. The digest does not depend on the ids, so it compares two renders.

**The render task** (`src/render/frontend/session/render_task.h`) is the code
of umbra that Hydra runs in the middle of a frame. It renders nothing itself:

1. Before the meshes sync, it has the delegate choose what they depend on: the
   shutter, and the view that the dicing sizes its triangles for. The delegate
   also places the lights then.
2. Once the change set is built, it prepares each render product of the frame,
   which is one image file. It creates the product's render buffers, one per
   render var, and has a **render pass** prepare the product.
3. It holds the frame from the devices, which may still render the frame
   before.

**The devices take over.** The render node commits the frame once its
coordinator node announces it. The frame pipeline
(`include/umbra/device/pipeline/frame_render.h`) then has each device commit
the frame and render its products in order. Each device is driven by a host
thread of its own, for the whole render. Frames render one after another
([ADR 0036](adr/0036-frames-render-one-after-another.md)).

**A render pass** gives every device the product's frame parameters and its
image tile counter. A sample pass is one sample of every pixel. The devices
take zones of image tiles from the counter, each with every pass left of its
image tiles. The zones come from the render node's `ProductPasses`
(`include/umbra/shared/pass/product_passes.h`), which feeds the counter with
the zones of the coordinator node. The results go back the
same way. The devices' films are merged into the render buffers as a partial
film, and `ProductPasses` sends it. The delegate writes no file. The
coordinator node does.

**A frame in progress** (`FrameInProgress`,
`src/render/frontend/session/frames_in_progress.h`) owns everything of one
frame, from its sync to its finish:

- its change set;
- its render settings and frame parameters;
- its render passes and render buffers;
- its statistics.

The session and the render task reach a frame only through `FramesInProgress`.
It holds two frames at most: the one that the devices render, and the one
synced ahead. The host copies are shared from frame to frame, and the next sync
writes over them. So the frame frees them as soon as the last device has
committed it.

### Level 2: inside a device

**The problem.** A device is the cores of one NUMA node, or one GPU. It follows
rays through the scene, and each ray reads memory at places that nobody can
guess. Reads of another node's memory, or across the PCIe bus, are slow.

**The solution.** Each device holds its own copy of the scene, and reads only
its own memory while it renders
([ADR 0013](adr/0013-devices-render-from-their-own-memory.md)). It keeps the
image that it computes there too, in its **device film**:

```text
 change set ─► commit ─► own copies ─► acceleration structures ─┐
 (views of     (ids      (in the       (per prototype, per       │
  host copies)  applied)  device's      light with a shape,      │
                          memory)       one top level)           ▼
 image tile ───► render a step of a zone,   ─► hand the film over to the
 counter         or of an image tile,        host, and start it again
                 into the film's running     from zero passes
                 means and each pixel's
                 count
```

- An **acceleration structure** is a tree of boxes, with which a ray finds
  quickly what it meets. There is one per **prototype**, which is geometry held
  once for all of its instances. There is one per light with a shape. One more,
  the top level, holds all the instances.
- A device takes a **zone** from the counter: a run of image tiles with
  consecutive numbers, with every pass left of them. Each thread of a CPU
  device takes an image tile of the zone through all those passes, in
  **steps** of 16, then takes the next one. A GPU
  renders every pixel of the zone at once, in steps of 16 passes.
- The device hands its film over between two steps of a GPU, or once every
  thread is at the end of a step, never within one. It does so when a partial film is
  due, before it waits for passes, and at the end of the product
  (`include/umbra/shared/film/film_hand_off.h`).
- Between its commit and its first product, a device may take the frame's
  **guiding field**, which says from which directions light reaches each part of
  the scene (`Device::Guide`). A CPU device copies it into its node's memory, and
  a GPU device into the GPU's. Each counts it with its film, and keeps it fixed
  until the next commit drops it. The frame pipeline asks for the field after the commit
  is counted, so a device may wait for it while the host syncs the next frame
  (`ProductEvents::Guide`). The render frontend's learning render
  (`src/render/frontend/session/learning_render.h`) answers it: it traces the
  frame's learning phase on the devices that the render node's guidance asks
  for (`Device::Learn`), then hands each device the frame's field, or none.

**The film** (`include/umbra/shared/film/film_layout.h`) holds the mean of
each pixel's samples, and how many they are. Its first plane is the count
plane, one count per pixel. The planes of the vars follow. Each has the fold
kind of its var, which says how two films of it are joined
([ADR 0058](adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md)).

**Two kinds of device.** Both follow the same shape, and run the same
single-source code for the light: the camera rays, the pixel filter, the
sampler, the wavelengths, the lights, the materials, the integrator and the
film. clang compiles that code for the CPU, and nvcc for the GPU. So both draw
the same samples and compute the same light. A run renders on one kind alone
([ADR 0096](adr/0096-a-run-uses-one-kind-of-device.md)), so
every device of a frame is of that kind. The two kinds differ in how they
trace rays and how they split the work
([ADR 0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)):

| | CPU device | GPU device |
| --- | --- | --- |
| Acceleration structures | Embree's BVHs | OptiX's GAS and IAS |
| How the work is split | Into square image tiles of the data window (`kImageTileSize`), numbered along the run's image tile order. The device takes zones of them, with their passes, and starts a task of its arena for each image tile. A thread renders every pass of the zone in its image tile, step by step, then takes the next image tile. | Into the same image tiles, in zones of at most 256. The device renders a zone's pixels in steps of 16 passes, and each step in waves of paths. A path finds its pixel in a table of the image tiles (`src/device/gpu/backend/zone_pixels.h`) |
| Paths carried at once | 1024 per thread, in a buffer of its own ([ADR 0092](adr/0092-the-cpus-path-buffer-grows-with-its-data.md)) | 2²⁰, in arrays of the GPU's memory, allocated at the first render |
| One stage | A loop of the thread over its paths | An OptiX launch over the paths still going |
| Owner | `src/device/cpu/zone_render.h`, `src/device/cpu/paths.h` | `src/device/gpu/backend/paths.h` |

**The wavefront stages.** A path is the chain of rays of one sample, from the
camera toward the lights. To follow one path to its end, then the next, would
make a core load other code and data at every step. On a GPU, threads that do
different things wait for each other. So both devices take many paths through
one step, a **wavefront stage**, before the next:

```text
 camera ─► intersect ─► shade ─► shadow ─► gather
               ▲                    │
               └── once per bounce ─┘
```

1. *Camera*: cast the camera rays, and draw each path's wavelengths.
2. *Intersect*: find what each ray meets first. For a camera ray, keep the
   depth, the normal and the albedo of what it met. A ray that meets nothing
   adds the light of the domes and distant lights that it sees, weighed by MIS,
   and its path ends. (MIS shares the light out between the two ways of finding
   it: `include/umbra/render/backend/density/mis_weight.h`.) A CPU device
   traces the camera rays in packets of 8 neighboring pixels.
3. *Shade*: where a ray meets a light, add its light, weighed by MIS, and end
   the path. Where a ray meets a surface, choose a point on a light, and
   compute how much of its light the surface sends on. Then draw the direction
   in which the path goes on, unless Russian roulette ends it, a random draw
   that stops paths of little light. On a device that holds a guiding
   field, half of these directions come from the field, times the cosine with
   the surface's normal, and half from the material. Both the light and the
   direction are weighed by the density of that mix, and roulette judges the
   path by the light that the material alone would give it
   (`include/umbra/render/backend/integrator/guided_bsdf.h`).
4. *Shadow*: add the light chosen in stage 3 where nothing stands between the
   surface and the light.
5. *Gather*: add each path's sample to its pixel: its light, and what its
   camera ray met first. A sample with a NaN or a faulty infinity is dropped
   whole, and counted. The mean of the pixel's samples goes into the film,
   scaled by the camera's exposure, and weighed by the samples that the pixel
   kept.

A CPU device runs stages 2 to 4 until no path goes on. The host of a GPU cannot
know when that is without waiting. So it queues 8 bounces, and one more launch,
*finish*, which carries the few paths left to their end. A larger product
renders in more waves, and takes no more memory for its paths.

### Level 2: a coordinator node and its render nodes

**The problem.** Several machines can each render some of a frame's samples,
and the image is the mean of them all. Something has to say who renders what,
so that no sample is missing and none counts twice. And any machine may slow
down or fail halfway.

**The solution.** One process, the **coordinator node**, directs the run and
renders nothing. The **render nodes** render, each on the devices of its
machine. They work with these things:

- A **product frame** is one render product, an image file, of one frame.
- A **sample pass** is one sample of every pixel of it. A pass computes the
  same on any device.
- A **zone** is a run of image tiles with consecutive numbers, a patch of the
  image. The coordinator node hands a zone to one render node, with every pass
  left of its image tiles.
- A **partial film** is what the devices of a render node rendered of a product
  frame since its last one, merged. The render node sends one about every T,
  the film interval. It crosses the network as a **film of zones**: the pixels
  of the image tiles of its zones, and no other.
- The **product film** is the fold of all the partial films: the image so far.

```text
 coordinator node (no Hydra, no device)        render node
 ──────────────────────────────────────        ───────────────────────────────
 bridge::usd: settings, stage identity;        ServeRun over a NodeStage,
   then the stage closes                         the session of the delegate
 per product frame:                            per product frame:
   ledger: where each pass is ──── kZone ────►   feed: the zones at hand
                                                    │ smaller zones
                                                    ▼
                                                 devices: a device film each
                                                    │ merge, about every T
                                                    ▼
   product film, two buffers ◄──── chunks ────   partial film
        │ once every pass is folded
        ▼
   write, while the next frame renders
```

The messages of a run, in their order
(`include/umbra/network/protocol/protocol.h`):

```text
 coordinator node                              render node
 joining
   kRun: scene, settings, kind   ────────────► compares the kind of device
     of device, image tile order,              opens the stage
     frames, crop                              compiles the GPU programs
                                 ◄──────────── kReady: devices, identity
   kAccepted, or kRefused: why   ────────────►
 each frame N
   kFrame: N's products          ────────────►
                                 ◄──────────── kFigures, of frame N−1
                                               commits N
                                 ◄──────────── kCommitted: which devices fit
                                               syncs N+1 meanwhile
   a guided frame, with the own
   render node only
   kLearn: round 0, the cameras  ────────────► traces the small images
                                 ◄──────────── kSmallImage, with a display
                                 ◄──────────── kSamples: light samples
   trains; kField; kLearn: 1     ────────────► traces again, guided
                                 ◄──────────── kSamples
   … up to the last round
   trains; kField, to every      ────────────► holds the field
     render node
                                 ◄──────────── kZoneRequest  ┐
   kZone: a zone, T              ────────────► renders       │ until every
                                 ◄──────────── kFilmReady    │ pass is folded
   kFilmSend: the grant          ────────────►               │
                                 ◄──────────── kFilmHeader,  │
                                               kFilmChunk... ┘
 the end
   kEnd                          ────────────►
                                 ◄──────────── kFigures, of the last frame
 at any time
   kHeartbeat, every second      ◄───────────► kHeartbeat, every second
   kStop: leave the run          ────────────►
                                 ◄──────────── kBye: leaves, and why
                                 ◄──────────── kPassesLost: a GPU failed
```

No scene crosses the protocol. Each render node opens the stage itself, by its
path. The protocol has no version of its own
([Formats that outlive a build](#formats-that-outlive-a-build)). A frame
without guiding has no `kLearn`, `kSmallImage`, `kSamples` or `kField`
([A distributed render](#a-distributed-render) tells the learning phase).

**The coordinator node** (`include/umbra/coordinator/run/coordinator_node.h`)
prepares the run in these steps:

1. It starts to listen for render nodes, on a thread of its own
   (`src/coordinator/run/members.h`). The next steps may take minutes, and no
   render node's handshake waits for them.
2. It opens the stage through `bridge::usd`. It reads the products of every
   frame, whether each frame is guided, the image tile order and the stage
   identity, then closes the stage. So its composed scene and a render node's
   are never in memory together. That matters most on the machine of
   `umbra render`, which runs both. A run that forked no render node fails
   here when a frame is guided, since no render node learns its field
   (`CheckGuidedFramesLearn`, `src/coordinator/run/frame_learning.h`).
3. It turns the settings read into products through the one function of
   `product` that the render delegate uses too
   (`include/umbra/shared/product/settings_products.h`,
   `include/umbra/coordinator/run/products.h`). So its product film lays its
   planes out as a render node's film does. A run with `--crop` narrows each
   product's data window there, and leaves out a product that the crop misses
   (`include/umbra/shared/product/crop.h`). A crop that misses every product
   fails the run here, before any render node opens the stage.
4. It reserves the memory of every product film, for the product's largest
   frame of the run, and logs it at info. A run that needs more memory than the
   machine has fails here, before any render node joins. A film has a count per
   pixel, and the channels of the vars that a device renders, each a number of
   4 B. A product film has two buffers of that size:

   ```text
   bytes = 2 × pixels of the data window × (1 + channels) × 4
   ```

**Joining.** Any number of render nodes take part in a run, and each joins at
any time:

1. The two ends greet each other
   (`include/umbra/network/transport/transport.h`). A render node of another
   build of umbra is refused here.
2. The coordinator node sends the run (`kRun`), with its kind of device, its
   image tile order and its crop, if any. The render node's products then have
   the data windows of the coordinator node's. A render node of the other kind
   leaves here.
3. The render node opens the stage, which may take minutes. The other render
   nodes render on. It sends heartbeats meanwhile, so it is not taken for lost.
   One whose process stops falls silent, and is lost after 5 s as any other.
   The coordinator node sends it heartbeats too, from the run on. It warns of a
   render node that is still opening the stage after 30 s, then after 1 min,
   2 min, 4 min and so on.
4. A render node on GPUs compiles their programs, unless OptiX's disk cache
   holds them (`src/device/gpu/README.md`, **Compiling the programs**). It
   takes seconds, and comes here so that no frame waits for it: the
   coordinator node's first split of a frame counts only the render nodes that
   are ready. The heartbeats say since when the compile runs, and the
   coordinator node shows it as a line of its own once it has lasted 1 s. The
   slow-stage warnings then speak of the compile.
5. The render node says that it is ready (`kReady`), with the identity of the
   stage that it opened, and the time of its compile, if there was one. The
   coordinator node reports that time apart from every frame: in the cluster
   map, in the stats file of the first frame, and in a hint.
6. The coordinator node accepts it (`kAccepted`) only when that identity equals
   its own. It then announces the current frame (`kFrame`), which the render
   node syncs, commits, and asks passes of.

**The identity check.** Two machines may find different files at the same path.
The mean of two scenes is an image of neither, and no step would fail. So each
process describes the scene that it read in a **stage identity**
(`include/umbra/shared/stage_identity/stage_identity.h`):

- the SHA-1 of each layer that the stage uses, by the layer's identifier. The
  layers and manifests that its value clips name count too, opened or not;
- the SHA-1 of the text of the OpenColorIO config: the one that `$OCIO` names,
  or OpenColorIO's built-in one.

The order of the layers does not matter. When the identities differ, the
coordinator node refuses the render node (`kRefused`). The refusal names the
first layer that differs or is missing, or both configs. Both ends warn of it.
A render node that cannot open the stage, or read a layer, leaves instead
(`kBye`) and says why. The coordinator node warns of that too. Its lines name
each render node by its number in the run and its host: "render node 2
(render-02)".

**The render node** (`include/umbra/network/service/render_node.h`) sees the
stage only as a `NodeStage`. Its caller, `apps/umbra`, makes one of the render
delegate's `Session`, and gives the session the render node's feeds
(`LoadOptions::passes`). Each product then takes its passes from its feed.

**Who sends and who waits.** A device that waits for the network renders
nothing, and one render node that stops reading must not hold up the others.
So no thread that has other work sends. Both ends send through the **outbox**
of `network/service` (`include/umbra/network/service/outbox.h`), a queue with a
thread of its own that sends what is posted. Each end sets the options of its
outbox to what it needs:

- On a render node, a device only queues its request in the outbox. The
  outbox's thread sends the small messages. Another thread sends the films
  through the same outbox, one message at a time, so the small messages go
  between two of them.
- On the coordinator node, one thread receives. It goes round the connections,
  and takes one message of each at a time, so no render node waits behind
  another's film. Each render node has an outbox of its own, which is watched:
  it closes its connection once a send to the render node fails or no longer
  moves. Another thread posts the heartbeats.

**The size of a zone.** On CPU devices and on GPUs alike, a zone keeps its
render node busy for about T. So a slow render node takes few image tiles, and
the wait at the end of a frame stays within about T. The coordinator node
measures the rate r of each render node on each product, in passes of the
whole image per second. It divides the passes of each partial film by the time
since the one before, or since the first zone for the first film. The rate
stays from frame to frame. With I the image tiles of the image, a zone then
holds image tiles whose passes left add up to

```text
w = r · T · I
```

passes of image tiles at most, and at least one image tile. Near the end of the
product, a zone holds at most the render node's share by rate of what is left
(`include/umbra/shared/pass/share_by_rate.h`,
`src/coordinator/run/frame_passes.h`). A render node without a rate gets 64
image tiles on CPU devices, and 256 on GPUs.

**Asking for passes.** Requests and zones follow these rules
(`include/umbra/shared/pass/zone_feed.h`, `src/network/service/frame_feeds.h`):

- A render node asks before its devices run out: when the image tiles at hand
  in its feeds that no device has taken are fewer than its devices that fit the
  frame. It has one request out at a time.
- The coordinator node answers with a zone of the first product, in the
  products' order, that has passes to hand out. Returned passes go first. No
  pass is kept for anyone.
- When the frame has no pass to hand out, the request waits. A pass handed out
  may still come back. If the frame ends first, the request is dropped, and the
  render node asks anew in the next frame.
- A device whose feed is empty goes on to another feed of the frame that holds
  passes (`pass::FeedBoard`), and may come back. It waits only when no feed
  holds any.
- A device that leaves a product, or is about to wait, hands its device film
  over first (`pass::FeedIdle`). That film goes at once, whatever T says. So
  the last passes of a product fold without waiting for T.
- A product's feed ends only once every pass of the product is folded, since
  none can come back after that. The coordinator node then sends every render
  node an empty zone of the product. A render node that joins later gets it at
  its first request.
- The announcement of a frame ends the feeds of the frame before. So a render
  node still on the older frame, such as one that joined at its end, gives it
  up.

**The film interval, T.** With a short T, the display and the checkpoints
follow close behind the render, and a frame ends soon. But each film costs the
coordinator node time. The right T depends on the network, on the size of the
films and on the number of render nodes, so no user can know it. The
coordinator node chooses T for each render node
(`include/umbra/coordinator/run/film_interval.h`,
[ADR 0040](adr/0040-the-coordinator-chooses-each-render-nodes-t.md)). It is the
shortest T that keeps the films within a tenth of the coordinator node's time:

1. A film costs the time from its grant (`kFilmSend`) until it is folded whole,
   receiving and folding included. The cost is smoothed per render node and
   product.
2. C, the cost of a render node per T, is the sum over its products.
3. With N render nodes in the run,

   ```text
   T = N · C / (1/10), kept from 1 s to 60 s
   ```

   Four render nodes whose films cost 0.3 s per T get T = 4 × 0.3 / 0.1 = 12 s.

The 60 s hold even when the films then take more than a tenth of the time. The
`film-interval` hint says so. Every render node starts at 1 s, and its first
film sets its T. The coordinator node chooses T again when a film changes the
cost, and for every render node when one joins or leaves. It logs each change
at debug. T travels with each zone (`HandedZone::film_interval`), and the
render node goes by the T of the last zone that it got.

**When a partial film is due.** T runs from the frame's commit, and then from
the moment that the last film was taken. One film goes in these steps:

1. The first device to end a step after T, a GPU or a thread of a CPU device,
   asks every device for its film (`product::FilmSchedule`). Each hands its
   film over after its step, or once its threads end their steps, and starts
   again from zero passes. So each pass is in one partial film only.
2. Once the first device has handed over, the render node says that a film is
   ready (`kFilmReady`).
3. The coordinator node grants the film (`kFilmSend`), when no other film of
   the product is arriving. The others wait in the order in which they asked.
4. The films' thread merges what the devices have handed over by then
   (`pass::PartialFilms`), each pixel weighted by its counts, and sends it. T
   runs again from the start of this step. The devices render on.

A film holds whole passes of each image tile only. So a render node whose
steps outlast T sends one film per step. Once every device has left the product, what they handed
over last goes at once, as the product's last film.

A frame keeps its partial films and render buffers until no film of them is on
its way (`FrameFeeds::Finished`, `src/network/service/frame_feeds.cc`). That
holds for a run whose coordinator node is gone too. The closed connection then
ends the send at once.

**The grant and the chunks.** One film per product is on its way at a time, so
neither end keeps films waiting whole in memory. A slow link stretches the
interval between films by itself. The render node sends the film from its
merged planes where they lie: a header, the count plane, then the vars' planes.
They go in chunks of at most 256 KiB, and each chunk ends at the end of a
pixel. The requests and heartbeats posted meanwhile go between two chunks. So
none of them waits behind a whole film.

**The film of zones** (`include/umbra/shared/film/zone_pixels.h`). A render
node renders the zones that it is handed, each a patch of the image. Its
partial film holds samples in the image tiles of those zones, and a count of 0
in every other pixel. So the film that crosses the network holds the pixels of
those image tiles alone:

```text
 the image, 4 image tiles          the film of the zone of image tiles 1 and 2
 ┌─────┬─────┐
 │  0  │  1  │                     header: zone [1, 3), its passes
 ├─────┼─────┤                     counts:  the rows of 1 │ the rows of 2
 │  3  │  2  │                     color:   the rows of 1 │ the rows of 2
 └─────┴─────┘
```

- The header names the zones and their passes (`film::ZonePasses`). Both ends
  number the image tiles of the product alike, by its window and its image
  tile order (`film::FilmImageTiles`). So the header says which pixels follow, and
  no chunk carries a position.
- Each plane goes zone by zone, image tile by image tile along the image tile
  order, and row by row within an image tile.
- The bytes of a film follow what its render node rendered. With N render
  nodes, each sends about an Nth of the image at a time, and the cost C of a
  film falls with it. So the film interval T = N · C / f stays about the same
  as render nodes join, and does not grow with their number.
- The render node's own films cover the whole data window, since a zone may
  lie anywhere in it. The sender gathers the rows of the film's image
  tiles out of them.

The chunks wait in umbra's queues, and not in the operating system. A byte that
the socket has taken leaves before every byte written after it. So the socket
of each connection, at both ends, holds at most about one chunk not yet sent
(`TCP_NOTSENT_LOWAT`, `include/umbra/network/transport/tcp_transport.h`). The
bytes in flight are not limited, and still keep a fast link busy. A heartbeat
posted during a chunk then waits for one to two chunks on the link: 2 to 4 ms
at 1 Gbit/s, and 21 to 42 ms at 100 Mbit/s. A priority on the socket would not do it, as
it marks the film's packets and the heartbeat's alike. Where the kernel refuses
the option, the connection works on without the limit, and says so once, at
debug level.

**The fold, double-buffered**
(`include/umbra/shared/film/product_film.h`). A connection may drop in the
middle of a film. Half a film in the image could not be taken out again, and
its samples would count twice once its passes are rendered anew. So the product
film has two buffers:

```text
 current buffer ──┐
                  ├── fold ──► second buffer      for each chunk, in the
 chunk ───────────┘                               film's image tiles
 current buffer ◄── copy ─── second buffer        after the last chunk, the
                                                  film's image tiles
```

- Each plane folds as its fold kind says (`film::FoldPixels`). The counts add
  up. A mean takes the m samples that the film brings into the n that are
  folded. The count plane arrives first, so m is the second buffer's count less
  the current buffer's.
- The result is the mean of all the films, weighted by their counts of each
  pixel. The order in which they arrive changes it only by float rounding.
- A fold reads and writes the image tiles of the film's zones, and no other
  pixel. So a film costs the coordinator node what its zones hold, whatever
  the size of the image.
- A film that stops halfway leaves what it wrote in the second buffer, which
  nothing reads. The current buffer is intact, and the film's passes return.
  So no pass counts twice, and none is missing.
- Each chunk folds as it arrives, on the coordinator node's thread. No buffer
  holds a whole film that arrives. Films of different products may arrive at
  the same time, each into its own product film.

**Frames one after another, one synced ahead**
([ADR 0036](adr/0036-frames-render-one-after-another.md)). Two kinds of work
would leave the devices idle between two frames: the sync of the next one, and
the write of the last. Both run beside the render:

```text
 render node, host        │ sync N+1 │              │ sync N+2 │
 render node, devices     │ render N       │ commit  │ render N+1 …
 coordinator node, write                   │ write N │
                                           ▲
                                           every pass of N is folded: kFrame N+1
```

- The coordinator node announces N+1 once every product of N is folded. The
  announcement of N names the frame that comes after it, for the render node to
  sync ahead. That is N+1, unless N+1 needs no render, as when an earlier
  process of the run finished it.
- A thread of its own writes N, product by product
  (`src/coordinator/run/frame_write.h`). A product film stays N's until its
  file is written. Until then, the coordinator node grants no film of N+1 of
  that product.
- The session holds N+1 from the devices until the render node commits it
  (`session::Session::CommitFrame`), on its announcement. The render node first
  compares the products announced with those of its own sync. If they differ,
  it leaves (`kBye`).
- `kCommitted` says which devices fit, and the memory that each holds, by
  kind, with the bytes of the frame's changes by kind. It also
  gives how each product's camera sees the frame, which the files record. The
  coordinator node has no camera. A render node commits a frame once, and the
  coordinator node keeps one commit of a render node for each frame. It drops
  a commit of a frame that the render node has committed, and a commit of a
  frame that the run has not announced. A dropped commit changes nothing, and
  the render node stays in the run. The figures of a frame have the same
  limit (**Figures**, below).

**A frame that does not fit a device.** A device that runs out of memory at its
commit (`kResourceExhausted`) **sits out** this frame and every later one. It
counts what it held as it failed, by kind, before it drops anything, and the
render node warns with those bytes and their largest kinds. The render node's
kCommitted carries them, with the bytes of the frame's changes by kind.
Sitting out is no error, and the other devices render its share. The device
cannot come back: its commit stopped halfway, and the host copies that could
make it whole again are freed. So the frame pipeline keeps it out, and gives it
no change set and no pass again. Only the devices that fit count toward the
render node's requests and zones. When a frame fits no device of any render
node in the run, and none is joining, nobody would ask for its passes. The
coordinator node then writes the frame's checkpoint, fails the run with
`kResourceExhausted`, and names the frame, what each device held as it ran out,
and the bytes of the frame's changes, each with its largest kinds.

**Losing a render node.** The **pass ledger** of a product frame
(`src/coordinator/run/pass_ledger.h`) says where each pass is, in each
zone of the image: a run of image tiles, numbered as the image tile order
numbers them (`include/umbra/shared/product/image_tiles.h`). The coordinator
node cuts zones from the image as it hands them out, sized by each render
node's rate, each with every pass left of its image tiles. A zone has one
holder at a time, and the passes of a pixel render in order. So a count says
which passes a film holds of an image tile: the first ones, or those after the
passes of the films before. Films, losses and checkpoints name their passes by
a count per zone (`include/umbra/shared/film/zone_passes.h`). A render node
holds a pass until a film with that pass has folded:

```text
 not handed out ───zone──► held by a render node ──film folds──► folded
                              ▲            │
                             zone          │ the render node is lost or leaves,
                              │            ▼ or its GPU loses the pass
                              └── returned ┘
```

The coordinator node holds a render node lost in five cases:

- Its connection closes or fails.
- Nothing came from it for more than 5 s
  (`include/umbra/network/protocol/liveness.h`), while it joins or renders.
  The silence counts from the run that it was sent. The coordinator node judges
  it only when no message waits to be read.
- Nothing that goes to it moved for more than 5 s. A thread, the send watch,
  looks at every outbox, and the outbox closes its connection when it is stuck
  (`include/umbra/network/service/outbox.h`). The heartbeats alone would not
  show that: they come from another thread than the one that should read.
- It sends something that makes no sense. That is a message that does not
  decode, a film that does not fit its product, a pass that is not its own to
  send, or a number that cannot be. Two numbers cannot be. One is the passes
  that a render node says it lost, when they are more than their count holds
  once added to those of its film that is arriving. The other is more light
  samples than the passes of a learning round make. Such a message costs its
  sender, and not the run. The own render node is the exception. While a
  guided frame learns, its loss fails the learning phase, whatever the cause,
  and the run fails with it ([A distributed render](#a-distributed-render)).
- It was asked to stop, and sent no part of its films for more than 15 s
  ([ADR 0093](adr/0093-a-suspend-does-not-wait-for-a-render-node-that-hangs.md)).
  A part is the announcement of a film, its header or a chunk. A heartbeat is
  none, since it comes from a thread of its own. The time that a film waits
  for its turn does not count. After 5 s the coordinator node warns that the
  render node sends nothing.

It then warns, naming the render node and the reason. It closes the connection,
drops the film that was arriving, and grants the next one waiting. Every pass
that the render node held returns, to be handed out before any new one: the
passes of each image tile that no folded film holds, and another render node
goes on from there. Its finished passes that reached no film leave
the progress. The films already folded stay.

A render node that is only slow is never lost while it renders. It is heard,
and the run waits, however long a pass takes. A device that hangs while the
heartbeats go on is a bug of umbra. The render node's thread stacks show it
(`SIGUSR1`). Two waits have a bound, since the run cannot end without them: a
suspend, as above, and a round of the learning phase. A round whose light
samples and small images stop coming for more than 15 s fails its phase, and
the run with it.

A render node that hangs while it opens the stage is not lost either. Its
heartbeats come from a thread of their own, and go on. The coordinator node
cannot tell it from one whose stage is slow to open. So it warns, ever more
rarely, that the render node is still opening the stage
(`src/coordinator/run/members.h`), and goes on waiting. SIGUSR1, sent to the
render node, shows where it hangs. A limit on the time of the whole run belongs
to the scheduler or to penumbra ([ADR
0053](adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md)).

**Leaving.** A render node leaves before the end of the run for one of three
causes (`protocol::LeaveCause`):

- **It was asked to.** The coordinator node asks it (`kStop`), or its own
  process is asked to stop (SIGINT or SIGTERM on `umbra join`).
- **It has a problem.** It cannot open the stage, its products differ from those
  announced, a frame fails to sync or commit, or a device fails in a way that
  halts its render.
- **The run is for the other kind of device.** The render node says so before it
  opens the stage. Both ends log it at info. The coordinator node forgets it, and
  counts it neither as refused nor as lost. The render node ignores that
  coordinator node from then on, and waits for the next.

A render node that was asked to leave, or whose device failed, leaves in these
steps:

1. Its feeds hand out no more passes. Its GPUs finish their steps, and the
   threads of its CPU devices give their image tiles back at the end of their
   steps.
2. The last partial film of each product goes.
3. It sends `kBye`, with the cause and the reason. A render node that was asked
   to leave adds its figures of the frame that it was rendering, if any. One
   whose device failed adds the error of the device, and no figures.
4. It waits, 5 s at most, for the coordinator node to close the connection.

The other problems come up before the frame renders. So there is no film to
send, and the render node goes straight to steps 3 and 4. So does one that is
asked to stop before it is accepted. It looks at the request while it waits for
the run and for the acceptance. Opening the stage cannot be interrupted, so a
request that comes meanwhile takes effect as soon as the stage is open.

A frame that syncs ahead and fails is no problem yet: the render node finishes
the frame that it renders, and leaves once the next is announced.

The coordinator node hands out again the passes that no film holds. It warns of
every leave for a problem, with the reason, and the error if there is one. It
logs at info a leave that was asked for, also before the acceptance.

Once the last render node is lost or has left, a run with `--cluster` waits for
another (`RunRequest::cluster`), and says so. A run without it fails.

**A listener that fails** lets no render node connect any more: its sockets
take no connection. A shortage of descriptors or of memory is no such failure,
since the listener waits it out (`src/network/transport/tcp_transport.cc`). The
render nodes that are connected are unharmed. So the accept thread warns of it
once and ends, and the run goes on with the render nodes it has
(`src/coordinator/run/members.h`). Once none of them is left, in the run or
joining, the run fails with `kUnavailable`, also with `--cluster`, which would
otherwise wait for a render node that cannot come.

**A GPU that fails** as it renders does not halt the render while another
device of its render node is left in the run. It sits out the rest of the run
(`include/umbra/device/pipeline/frame_render.h`). The passes in its film since
its last hand-over are lost, with the step that it was rendering. They are the
last passes that the render node held of those image tiles. The render node
says how many it lost in each zone (`kPassesLost`). The coordinator node takes
the finished ones off the progress, and hands the lost passes out again once
no render node holds earlier passes of those image tiles: the film of the
earlier passes folds first. A render node that says it lost passes of the
partial film that it is sending is lost. A render node is lost too when the
passes that it says it lost, added to those of its film, are more than their
count holds. No render node holds as many. Other failures halt the
render, and make the render node leave. Two examples are a GPU that runs out
of memory as it renders, and a CPU device that fails, which is a bug of umbra.

**Losing the coordinator node.** A render node holds its coordinator node lost
when the connection closes. It does so too after more than 5 s without a
message, counted from the run. The coordinator node's heartbeats follow the run,
so they come before the acceptance too. While the stage opens, the render node reads
nothing. So it judges the silence only once the stage is open, and once it has
read what came meanwhile. The run ends for the render node
(`RunEnd::kCoordinatorNodeLost`). Its caller frees the stage and the devices,
and `umbra join` searches for a coordinator node again.

**Display and progress.** Both come from what the coordinator node has. It asks
no render node for anything.

- The display (`include/umbra/coordinator/image/display.h`, which tev
  implements) shows one product at a time: the first of the frame that does not
  hold every pass. The product film changes at every fold. So
  after each fold, the coordinator node copies the image into pixels of the
  display's own (`src/coordinator/run/film_display.h`).
- The line `Rendering <file>` counts the passes folded, and those that the
  devices finished and no film has brought yet
  (`include/umbra/coordinator/run/product_progress.h`). The heartbeats carry
  the second count. So the line moves between two films, and counts each pass
  once. The heartbeats also carry each device's live figures, for the
  progress's device lines. The line begins at the frame's first commit, so
  its time and its passes per second leave out the wait for the render nodes
  to join, and their compiles.

**Figures.** The user wants to know why a frame took as long as it did, and no
process knows that alone. So each render node sends its raw figures of a frame
(`kFigures`, `include/umbra/network/protocol/render_node_figures.h`), and the
coordinator node alone draws conclusions
([ADR 0023](adr/0023-phases-are-timed-and-reported.md),
[ADR 0025](adr/0025-a-run-ends-with-measured-hints.md)). The figures of frame N
go once N is over: when N+1 is announced, or the run ends. So the coordinator
node keeps the figures of the frames that it has announced, and those that a
render node sends again of a frame replace the ones kept. It drops the
figures of any other frame, and the render node stays in the run. What a
render node makes it keep thus has a limit, whatever frames its messages
name. The figures hold:

- the sync of N, which ran while N−1 rendered, and N's commit;
- for each device, whether N fits, its commit with the memory held by kind, and
  its render of each product: its passes, batches, rays, time and waits, and
  the samples it dropped as not finite;
- each device's whole time waiting for work: its waits for a zone or for a
  product's end, and the time from its last product to the next frame;
- the time that the devices waited while a film went out;
- the memory of the process, and the state of its machine over the frame;
- the load of the stage, with the first frame.

The coordinator node adds what it measures itself of each render node:

- the passes and films folded, and the passes returned;
- the bytes received, and the render node's rate;
- its mean T, and the mean cost of its films;
- for how long each device ran slowed down, by heat or by its power cap, as the
  heartbeats say;
- whether the render node was lost or left.

**The report of a frame** (`include/umbra/coordinator/run/frame_report.h`)
comes once the frame is written, and every render node still in the run has
sent its figures. It comes at the latest once the next frame has rendered. After
the last frame, the coordinator node waits at most 5 s for figures. The report
gives:

- a summary, in the log;
- a warning of the samples that the devices dropped, if any;
- the hints, each of which names what slowed the frame down, and what to change
  (`include/umbra/shared/metric/hints.h`);
- the frame's `stats.<frame>.json`, which the app writes from the report
  (`RunRequest::frame_ended`). Its `render_nodes` hold the raw figures of every
  render node, device by device. The entry of a lost render node holds
  `lost: true`, the reason, and what the coordinator node measured. Each
  product's entry holds `lit_pixels`, the pixels of its `color` that hold
  light, and `mean_luminance`, how bright its `color` is on average, which the
  frame's write measures from the film it holds
  (`include/umbra/coordinator/image/lit_pixels.h`). `umbra stats` names among
  the frames to look at a frame black or almost black, one much brighter or
  darker than both its neighbors, one that dropped samples, and one that a
  device sat out
  ([ADR 0102](adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md),
  [ADR 0106](adr/0106-umbra-stats-names-the-frames-that-stand-out-by-rules-with-a-threshold.md)).

**The cluster map** (`include/umbra/coordinator/run/cluster_map.h`) adds the
reports up at the end of the run, in the log at info. For each render node and
each of its devices, it shows the passes rendered, their percentage of the
whole render, the rate and the time waiting for work. The percentages are
rounded together, so that they add up
(`include/umbra/base/quantity/apportion.h`). The debug lines of the `cluster`
component name each join, zone, commit and leave. A zone's line gives the
rate that sized it and the passes left, and a leave's line the passes returned.

## 6. Runtime view

This section follows umbra as it works: which process does what, in which
order, and why in that order. It uses these words:

- A **stage** is a scene as OpenUSD opens it, from one or more files, its
  layers. A **frame** is the stage at one moment, its time code.
- A **render product**, or product, is one image file of a frame.
- A **run** is one `umbra render` over its frames, from the first to the last.
- A **sample pass**, or pass, is one sample of every pixel of a product. A
  product of 64 samples per pixel has 64 passes.
- The **coordinator node** is the process that directs a run. It hands out the
  passes, gathers the results and writes the images. It renders nothing.
- A **render node** is a process that renders passes on the devices of its
  machine: its CPUs and its GPUs. The **host** is the part of umbra that runs
  outside the devices.
- An **image tile** is a small square of pixels of a product, and a **zone** is
  a run of image tiles with consecutive numbers. The coordinator node hands a
  zone to one render node, with every pass left of its image tiles.
- A **partial film** is what a render node sends back: for each pixel, the mean
  of the samples it rendered since the film before, and their count. The
  coordinator node **folds** it into the **product film**, which holds the mean
  of every sample so far.

`GLOSSARY.md` names the file that explains each of them in full. A name such
as `kFrame` is a kind of message between the two processes
(`include/umbra/network/protocol/protocol.h`).

### A render

A render may use one machine or many. umbra has one way to do both: a
coordinator node hands work to render nodes over TCP. So on one machine,
`umbra render` is two processes
([ADR 0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)). It
forks: the operating system makes a second process, the child, as a copy of
the first, the parent. The parent is the coordinator node, and the child is a
render node. They talk over the loopback, the address by which a machine
reaches itself.

`apps/umbra/commands/render.h` owns the start of the two processes. They
start in this order:

```text
 umbra render scene.usda                                     apps/umbra
   read the options; a usage error costs nothing
   listen on the loopback; with --cluster, also on the network,
     and open the mDNS sockets
   open the pipe of the child's stderr, on a terminal
   fork, before any thread, unless --devices asks for none
     │
     ├──────────────────────────────────────┐
     ▼                                      ▼
 parent: the coordinator node           child: a render node
   start oneTBB, the libraries            ignore SIGINT, SIGTERM, SIGTSTP
   read the hardware; refuse a            hide the progress
     --devices that names no device       start oneTBB, the libraries
   read the plan from the stage,          resolve --devices
     without payloads: the settings,      connect to 127.0.0.1
     the products' names, the frames        │
   check the names of the frames' files     │ waits for its welcome
   look at the run directory: empty,        │
     resumable, or refused                  │
   with --cluster: claim the name           │
     and announce it                        │
   create the run directory                 │
   handle the stop signals                  │
   Coordinate: accept render nodes ◄────────┘
```

Payloads are the parts of a stage that a program may leave out until it needs
them. Without them, the plan is quick to read, so a mistake shows before the
load. [Finding the coordinator node](#finding-the-coordinator-node) says how a
cluster's name is announced.

The run then goes on in `run::Coordinate`
(`include/umbra/coordinator/run/coordinator_node.h`) on one side, and
`service::ServeRun` (`include/umbra/network/service/render_node.h`) on the
other. A word in brackets is a phase, a step that umbra times:

```text
 coordinator node                        render node
 open the stage, read the products       (welcomed, waits for the run)
   and the stage identity, close it
 reserve the product films                create the devices
 read the checkpoints, to resume
              ──── kRun ───────────────►  open the stage [load]
                                          compile the GPU programs [compile]
 compare the  ◄─── kReady: identity ────
 identities   ──── kAccepted ──────────►

 for each frame, one after another:
 announce it  ──── kFrame N ───────────►  sync N [sync], if it is its first
              ◄─── kCommitted ──────────  commit N on each device [commit]
                                          sync N+1 meanwhile [sync]
 hand out     ◄─── kZoneRequest ────────  devices render [render]
 the passes   ──── kZone ──────────────►
 fold the     ◄─── kFilmReady ──────────  a partial film, about every T
 film         ──── kFilmSend ──────────►
              ◄─── kFilmHeader, chunks ─
 show the product film (tev)
 every pass of N folded: write N
   [write], while N+1 is announced and
   renders
 report N     ◄─── kFigures of N ───────  once N+1 is announced

 the last frame is written:
              ──── kEnd ───────────────►  the run is over
              ◄─── kFigures of the last
 close the connections                    destroy the devices; the child exits
 delete the checkpoints of finished frames
 log the cluster map and the hints
 withdraw the cluster's name
 close the sockets, reap the child
```

The stage identity holds the digests of the stage's files. It tells whether
two processes opened the same scene
(`include/umbra/shared/stage_identity/stage_identity.h`). T is the film
interval, which the coordinator node chooses for each render node
(`include/umbra/coordinator/run/film_interval.h`).

**Why the fork comes first.** A fork copies the process, but only the thread
that calls it. If another thread holds a lock at that moment, the lock stays
held in the child, where no thread is left to release it. oneTBB, OpenUSD and
CUDA all start threads and take locks as they initialize. So the parent only
reads its options and opens its sockets and its pipe, which start no thread.
Then it forks. Each process starts oneTBB and initializes its libraries for
itself.

**The child.** It runs the render node of `umbra join`
(`apps/umbra/commands/join.h`), with these differences:

- It gets the address of its coordinator node, and searches for none. It
  inherits the options already read, such as `-q` and `UMBRA_LOG`, and closes
  its copies of the parent's sockets.
- It waits up to 24 hours for its welcome, not `kHandshakeTimeout`. The parent
  welcomes it only once it has read the plan, which takes long for a large
  stage. In effect, the child waits as long as its parent lives. If the parent
  ends first, the connection is reset or refused, and the child ends. It
  leaves the reason to the parent's own message.
- It ignores SIGINT, SIGTERM and SIGTSTP. A terminal sends its signals to the
  child as well as to the parent. The coordinator node alone decides whether
  the run suspends or cancels, and tells this render node as it tells any
  other.
- It shows no progress, since the coordinator node shows the run's.
- It ends when its connection closes.

**One writer on the terminal.** The coordinator node draws its progress in
place, over and over. A second process that wrote there would move the cursor
under it. So on a terminal, the child writes through its parent:

```text
 child ── stderr: a pipe ──► thread stderr-relay ──► writer ──► terminal
                             parent's own lines ───────┘
```

- The parent opens the pipe before the fork. Its thread `stderr-relay` starts
  after it, and writes each whole line above the progress lines
  (`apps/umbra/stderr_relay.h`).
- Everything the child writes on stderr takes the pipe, the messages of its
  libraries, the crash report and SIGUSR1's thread stacks included.
- SIGQUIT's thread stacks go to the terminal itself. Ctrl-\ ends the
  coordinator node too, which then relays nothing. The child first waits for
  it to end, for at most five seconds. If the coordinator node still lives, the
  child writes to the pipe after all (`apps/umbra/thread_stacks.h`).
- The child ignores SIGPIPE. Once the coordinator node is gone, what the child
  writes is dropped, and the child still ends on its lost connection.
- As the run ends, the coordinator node waits for the child to end, then
  writes what the pipe still holds.

Off a terminal, and with `-q`, nothing is drawn in place. The child then keeps
the stderr it inherits.

**A child that never joins.** A child may fail before it joins, for example
when it cannot create its devices. A run without a cluster has no other render
node to wait for. So while it has none, in the run or joining, the coordinator
node asks each round whether the child still runs (`RunRequest::awaited`). It
fails the run in two cases:

- The child has ended.
- The child was joining, and was lost: its connection broke, or its whole
  process stopped, and no message came from it for more than 5 s. The parent
  gives the process 10 s to end, then kills it.

A child that is slow to open its stage is neither. A thread of its own sends
its heartbeats, and goes on while the stage opens. For the same reason, a child
that hangs as it opens the stage is not lost: the run waits for it, and the
coordinator node warns that it is still opening the stage.

**`--devices=none,cpu`** and `none,gpu` fork no render node. The coordinator node
then renders only with the render nodes of that kind that join its cluster, so
the value without `--cluster` is a usage error. With a child, the parent reads
the hardware too, after the fork. It shows the devices, and refuses a
`--devices` that names no device of the machine. It loads the GPU module for a
moment to describe the GPUs, also for a run on CPUs, whose hint names those left
idle. The child of a run on CPUs never loads it.

**`--dry-run`** checks a render without rendering it. It initializes the
libraries, then reads the plan and checks the names of the frames' files, as a
render does. It prints one line of JSON on stdout: umbra's version and commit,
the scene, the settings, the settings' directory and the time codes. It listens
on nothing, forks nothing, reads no hardware and creates nothing. It does not
judge the run directory, which is the business of whatever runs the render,
such as penumbra ([ADR
0056](adr/0056-a-tasks-run-directory-decides-its-state.md)). The line only gives
the kind of device of each run directory with a checkpoint in the settings'
directory, which it reads from the header of one. penumbra compares it with the
kind of its job ([ADR
0089](adr/0089-a-penumbra-job-uses-one-kind-of-device.md)). The fields are in
[apps/umbra/README.md](../apps/umbra/README.md#checking-a-render-without-rendering-it).
penumbra refuses the line of another build than its own. The two ship in one
release, so the line is not a format that outlives a build ([Formats that
outlive a build](#formats-that-outlive-a-build)).

#### The frames on a render node

The render node of the fork renders as any render node of a cluster does (see
[A distributed render](#a-distributed-render)). Its session
(`include/umbra/render/frontend/session/session.h`) opens the stage once and
keeps it for the run. Each frame takes four steps:

1. **Sync.** The host reads what the frame needs from the stage. Hydra,
   OpenUSD's interface to renderers, finds the prims that changed. A prim is
   one thing of the scene, such as a mesh or a light. The first frame syncs
   once it is announced. Each later frame syncs while the devices render the
   one before.
2. **Commit.** Once the coordinator node announces the frame, each device
   copies what changed into its own memory (see [A commit](#a-commit)).
3. **Render.** The devices take zones of image tiles from the zones that the
   coordinator node hands out for each product, and
   the render node sends back partial films.
4. **Finish.** Once every device is done, the session keeps the frame's
   figures and drops the rest of the frame.

The first sync builds Hydra's chain from the stage to the render index, its
table of the prims to render. Each later sync applies the edits made to the
stage since the last frame, and moves the chain to the frame's time. So only
what was edited or varies over time syncs again. A prim that depends on others
is marked as changed with them. For example, the render settings sync again
when an attribute of one of their products or vars changes. The session writes
no file.

#### Two readers of the render settings

The coordinator node writes the images, so it has to know the products exactly
as the render nodes do. A render node reads them through Hydra. The
coordinator node has no Hydra, and reads them through OpenUSD's UsdRender
schema, with `bridge::usd`
(`include/umbra/base/bridge/usd/render_settings.h`). If one side left out a
var that the other kept, the films would be read wrongly.

So the rules are in one function, `ProductsOf`
(`include/umbra/shared/product/settings_products.h`), and each side only
describes to it what it read:

```text
 prims ──► Hydra ─────► SettingsDescription ──┐
                                              ├──► ProductsOf ──► products
 prims ──► UsdRender ─► SettingsDescription ──┘
```

`ProductsOf` decides the implicit product, the vars that umbra renders, the
samples per pixel, the data window and every check of a product. A test reads
one stage both ways, at several time codes, and holds the products equal
(`tests/render/frontend/session/render_settings_reader_test.cc`).

Three values need the camera, which only a render node holds: a product's
matrices worldToCamera and worldToNDC, and the pixel aspect ratio of its file.
The coordinator node takes them from the first render node that commits the
frame (`kCommitted`).

#### What a render reports

A user wants to know why a frame took as long as it did. No process knows that
alone. So each render node measures its own work, and the coordinator node
adds what it sees and makes one report.

A phase times itself where it runs, from its start to its end
(`ProgressPhase`, `include/umbra/base/diagnostic/progress.h`), and the app
writes its line on stderr
([ADR 0023](adr/0023-phases-are-timed-and-reported.md)). The figures come from
three places:

- **The render node's session** gives the load, the sync, the commit and the
  renders of the devices
  (`include/umbra/shared/metric/frame_statistics.h`). The sync also has the
  work per type of prim, summed over Hydra's threads
  (`include/umbra/render/frontend/delegate/sync_counter.h`). The render node
  sends the figures of a frame once the frame is over, in `kFigures`, or in
  `kBye` when it was asked to leave.
- **The coordinator node** times each frame's render, from the first
  `kCommitted` of the frame to its last pass folded. It times the write of each
  product. An `IoMeter`
  (`include/umbra/base/machine/io_wait.h`) gives the IO of the write.
- **A `SystemMeter`** (`include/umbra/base/machine/system_figures.h`) gives the
  state of the system over the frame, on the coordinator node and on each
  render node. It holds the major page faults, the memory and CPU limits of
  umbra's cgroup and what they cost, the CPUs umbra may run on, and the
  pressure on memory and CPU. Each comes from a file of the cgroup or from a
  system call, never on a device's thread.

The coordinator node reports a frame once it is written, and every render node
that rendered it has sent its figures or is gone. It waits no longer than the
end of the next frame's render. After the last frame, it waits 5 s at most. The
report (`include/umbra/coordinator/run/frame_report.h`) goes three ways:

- a summary, in the log at info;
- the frame's file, `stats.<frame>.json`, beside its images in the run
  directory (`apps/umbra/stats_report.h`). It is written to a temporary file
  and renamed, so no reader sees half of it. `umbra stats` reads it. A resumed
  run replaces only the files of the frames that it renders again;
- the hints that fired, in the same file under `hints`. The log shows each
  finding once, at the end of the run.

A hint says what held the render back and what to change
([ADR 0025](adr/0025-a-run-ends-with-measured-hints.md)). The rules are one pure
function, from the figures of a frame to its hints
(`include/umbra/shared/metric/hints.h`, which lists them). The coordinator
node applies them to its own machine and to each render node, and a hint on a
render node names it. The rules on memory and CPU limits read the figures of a
`SystemMeter`. The others read these:

| Rule | What it compares |
|---|---|
| `load-io`, `write-io`, `checkpoint-io` | The time a phase was blocked on IO, against its whole time. The kind of the file system says what else must agree: a local disk, a network mount or an other mount (`include/umbra/base/machine/file_system.h`). |
| `network-buffer` | The time the devices waited while a film went out, and the largest buffer each end's kernel allows the connection. |
| `retransmissions` | The TCP segments sent to a render node, and those sent again, from `TCP_INFO` (`Connection::link`). |
| `film-interval` | What the films cost the coordinator node, against its budget. |
| `too-few-passes` | The passes of the frame, against the devices that its render data fit. |
| `device-throttled` | The time that heartbeats said a device was slowed down, against its render time. |
| `idle-gpu` | The kind of device of the run, and the usable GPUs of the coordinator node's machine. |

The time blocked on IO is the larger of two: the kernel's IO pressure of the
cgroup, and a sampled time. The kernel's misses most waits on a FUSE or
virtiofs mount. So each process also samples its own threads, and counts those
asleep in a read, a write or a sync of a file there
(`include/umbra/base/machine/wait_sampler.h`,
[ADR 0076](adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md)).

umbra never changes the system, and runs none of the commands that a hint
suggests. Each hint, with what fires it, is in
[apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#hints-at-the-end-of-a-run).

### Suspending, cancelling and checkpoints

A render may take hours, and a frame is in no file until it is whole. So a run
can stop early in two ways:

- To **suspend** a run is to stop it so that it can go on later. SIGTERM and
  SIGTSTP (Ctrl-Z) ask for it. The same command resumes the run.
- To **cancel** a run is to stop it at once. Two SIGINT (Ctrl-C) within 5 s ask
  for it. Nothing more is written, and every file stays as it was.

A **checkpoint** is the file that a frame goes on from ([ADR
0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)). The coordinator node
writes it, since it holds all that a checkpoint needs, and asks no render node
for anything ([ADR 0035](adr/0035-only-the-render-node-renders.md)).
`include/umbra/coordinator/checkpoint/checkpoint.h` owns the states of a run
and what a checkpoint holds. What the user sends and sees is in
[apps/umbra/README.md](../apps/umbra/README.md#suspending-and-cancelling-a-render).

**From a signal to a decision.** A signal interrupts a thread anywhere, even
while it holds a lock. So its handler may do very little. It only changes an
atomic of the `RunControl`. While frames render, the coordinator node's thread
reads that once per round. A round takes one message from the render nodes, or
rests 1 ms:

```text
 signal handler                       coordinator node, each round
 SIGTERM, SIGTSTP: ask to suspend ─┬─► RunControl ─► suspend, cancel
 SIGINT: count it ─────────────────┘                 or go on
```

- The first request wins. Once the run suspends or cancels, SIGINT, SIGTERM and
  SIGTSTP change nothing. The handler says so on stderr, with `write(2)`.
- SIGQUIT (Ctrl-\) ends umbra at once, at any time.
- The handlers are in place once the run directory exists. A request made while
  the coordinator node still opens the stage waits for the first round.
- The count of SIGINT does not wait. Opening the stage may take minutes, so a
  thread of its own, `cancel watch`, reads the count until the first round
  (`src/coordinator/run/cancel_watch.h`).

**The second Ctrl-C.** One slip must not throw minutes of render on many
machines away. So `CancelConfirmation`
(`include/umbra/coordinator/run/cancel_confirmation.h`) looks at the count of
SIGINT with the coordinator node's clock:

1. A first SIGINT starts a pending cancel of 5 s. A notice counts down, at the
   end of the progress line, on a line of its own while no progress line shows,
   or as one log line off a terminal (`diagnostic::SetProgressNotice`).
2. A second one in that time requests the cancel.
3. Without a second one, the cancel lapses, and the next SIGINT asks anew.

**How a run stops early.** In every case, a write of the frame before that
still goes on ends first, before anything else is written:

| What happens | What the coordinator node does | The run ends |
|---|---|---|
| Suspend | Hands out no more zones, and sends `kStop` to every render node, and to each that joins. Each GPU finishes its step, and each thread of a CPU device its step. Each render node sends its films and leaves (`kBye`), or is lost. One that sends no part of its films for more than 15 s is lost. Once none is left, it writes the checkpoint, and then the images of the passes so far. | exit status 75 |
| Cancel | Gives up the frame in progress and sends `kEnd`. It writes nothing of that frame, and deletes nothing. | exit status 130 |
| The last render node is gone, without a cluster, or after the listener has failed | Writes the checkpoint. | failed, resumable |
| The frame in progress ends on an error: its learning phase fails, or no device has room for it | Writes the checkpoint, with every pass that the frame folded. | failed, resumable |
| A frame cannot be written | Gives up the frame that renders, and writes the checkpoint of the frame that failed. | failed, resumable |

If the last frame of the run is already whole when a stop is asked, the run
completes instead. A run that completes leaves no checkpoint.

**The files of a frame.** A checkpoint says that work is missing, and an image
says that there is something to see. A frame may have both ([ADR
0090](adr/0090-a-frame-can-be-seen-before-it-is-finished.md)):

| The files of the frame | The frame |
|---|---|
| none | has not started |
| `checkpoint.<frame>`, no image | is in progress, with nothing to see |
| `checkpoint.<frame>`, and its images | is in progress, and can be seen |
| the images of all its products, no checkpoint | is finished |

The checkpoint is always on the disk before an unfinished image. So an image
without a checkpoint is never one that lacks passes.

**Stopping at a pass.** `umbra render --to-pass=<N>` stops every frame at pass
N, for a look at the whole sequence. It is `RunRequest::to_pass`. The ledger of
each product hands out no pass from N on, and the frame ends once those before N
are folded. The write of the frame then saves its checkpoint, and writes its
images, with their noise, while the next frame renders. When a product is left with
passes, the run ends with `RunFigures::unfinished` frames and exit status 3. The
images say how many passes they hold, in the attribute `umbra:passes`: the
fewest passes that any pixel holds
(`include/umbra/coordinator/image/product_file.h`). So a later run knows whether
an image is behind its checkpoint, and writes it again if so
(`src/coordinator/run/run_start.h`).

**The periodic checkpoint.** A crash leaves no time to write anything. So the
coordinator node also writes a checkpoint every 15 minutes
(`run::kCheckpointInterval`), while the frame renders:

```text
 coordinator node    … folds │ copy the films │ folds, answers …
 thread "checkpoint"                          │ compress, write │
```

It makes the copy between two folds, so the copy is whole. The render nodes
hear nothing of it (`src/coordinator/run/checkpoints.h`). A crash loses what
rendered since the last checkpoint: about 15 minutes, or a little more when
the checkpoint had to wait.

**When a checkpoint goes.** The checkpoint of a finished frame has no more use
for that frame. But it holds the run's identity, and a run directory with images
and no checkpoint is refused. So it goes once the frame is reported and an unfinished
frame has one, or once the run has completed. A run killed before the report
then writes the frame's stats file when it resumes. The coordinator node writes
the checkpoint of the next frame at once for this, even without a pass.

**What a checkpoint holds.** It holds one frame. For
each product, it holds the product film: the mean and the count of each pixel,
and which passes they are of in each zone (`ZonePasses`,
`include/umbra/shared/film/zone_passes.h`). So a checkpoint says exactly
which passes are left to render. A checkpoint of a run on CPU devices may hold
image tiles that are finished, begun, and not begun. A suspend writes the image
of the passes so far, and an image tile that no film reached is empty in it.

**Every frame is in its images or in a checkpoint.** The next frame already
renders while a frame is written. If the run crashed after a checkpoint of the
next frame, a frame not yet in its files would be nowhere. Two rules prevent
that:

- A periodic checkpoint waits until every product of the frame before is in
  its file, and the disk has that file.
- The other checkpoints wait until that write has ended. A product of the next
  frame whose product film the write still held has no pass then. If the run
  was resumed at that frame, the product has the passes of the checkpoint it
  came from.

A write may also fail, as on a full disk:

1. The write's thread frees a product film only once the product is in its
   file. So the films of the product that failed, and of those after it, are
   still there.
2. The coordinator node finds the failure at its next round, and stops the
   frame that renders. What that frame had rendered is given up.
3. It writes the checkpoint of the frame that failed
   (`FrameWrite::CheckpointOfFailed`, `src/coordinator/run/frame_write.h`). The
   products already written hold there only the passes of the checkpoint that
   the frame went on from, if any, since their films serve the next frame. A
   resumed run renders the rest of them again. It only writes the others.
4. It ends the run with the error of the write, and makes no report of that
   frame.

**The file.** It is an OpenEXR file named `checkpoint.<frame>`, or `checkpoint`
at the default time, in the run directory, written through `bridge::oiio`
(`include/umbra/coordinator/checkpoint/checkpoint_file.h`). The new one is
written beside the last one, flushed to the disk and renamed over it, so there
is always a whole one, also after a loss of power. The images are written the
same way (`include/umbra/base/bridge/oiio/oiio.h`). Every part names the run it
is of:

- umbra's version and commit;
- the scene and the render settings;
- the SHA-1 of every layer of the stage;
- the SHA-1 of the OpenColorIO config, and where it was read from.

It records no texture, since the coordinator node reads none, and no file that
the OpenColorIO config names. So a resumed run does not notice when one of them
has changed.

`RunRequest` and `RunFigures` carry all this between the app and the
coordinator node: `RunRequest::directory` says where,
`RunRequest::checkpoints` how often,
`RunRequest::control` is the `RunControl`, `RunFigures::stopped` says how the
run ended, and `RunFigures::checkpoints` has the figures of the writes.

### Resuming a run

`umbra render` has no option to resume. It looks at what the run directory
holds, and its path follows from what the run renders,
`<root>/<scene>/<settings>/<frames>`. So the same command finds its own
checkpoints and goes on from them
([ADR 0030](adr/0030-a-run-writes-into-its-own-directory.md),
[ADR 0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)). Each
task of a render farm resumes its own run in this way. What the user sees is in
[apps/umbra/README.md](../apps/umbra/README.md#resuming-a-render).

```text
 app: a checkpoint in the run directory ─► RunCheckpoints::start = kResume
 coordinator node:
   read the stage's products and its identity
   each checkpoint:
     ReadCheckpointHeader ─► CheckSameRun ─► FrameOfCheckpoint
     │ a check fails: "the checkpoint cannot be resumed: ..."
     ▼
   each frame: finished, far enough, or to render
   each frame to render that has a checkpoint, in its turn: ReadCheckpoint
   each product of that frame:
     check its file, samples, data window and vars
     PassLedger(samples per pixel, passes held): hands out the others
     ProductFilm::Resume: the checkpoint's film is the current buffer
     the render nodes' films fold into it
```

**The checks.** The samples of a checkpoint are of the scene as it was. Mixed
with samples of another scene, they would give an image of neither. So the
coordinator node compares the identity in every checkpoint with the current
run's, and refuses at the first difference. The identity holds the kind of device
too. It also refuses a checkpoint that
it cannot read. No option overrides that. A refusal is a usage error, which
says to remove the run directory. umbra leaves the directory as it is.
`include/umbra/coordinator/checkpoint/resume.h` owns these checks, and what
they do not see.

**Where the run goes on.** The run looks at the files of every frame
(`src/coordinator/run/run_start.h`). It skips those that are finished. It goes
on with each that has a checkpoint, and renders the others whole, all in the
order of the frames. So the frames that a run renders need not follow each
other, and `kFrame` tells the render nodes which one is next, for them to sync
ahead. The headers are read at the start. The films, which may take gigabytes,
are read when the frame's turn comes. The coordinator node logs the run
directory, the first frame it goes on with, and how many passes of each product
the checkpoint holds.

**Only the missing passes.** The ledger is the coordinator node's record of
where each pass is (`src/coordinator/run/pass_ledger.h`). It starts
with the checkpoint's passes as folded, and hands out the others. A checkpoint
holds a count of passes for each zone (`umbra:zonePasses`). A zone has one
holder at a time, and the passes of a pixel render in order, so the passes of
each image tile are its first ones, up to the count. A resume hands out each
zone's missing passes, those after its count. For a product of 16 passes:

```text
 image tile   0     1     2     3     4     5
 held         16    16    6     6     0     0       the checkpoint: two zones
 handed out   none  none  6–15  6–15  0–15  0–15    two zones at least
```

- After a suspend, the checkpoint often holds every pass of the first image
  tiles, some of the next, and none of the rest.
- A zone handed out ends before an image tile that holds another count. So
  every image tile of a zone goes on from the same pass, and no zone spans a
  pass that the checkpoint holds.

**The same image.** The checkpoint's film counts as one film already folded
(`include/umbra/shared/film/product_film.h`). Each pass reaches the fold
once, so the mean is that of a run that never stopped, up to rounding. A
product that the checkpoint holds whole ends at once, and a product's progress
starts from the passes held. The devices and the render nodes need not be
those of the first run.

### A commit

A device renders from its own memory alone ([ADR
0013](adr/0013-devices-render-from-their-own-memory.md)). A **commit** brings
that memory up to date for a frame. The sync has left what changed in the
**host copies**, the data of each prim in umbra's own types. The render
delegate, umbra's side of Hydra, compares them with its ledger, the record of
what the devices hold. The difference is the **change set**: the prims added,
updated and removed. (This ledger is not the ledger of passes above.)

```text
 render delegate, on the host       each device, on its own host thread
 ────────────────────────────       ───────────────────────────────────
 build the change set, as views
   of the host copies
 update the ledger
 the frame in progress holds the
   change set
      │ the render node commits
      │ the frame
      └──────────────────────────►  apply the ids: drop the removed, check
                                      the updated, add the new
                                    copy what changed into its own memory
                                    keep, refit or rebuild each BLAS
                                    rebuild the TLAS
                                    count its figures
 free the host copies  ◄──────────  the last device ends the phase
```

A BLAS is the structure that finds what a ray hits in one mesh. The TLAS is the
one over the whole scene (`include/umbra/device/memory/accel_update.h`).

**When.** The render node commits a frame once the frame before is finished and
its coordinator node has announced this one ([ADR
0036](adr/0036-frames-render-one-after-another.md)). Until then, the frame in
progress keeps the change set from the devices.

**Who frees the host copies.** The change set does not copy the prims' data. It
points into the host copies. So they have to live until every device has
committed, and to be free before the next sync writes over them. The object of
the frame in progress takes care of both
(`src/render/frontend/session/frames_in_progress.h`):

- Most often, the last device to commit frees them, on its own thread.
- A device may never commit, when the frame is not handed to the devices, its
  commit fails, or the render halts. The frame then frees them as the next
  frame begins, once no device can still read them.

**A device without enough memory.** It sits out this frame and the rest of the
run, and the other devices render on
(`include/umbra/device/pipeline/frame_render.h`).

**The figures.** Each device counts its own commit
(`include/umbra/shared/metric/commit_figures.h`): the bytes that it holds and
copied, the structures kept, refitted and rebuilt, the instances of the TLAS,
and the time of each part. The last device to commit gathers them into the
frame's statistics. The info line of the commit ends with the bytes held,
summed over the devices. The debug log has one line per device.

How a device counts its memory depends on its kind:

- A CPU device has its acceleration structures from Embree. Embree reports each
  allocation to umbra's memory monitor, but not for which device. The monitor
  runs on the thread that allocates, so it charges the device whose arena, its
  group of oneTBB threads, that thread is in. Once a device is gone, nothing is
  charged to it, even when a thread is still in its arena
  (`src/device/cpu/embree_memory.h`).
- A GPU device counts every buffer that umbra allocates on it. Its code is a
  module built apart, and the figures cross to umbra as plain data
  (`include/umbra/device/gpu/module_abi.h`).

### Sample passes from one counter

Several devices render one product together, and some are much faster than
others. If each got the same share, the fast ones would stand still at the
end. A fair split would need their speeds beforehand, and those change with the
scene. So nobody splits the work beforehand. The devices take zones of the
image with their passes from one counter, and a faster device comes back more
often
([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md),
`include/umbra/shared/pass/image_tile_counter.h`):

```text
 coordinator node: each product's ledger hands out zones of its image tiles

 render node: the product's counter, fed by the zones (ZoneFeed)
 gpu0 ── take a zone ─► render it into its device film ─► take a zone ─► …
 gpu1 ── take a zone ─► render it into its device film ─► …
 gpu2 ── take a zone ─► render it into its device film ─► …
              │ a partial film is due, or a device waits for passes:
              │ each device hands its device film over after its step,
              ▼ and starts again from zero passes
 partial film: the device films merged, each pixel weighted by its count
              │
              ▼
 coordinator node: folds it into the product film
```

- Pass s draws sample s of each pixel. So a pass computes the same on any
  device and on any render node.
- A device film holds the mean of the samples that its device rendered, and
  each pixel's count of them. The merge and the fold weigh each pixel by its
  counts. So the result is the mean of every sample of the pixel.
- Who renders which passes changes from run to run, and so does the rounding
  of the means. The image is the same up to that rounding.

**Zones on CPU devices.** A CPU device takes a zone of the image with every
pass left of it. Each thread takes an image tile of
the zone, renders its passes in steps of 16, and then takes the next image
tile, so an image tile's textures stay in the caches across its passes
([ADR 0094](adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md),
`src/device/cpu/zone_render.h`):

```text
 coordinator node: the zones of the image, sized by each render node's rate

 render node: zone 0 ─► cpu0 ─► thread a: image tile 0, passes 0–16, 16–32, …
                               thread b: image tile 1, passes 0–16, …
              zone 1 ─► cpu0 ─► the threads that end their image tiles
                 │ a partial film is due: every thread pauses at the end of its
                 ▼ step, and the device hands its film over
 partial film: the passes of each image tile, by zone
```

The device's own thread takes the zones, and may wait for one; the threads
of the arena never do. A thread that finds no image tile left ends, and the
device starts another as soon as a zone comes. The display fills along the
image tile order, zone by zone.

**Zones on GPUs.** A GPU takes zones of at most 256 image tiles, and renders every
pixel of a zone at once, in steps of 16 passes. A step's samples fill the
GPU's paths: 256 image tiles of 256 pixels, 16 times, are 2²⁰ samples, one
wave. The host queues a step's launches and waits for them once. Between two
steps it may hand the film over, or stop
(`src/device/gpu/zone_steps.h`):

```text
 render node: zone 0 ─► gpu0: passes 0–16 ─► 16–32 ─► … ─► zone 2 ─► …
              zone 1 ─► gpu1: passes 0–16 ─► 16–32 ─► …
                 │ a partial film is due: the GPU ends its step, hands its
                 ▼ film over, and sets it to zero
 partial film: the passes of each zone
```

A GPU keeps its film from zone to zone. Each pixel's count says how many
samples its mean holds, so the zones of one film may hold different counts of
passes. A GPU that fails tells the counter how many passes it lost in each
zone, those of its film and of its step, and another GPU renders them. The GPU's thread finds the
pixel of each sample in a table of the zone's image tiles, which the host
numbers once per product (`src/device/gpu/backend/zone_pixels.h`).

**The share of a device.** A CPU device takes its share by rate of the work
at hand (`include/umbra/shared/pass/share_by_rate.h`,
`include/umbra/shared/pass/zone_size.h`). The faster device takes more, the
slower takes less, and each takes one image tile at least. The devices show
each other their times through atomics, without a lock
(`include/umbra/shared/pass/takers.h`).

**From product to product.** The time at the end of a product in which devices
wait for the last zones is its tail. To use it, each device goes on by
itself. Each product has its own counter, and each device its own film of it:

```text
 cpu0 ── product 0 ─────────┐── product 1 ──────────────────┐── product 2 ── …
 cpu1 ── product 0 ───────────────┐── product 1 ─────────────────┐── …
                                  └─► host: product 0's last partial film
                                      goes, while the devices render
                                      product 1
```

- A device goes through the products in order. It leaves a product whose feed
  is empty for one whose feed holds passes.
- An empty feed is not the end of its product. Another render node may be lost,
  and its passes may come here. The device then goes back to render them. An
  empty zone says that the product has every pass, and ends the feed for good.
- The render node finishes the products in order, each once every device has
  left it for good. The product's last partial film then goes.
- A product's render phase runs from the first device that reaches it to the
  last that leaves it. Its progress line shows once the products before it are
  finished, so one line is drawn at a time.

**When a device fails**, its render node halts, unless the device can sit out.
To halt, the counter of every product not finished stops, each device finishes
its step, and none starts another product or commits another frame. The error
names the device.

A GPU that fails as it renders sits out the rest of the run instead ([ADR
0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)). It
tells its counter how many passes it lost in each zone: those of its film
since its last hand-over, and those of its step, the last ones of those image
tiles. They go back to the coordinator node, which hands them out again once
no render node holds earlier passes of those image tiles (`kPassesLost`). The GPU commits no later frame. It halts
the render as any other device does in these cases:

- it ran out of memory as it rendered;
- its counter has no feed that takes passes back;
- no other device of its render node renders the frame. The GPU decides once
  every device's commit of the frame is counted, since a device still in its
  commit may yet run out of memory;
- the render is halted already.

**From frame to frame.** Products overlap on the devices, and frames do not
([ADR 0036](adr/0036-frames-render-one-after-another.md)):

```text
 host ── sync N+1 ───────────────┐            ┌─ sync N+2 ─ …
 cpu0 ── N: product 0 ── product 1 ─┐ commit N+1 ── N+1: product 0 ── …
 cpu1 ── N: product 0 ── product 1 ─┘ commit N+1 ── N+1: …
```

Passes of frame N may come back to be rendered again. A device that had gone on
to N+1 would no longer hold the data for them. So the render node commits N+1
only once N is finished and N+1 is announced, and no device ever holds two
frames. The host syncs N+1 meanwhile, so the devices do not wait for the sync.

The frame pipeline (`FramePipeline`,
`include/umbra/device/pipeline/frame_render.h`) takes the devices through the
products and the frames. It has one host thread per device, which lasts for the
run. Each frame in progress owns its passes, films and render buffers, and
destroys them once it is finished
(`src/render/frontend/session/frames_in_progress.h`).

### A distributed render

Rendering an image may take one machine hours. Several machines finish it
sooner when each renders some of its samples. But they share no memory, so
something has to say who renders what, and add the results up.

umbra gives that work to one process, the **coordinator node**, which renders
nothing itself. The others, the **render nodes**, render. Together they are a
**cluster**. It works the same on one machine and on several:

- `umbra render` is the coordinator node. It also forks a render node of its
  own, unless `--devices` asks for none.
- With `--cluster=<name>`, every `umbra join --cluster=<name>` that finds it
  joins the run too, at any time.

The two exchange few things:

- **The scene** does not cross the network. The coordinator node sends its
  path, and each render node opens the files itself. An open scene is a
  **stage**. Its **stage identity** tells whether both ends opened the same
  scene.
- **The work** is cut into sample passes. A **sample pass** is one sample of
  every pixel of a product, one image file of a frame. A **zone** is a run of
  image tiles, small squares of pixels, with every pass left of them.
- **The results** come back as partial films. A **partial film** is the mean,
  for each pixel, of the passes that a render node rendered since its last
  one. A render node sends one about every **T**, its film interval.

```text
 coordinator node                        render node
 umbra render --cluster=studio           umbra join --cluster=studio
 ─────────────────────────────           ───────────────────────────
 connecting
   listen on TCP; announce studio        search for studio by mDNS
                                  ◄────  connect; hello: build, host
   check the build
   welcome: build, number 1, 2 …  ────►  check the build
   challenge: nonce Nc            ────►
                                  ◄────  answer: nonce Nr, proof
   check the proof
   verdict: accepted, proof       ────►  check the proof
                                         create the devices
 joining
   kRun: scene, settings, kind    ────►  compare the kind of device
     of device, image tile order,        open the stage
     frames
                                  ◄────  kReady: devices, stage identity
   compare the identities
   kAccepted, or kRefused: why    ────►
 each frame N
   kFrame: the products of N      ────►  commit N on each device;
                                           sync N+1 meanwhile
                                  ◄────  kCommitted: the devices that fit
   a guided frame, with the own
   render node only:
   kLearn: round 0, the cameras   ────►  trace the small images
                                  ◄────  kSmallImage … : with a display
                                  ◄────  kSamples … : light samples
   train; kField … ; kLearn: 1    ────►  trace again, guided
                                  ◄────  kSamples …
   … up to the last round
   train; kField … to every
     render node                  ────►  hold the field
                                  ◄────  kZoneRequest: more passes
   kZone: a zone, and T           ────►  render them
                                  ◄────  kFilmReady: a partial film is due
   kFilmSend, once the product
     film is free                 ────►
                                  ◄────  kFilmHeader, kFilmChunk …
   fold the film; choose T again
   kFrame: the products of N+1    ────►  commit N+1; sync N+2
   write N                        ◄────  kFigures: what N took
 the end
   kEnd, after the last frame     ────►
                                  ◄────  kFigures: of the last frame
   close the connection           ────►  free the stage and the devices;
                                           search for the next one

 both ways, from kRun on: kHeartbeat, every second
```

A name such as `kRun` is a kind of message. The exchange from
`kZoneRequest` to `kFilmChunk` repeats until the frame has every pass.

**A guided frame** starts with a learning phase
(`include/umbra/shared/pass/learning.h`). A frame is guided when the render
settings of its stage author `umbra:pathGuiding = true`. The render node that
`umbra render` forks joins marked as the coordinator node's own
(`NodeOrigin::kForked`), and it alone traces. A run that forked none, with
`--devices=none,cpu` or `none,gpu`, fails for a stage with a guided frame, as
soon as the coordinator node has read the render settings. The coordinator
node holds every zone request of the frame
until the field has gone out, so every pass renders with the same field. It
trains the field on a thread of its own (`src/coordinator/run/frame_learning.h`,
through the Open PGL bridge), and needs no scene for it. Samples and fields
cross in chunks of 256 KiB, so a slow link sees signs of life
(`include/umbra/network/protocol/chunks.h`). In a run with a
display, the own render node also sends each camera's small image after each
round, and the coordinator node shows it, enlarged, in the pixels that no
partial film has reached yet (`src/coordinator/run/film_display.h`). It goes
into no film. A render node that joins later gets the field after the frame's
announcement. A round's light samples have a limit, those that its passes
make. A round traces 4 passes of each small image, with one path per pixel in
each pass, and a path keeps at most 8 samples. A round that sends more loses
the own render node, which fails the learning phase. A failed learning
phase ends the run; a suspend or a cancel stops it as it stops a frame.
`include/umbra/network/protocol/protocol.h` owns the messages. [Level 2: a
coordinator node and its render
nodes](#level-2-a-coordinator-node-and-its-render-nodes) tells what each side
does with them: the identity check, the zones, the films and their fold,
losses and leaving, and the figures.

**The cluster token.** Any machine that reaches the coordinator node can open
a connection to it. A stranger could send back wrong pixels, or play the
coordinator node. So the machines of a cluster may hold a secret, the cluster
token
([ADR 0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)).
Each end proves to the other that it holds the token, before the run crosses:

1. Each end draws a **nonce**, 32 random bytes for this one connection, and
   sends it to the other.
2. Each end answers with the HMAC-SHA-256, keyed with the token, of a label
   that says which end it is and of both nonces. The render node's covers its
   hello too. Only a holder of the token can compute it.
3. Each end computes the other's proof itself, and compares the two in
   constant time.

So the token never crosses the network, and a proof recorded on one
connection is wrong on the next. When only one end holds a token, or a proof
is wrong, both ends refuse, and each says why. When neither holds one, the
cluster is open to any machine. `umbra render --cluster` and `umbra join` warn
of it as they start.

The token comes from `UMBRA_CLUSTER_TOKEN`, or from the file of
`--cluster-token-file`, which only its owner may access. `umbra render` reads
it before its fork, so its render node holds it too.

The token proves who connects, and no more. The traffic after the handshake
is not encrypted, and no message of it is authenticated. So a cluster on an
untrusted network runs inside a private network or a VPN.
`include/umbra/network/transport/token.h` owns the exchange, and
[apps/umbra/README.md](../apps/umbra/README.md#clusters) tells how a cluster is
set up and what its commands print.

**The life of a render node.** `umbra join` (`apps/umbra/commands/join.h`)
serves one coordinator node after another, until SIGINT or SIGTERM. For each,
it takes these steps:

1. It finds the coordinator node ([Finding the coordinator
   node](#finding-the-coordinator-node)) and connects to it.
2. It creates its devices.
3. It serves the run (`include/umbra/network/service/render_node.h`). It opens
   the stage through the render delegate (`apps/umbra/node_stage.h`), and
   renders the frames that the coordinator node announces.
4. It frees the stage and the devices, and with them the run's render data.
5. It searches again. It does so whether the run ended, the render node left
   it, was refused, had the other kind of device or was unable to go on, or the
   coordinator node was lost.

SIGINT or SIGTERM during a run asks the render node to leave cleanly. Its
devices finish the step that each renders, its partial films go out, and it
says that it leaves, with its figures (`kBye`). Then it exits. The coordinator
node hands out again the passes that no film held. A render node that is not
accepted yet has rendered nothing, and only says that it leaves. If its stage is
opening, it does so once the stage is open. A second signal ends the render node
at once.

### Denoising the frames

A render leaves some noise in each frame. `umbra denoise` takes it out of the
frames on disk, after the render, so that a frame can be denoised again without
rendering it again
([ADR 0100](adr/0100-umbra-denoise-denoises-the-frames-on-disk.md)). The result
goes into the frame's own file, as the layer `umbraDenoise`.

A run never denoises: it writes each frame with its noise, `--to-pass` too.
Two rules of the run serve the denoise, and both hold as the run starts
(`include/umbra/coordinator/run/products.h`):

- A product that has the color and lacks the albedo or the normal renders,
  with a warning that `umbra denoise` cannot denoise it.
- A render var whose name starts with `umbra` and an uppercase letter fails the
  run (`IsReservedVarName` in `include/umbra/shared/product/render_vars.h`).
  umbra keeps such names for the layers that it adds, so that a run's layer
  never takes the place of `umbraDenoise`.

```text
umbra denoise scene.usda

 step                                                    module
 ─────────────────────────────────────────────────────   ─────────────────
 plan
   read the render settings and the products' vars       render/frontend/
     from the stage's layers                               session
   refuse a name of --exclude-product that names no      denoise
     product, and a product with a color var and
     without a var of the albedo or the normal; the
     dry run prints its line here, and stops
   list every run directory of                           coordinator/
     <root>/<scene>/<settings>; refuse if there is         directory
     none
   leave out the products of --exclude-product, and      denoise
     those without a color var
   for each other product: gather its frames from        coordinator/
     every run directory, with or without a frame          directory
     token; refuse a frame that two of them hold;
     count those that a run directory lacks
   for each frame within --frames: read its header;      denoise,
     note a lack of the color, the albedo or the           bridge::oiio
     normal; skip it if it has umbraDenoise, unless
     --overwrite; note whether its run holds its
     checkpoint
   refuse the products whose frames lack a layer         denoise
   refuse the products whose frames would hold the       denoise
     layer of both kinds of device
 find the devices of --devices: the CPU, or GPUs         apps/umbra
 for named CPU nodes, keep every thread on their CPUs    base/machine
 make a denoiser on the CPU, or one on each GPU          denoise
 for each frame, each denoiser taking the next one,
   until a stop is requested
   note which file it is: its inode, size and times;     denoise
     count it as not found if it is gone
   read the color, the albedo and the normal             bridge::oiio
   [denoising] denoise them                              denoise
   read the whole file, add umbraDenoise and             bridge::oiio
     umbra:denoiseDevice, write <file>.tmp
   if the file is still the one read, rename the         denoise,
     temporary file over it; else drop it, and count       bridge::oiio
     the frame as changed
 log the summary line                                    apps/umbra
 join the frames into stats.denoise.json, in             denoise
   <root>/<scene>/<settings>: read it, replace the
   entries of the frames denoised, drop those of the
   frames that changed or were gone, write
   stats.denoise.json.<pid>.tmp, and rename it over
   the file if the file still holds what was read;
   else read and join again
```

What the plan refuses is a usage error, and nothing is written, as is a
`--devices` that the machine lacks. A failure midway is a failure: the frames
denoised by then keep their layer.

- **The file is the frame's own.** Every channel and attribute of the old file
  keeps its value and its format. A half is read as a float with the same
  value, and written back as the same half.
- **A file that changed.** A resumed render may write a frame again while the
  command denoises it. The check before the rename finds a new inode, size or
  time, and the command keeps the new file. The check is not atomic.
- **The figures join.** Each command keeps the entries of the frames that it
  did not take, so `stats.denoise.json` covers every frame denoised, whichever
  command denoised it. There is no lock file, which a command that died would
  leave behind on a network disk. Two commands that end in the same instant
  may lose the figures of one, never an image.
- **One frame at a time.** Each denoiser denoises one frame at a time, with
  the denoiser of the module (`include/umbra/denoise/denoiser.h`): on the CPU,
  on the threads of oneTBB, or on a GPU of its own.
- **A dry run.** `--dry-run` makes the checks that need no frame, up to the
  refusal of the products' vars, and prints the build, the scene, the settings
  and their directory as one line of JSON, for a render farm to check a job
  before it queues it.
- **SIGTERM and SIGINT.** As for an encode, a thread that watches the flag of
  the handler stops the token of the denoise (`apps/umbra/stop_signals.h`). The
  denoisers finish the frames in progress, write them and take no other; the
  command joins the figures of the frames denoised into `stats.denoise.json`,
  and umbra exits with 75. The same command goes on, since it skips the frames that have
  `umbraDenoise`. A second signal changes nothing, and only Ctrl-\ ends umbra
  at once.

The bracketed step is a phase of the progress, `Denoising <file> (3 of 24)`,
which names the frame's place among the frames to denoise.
`include/umbra/denoise/denoise_plan.h` owns which frames are denoised, and
`include/umbra/denoise/denoise.h` how a frame's file is written, and
`include/umbra/denoise/denoise_stats.h` owns `stats.denoise.json`.
[apps/umbra/README.md](../apps/umbra/README.md#denoising-the-frames) gives the
command's options and every reason to refuse.

### Encoding a movie

A render leaves one image file per frame, in the run directories of the runs
that rendered them. Nobody can play those. `umbra encode` joins the frames of
each render product into one movie, without rendering anything again
([ADR 0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)). A movie is
an MP4 file, compressed with the video codec AV1. Its colors are HDR10, a
format for screens that show very bright light. PQ is the curve by which HDR10
stores brightness.

An encode takes long, so the command first checks what the headers of the
files can tell:

```text
umbra encode scene.usda

 step                                                    module
 ─────────────────────────────────────────────────────   ─────────────────
 plan
   read the render settings and the products' names      render/frontend/
     from the stage's layers                               session
   for each product with a frame token in its name:      movie
     name its movie, and find its color var
   refuse if any movie exists, unless --overwrite,       movie
     and name each; --dry-run prints the movies
     and ends here
   list the run directories of frames in                 coordinator/
     <root>/<scene>/<settings>; refuse if there is         directory
     none
   for each product: gather its frames from every        coordinator/
     run directory; refuse a frame that two of them        directory
     hold, and a directory that lacks a frame its
     name gives
   for each movie, unless --layer names the layer:       movie,
     read the header of every frame; show                  bridge::oiio
     umbraDenoise when all have it, the color var
     when none has, and refuse the product when
     some have it, listing those without it
   warn of the frames that have a checkpoint, and of     apps/umbra
     each movie that shows the color with its noise
   for each movie: read the header of every frame;       movie,
     refuse frames that differ in rate, display            bridge::oiio
     window or pixel shape, have an odd size, lack
     the layer or its channels R, G and B, or are
     not evenly spaced
 encode each movie
   [measuring] for each frame: read its layer into       movie,
     the display window, convert it to PQ, and             bridge::oiio,
     measure its light                                     bridge::ocio
   open <movie>.mp4.tmp with MaxCLL and MaxFALL          bridge::ffmpeg
   [encoding] for each frame: read and convert it        movie, and the
     again, into Y′CbCr 4:2:0, and append it               three bridges
   finish the movie, and rename it <movie>.mp4           bridge::ffmpeg
   log the movie's summary line                          apps/umbra
 write stats.encode.json, the figures of the movies      movie
   written, into <root>/<scene>/<settings>; after a
   failure or a stop, of the movies before it
```

What the plan refuses is a usage error. It costs no more than a read of the
headers, and nothing is encoded. A layer without the channels R, G and B, such
as a depth, is refused here too.

- **One name per movie.** A movie has the same name whether its frames are
  finished or not, so each try of one encode on a render farm writes the same
  file. A movie that exists is refused unless `--overwrite` is given. With it,
  the new movie replaces the old one once it is complete.
- **A dry run.** `--dry-run` makes the checks that need no frame, the plan up
  to the refusal of a movie that exists, and prints the movies as one line of
  JSON, for a render farm to check a job before it queues it.
- **SIGTERM and SIGINT.** The handler sets a flag, and a thread that watches
  it, started before the plan, stops the token of the encode
  (`apps/umbra/stop_signals.h`). The plan ends after its step in progress, and
  an encode before its next frame. The movie in progress loses its temporary
  file, the complete ones stay, and umbra exits with 75. A second signal
  changes nothing, and only Ctrl-\ ends umbra at once.

- **Converting.** A frame holds the light of the scene, which has no upper
  limit. A screen has one. OpenColorIO's ACES 2.0 HDR view maps the first to
  the second, at most 1000 cd/m².
- **Two passes.** The movie tells the player two numbers: how bright its
  brightest pixel is (MaxCLL), and the highest average brightness of a picture
  (MaxFALL). Both stand before the first picture, and are known only once every
  picture is converted. So umbra goes over the frames twice. It reads each
  frame twice rather than keep the converted pictures, so a long movie needs
  the memory of one picture.
- **The rate.** The movie shows `framesPerSecond` / spacing pictures per
  second. `framesPerSecond` counts the stage's time codes per second, and the
  spacing is the number of time codes between two files. Both are exact
  fractions. The command refuses a sequence with missing frames. It names the
  first that a run directory lacks, and lists those between two directories.
- **The encoder.** libaom, the AV1 encoder, uses every hardware thread. Its
  quality and its speed are the same for every movie.

The two bracketed steps are phases of the progress, `Measuring <movie>` and
`Encoding <movie>` ([ADR 0023](adr/0023-phases-are-timed-and-reported.md)).
`include/umbra/movie/encode.h` owns what a movie is and how it is encoded, and
`include/umbra/coordinator/directory/product_frames.h` how the frames are
gathered, and `include/umbra/movie/movie_plan.h` how a movie is named.
`include/umbra/movie/encode_stats.h` owns `stats.encode.json`, which `umbra
stats` shows after the frames.
[apps/umbra/README.md](../apps/umbra/README.md#making-a-movie) gives the
command's options and every reason to refuse.

### Finding the coordinator node

A render node starts with the name of its cluster. To connect, it needs the
coordinator node's address and port. Nobody wants to type them on every
machine, and the port may change from run to run.

**Discovery** finds them from the name. It uses mDNS, multicast DNS, whose
messages reach every machine of the local network, so no server keeps a list.
The coordinator node announces its cluster. A render node hears the
announcement, or asks for it when it starts later
([ADR 0024](adr/0024-workers-find-their-coordinator-by-mdns.md)):

```text
 coordinator node                        render node
 umbra render --cluster=studio           umbra join --cluster=studio
 ─────────────────────────────           ───────────────────────────
 listen on a TCP port, open the          open the mDNS sockets
   mDNS sockets
 probe for the name: ask 3 times,        ask for _umbra._tcp.local after
   250 ms apart, who has                   20-120 ms, then 1, 2, 4 s …
   studio._umbra._tcp.local                1 h later
   an answer: refuse to start, and
   name the machine that has it
 announce it twice, 1 s apart     ────►  found: the port and the host of
   (PTR, SRV, TXT, A)                      the SRV record, at the address
                                           that the message came from
 answer whoever asks, from a             ask again at 80-95% of the SRV
   thread of its own                       record's TTL, 120 s
 the run ends: goodbye, TTL 0     ────►  withdrawn: search for the next
```

A **TTL** is how long a listener may believe a record. A coordinator node that
crashes says no goodbye, and the render node forgets it when the TTL runs out.

The module `network/discovery` holds both halves. Each half is a state
machine and a driver. The state machine takes the time and the messages heard
as arguments, and says what to send and when. So a test plays hours in an
instant. The driver runs it over the sockets of `bridge::mdns`:

| Side | State machine | Driver |
|---|---|---|
| Coordinator node | `Responder` (`responder.h`) | `Announcer` (`announcer.h`) |
| Render node | `Browser` (`browser.h`) | `Finder` (`finder.h`) |

**Claiming the name.** Two coordinator nodes of one name would split the
render nodes between them. So the coordinator node probes for the name first,
as RFC 6762 describes. It does so on the main thread, before `Coordinate`
opens the stage, so a taken name stops it early. When two probe at once, both
compare their records, and agree on the winner. The loser waits a second,
probes again and draws the winner's answer.

Once the name is its own, the announcer's thread announces and answers while
the frames render. The goodbye goes out as the announcer is destroyed, whether
the render succeeded or not.

**When to connect.** The finder runs on the render node's main thread, between
runs. It hands back a coordinator node once one is known and its wait is over:

- It hands back a new coordinator node at once.
- After a failed try, it waits 1 s, then 2 s, 4 s and so on, up to 30 s. It
  listens on meanwhile. A try fails when the connection does. It also fails when
  the render node joins and is then unable to go on with the run, for example
  because its stage does not open. A connection that succeeds does not take the
  wait back to 1 s.
- After a run that ends in any other way, it waits 1 s. A coordinator node that
  ended its run says goodbye in that time, and is not tried in vain. The waits
  after a failed try then start again.
- It leaves alone a coordinator node that refused the render node, until that
  one withdraws or expires, or another takes its place.

**Who refuses.** Finding a coordinator node is not joining it. No program
reads the build in the TXT record, which is for people. So the render node
tries every coordinator node of its cluster that it finds. The coordinator
node refuses the render node, and each end says why, in three cases:

- The two are of different builds. The handshake finds it, and each end names
  both builds ([ADR 0031](adr/0031-a-cluster-runs-one-build-of-umbra.md),
  [ADR 0057](adr/0057-the-protocol-has-no-version-of-its-own.md)).
- They do not hold the same cluster token. The handshake finds that too.
- Their stages differ. That shows once the render node has opened its own.

The render node warns once per refusal, since the finder does not offer that
coordinator node again.

**The loopback.** A machine reaches itself at 127.0.0.1, its loopback. The
coordinator node always listens there
(`include/umbra/network/transport/tcp_transport.h`):

| Options | The coordinator node listens on |
|---|---|
| none | the loopback alone, at a port the system chooses, for the render node of its fork |
| `--cluster` | every address, the loopback included |
| `--cluster --interface` | the interface's address, and the loopback at the same port, on a second socket |

With `--cluster`, `--port` names the port, or else the system chooses it. A
render node that finds the coordinator node at an address of its own machine
connects to 127.0.0.1 instead. So a render node beside its coordinator node
always reaches it over the loopback, whether it was forked or started by hand
([ADR 0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).

### The farm's engine

A cluster shares one render between machines. A **render farm** shares a queue
of renders between machines, each of which renders its own frames. penumbra is
umbra's render farm manager
([ADR 0054](adr/0054-penumbra-is-umbras-render-farm-manager.md)). These are its
parts and its words:

- The **engine** is the one process that knows the whole farm.
- A **host** is a machine that renders. Its **agent** asks the engine for work
  over HTTP. The engine never connects to a host
  ([ADR 0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)).
- A **job** is the render of a scene's frames. It is split into **tasks**, each
  a range of frames with a run directory of its own. A **denoise job** has one
  task, which runs `umbra denoise` on the frames on disk
  ([ADR 0104](adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md)).
- A job may **follow** another job, by its number. Its tasks wait until that
  job completed.
- An **invocation** is one run of umbra for a task, on one host.
- A job has one **kind of device**, CPU or GPU, for all its invocations
  ([ADR 0089](adr/0089-a-penumbra-job-uses-one-kind-of-device.md)).

```text
 client                 engine                    agent of a host
 ──────                 ──────                    ───────────────
 POST /jobs     ────►   queue the job's tasks
                                          ◄────   introduce: host, version
                        H, F, grace,      ────►
                          the mounts,
                          the image
                                          ◄────   take
                        the first queued  ────►   start umbra
                          task it can
                          render: kind,
                          arguments, image
                                          ◄────   heartbeat, every H:
                        keep the output             new output, the GPUs
                        stop it? images   ────►   stop umbra, if told to
                          in use, the
                          invocation that
                          it counts here
                                          ◄────   report: exit status,
                        decide the task's           or the host's fault
                          state
                        acknowledge       ────►   remove the container

 every second, the engine sweeps:
   a host silent for more than L   its task is lost, and queued again
   a job finished for longer       forgotten, with its events and output
     than the retention period
```

H is the heartbeat period, the time between two steps of an agent. F is how
long an agent goes on without the engine, and L how long the engine waits for
a silent host. The grace period is the time that umbra gets to stop. [A host's
agent](#a-hosts-agent) tells why the four belong together. The retention
period is 7 days by default.

**The queue.** The queue is first in, first out, with no priorities and no
preemption. A host that asks gets the first queued task by four keys:

1. A host with a GPU that umbra can use takes the tasks of GPU jobs first. A
   host without one takes none of them.
2. The oldest job comes first.
3. Within a job, a task whose render was cut short comes first: it was
   suspended, it was lost, or its host had a fault.
4. Then the tasks go in the order of the job's frames.

A host gets nothing while it is disabled, quarantined, lacks a mount of the
farm or runs a task already. No host takes a task of a job that follows a job
that has not finished. A GPU job never moves to CPUs. While no enabled
host has a GPU, its view says that it waits for one.

**What becomes of a task.** The exit status of umbra decides
(`apps/penumbra/penumbra/exit_status.py`). The task of a denoise job and that
of an encode job differ in one status: 130 counts as 1. An encode task gives
`--overwrite` from its second invocation on, so that it encodes every movie
again.

```text
            take
   queued ───────► running ──┬── 0 ───────────────────────► completed
     ▲                       ├── 2, a usage error ────────► failed
     │                       ├── 130, cancelled ──────────► cancelled
     │                       ├── 1, a signal, any other:
     │                       │     no retry left ─────────► failed
     ├── to its own place ───┤     a retry left (2 by default)
     └── first of its job ───┴── 75, suspended; lost; or the host at fault
```

- **A fault of the host** is an image that it could not pull, a container
  that it could not start, or a container that was running when the host went
  down. A lost task and a fault count as no retry. After K faults in a row, 3
  by default, the engine **quarantines** the host. It then takes no task until
  a person enables it.
- **A stop** takes the queued tasks of a job out of the queue, and marks its
  running ones. An agent learns of the mark in the answer to its next
  heartbeat. It suspends umbra with SIGTERM, and podman sends SIGKILL if umbra
  still runs after the grace period. The task is then stopped, however its
  invocation ended, unless umbra had exited with 0, which completes it.

**The state of a job** follows from its tasks. The first rule that holds
decides:

1. It is running while a task runs.
2. It is queued while a task waits.
3. It is completed when every task completed.
4. It has failed when a task failed or was cancelled.
5. It is stopped otherwise.

A job is finished once no task of it is queued or running. The engine forgets
finished jobs only.

**A job that follows another.** As a job finishes, it decides the jobs that
follow it. When it completed, their tasks may be taken. When it was stopped,
they are stopped, and when it failed, they fail, with a reason that names it.
Neither runs, and each such job decides the jobs that follow it in turn. A stop
of a job stops the jobs that follow it at once:

```text
 penumbra render  shot010.usda            job 12: tasks 1-1 … 240-240
 penumbra denoise shot010.usda --after=12 job 13: one task, waits for 12
 penumbra encode  shot010.usda --after=13 job 14: one task, waits for 13
     12 completed ──► 13 may be taken by a host of its kind of device
     13 completed ──► 14 may be taken by a host, as a CPU job
     12 stopped   ──► 13 stopped ──► 14 stopped
     12 failed    ──► 13 failed: "job 12, which it follows, failed"
```

**What the engine trusts.** A job comes to the engine resolved. The client has
checked the scene, and gives the image's digest, the tasks, their frames and
their run directories. The engine refuses only what it can see by itself: a
malformed job, two tasks with one name or run directory, a run directory
that a queued or running task has already, an encode job of the movies of an
encode job still in the queue, and a job to follow that it does not know, that
is of another scene, settings or root, or that ended without completing. It
also refuses an agent of another version.

**How the state is kept.** Every change of the farm's state is one transaction
of the database, under one lock, in one process. So two requests never give
one task to two hosts. Nothing else connects to the database. The output of
invocation 31 is a file, `<data>/output/31.log`.

**Events.** The engine records what happens as events, one line each: a job
queued or stopped, a task started, ended, lost or stopped, a host that joined,
left, had a fault, or was quarantined, disabled or enabled.
`GET /api/v1/output` streams the invocations' output and the events from the
moment of the call on. It looks for new ones every half second.

`apps/penumbra/penumbra/engine/farm.py` owns these rules, and
[apps/penumbra/README.md](../apps/penumbra/README.md) tells how a farm is set
up and used.

### A host's agent

Something on each host has to start umbra, pass on what it prints, stop it on
request, and tell the engine how it ended. That is the agent,
`penumbra agent`. It runs umbra in containers, so a host needs only podman. The
agent is a container itself, and drives the podman of one of the host's users
through its socket. It speaks podman's libpod REST API, at version 4.0.0
([ADR 0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md)).

The agent always calls, and nobody calls the agent. It repeats one step, and
waits the heartbeat period H between two of them:

```text
 podman                     agent                      engine
 ──────                     ─────                      ──────
                            introduce, once    ────►   refuse another version
 ask umbra for the   ◄────  count the GPUs,
   GPUs, once                 beside the steps
 list the containers ◄────  report
                              each that ended: ────►   record its exit status
 remove it           ◄────    once acknowledged
 read its output     ◄────  heartbeat:         ────►   append the output
                              new output, GPUs,
                              missing mounts   ◄────   stop it? images in use,
                                                         the invocation it
                                                         counts on the host,
                                                         lines of output held
 stop                ◄────    if told to stop
 create and start    ◄────    if the image has
   the container                just arrived
 remove old images   ◄────
 stop                ◄────  fence, if the engine
                              is silent for F
                            take, if the host  ────►   the first queued task
                              is free
 pull the image,     ◄────  start it
   create and start           if podman fails  ────►   a fault of the host
   the container
```

**The devices.** A driver shows GPUs that umbra may not be able to use, and a
host with such a GPU would fail the tasks of GPU jobs one after another. So the
agent asks umbra: it runs `umbra devices --json` in a container of the farm's
image, with the host's GPUs if it shows any, and sends the count of the usable
ones with its heartbeats. umbra's answer also describes each CPU node and GPU.
The agent sends that once, in the first heartbeat after the answer, or in the
introduction when the engine has forgotten the host. The engine keeps it with
the host, with the software that the introduction gives: podman's version, the
OS, the kernel and when the agent started. `penumbra host` shows them,
`penumbra farm` adds up those of the hosts that are online, and a
host without them shows them as unknown. No inventory of penumbra's own reads
the hardware. The question goes on beside the steps, since the image may take
long to download. Until umbra answers, the host counts 0 GPUs. If the question
fails, the agent logs why and asks again.
`apps/penumbra/penumbra/agent/gpus.py` reads the answer.

**A long pull.** The download of an image can take longer than L. It goes on
beside the steps, and the heartbeats name the invocation meanwhile, so the
engine does not take the host for lost. The container starts only right after
an answer of the engine that leaves the invocation to this host: the answer to
`take` if the host has the image already, or else the answer to the first
heartbeat after the download. `apps/penumbra/penumbra/agent/agent.py` says what
happens if the engine says to stop meanwhile.

**A stranded invocation.** If the answer to `take` is lost, the engine counts
an invocation that the host does not have, and gives the host no other task. So
the answer to each heartbeat names the invocation that the engine counts on the
host. If the host does not have it, the agent's next heartbeat says so. The
engine then takes the task as lost, and queues it again. The same happens when
someone removes the container of a running invocation: podman no longer lists
it, and the agent lets go of the invocation.
`apps/penumbra/penumbra/engine/farm.py` lists what else strands an invocation,
and says why a heartbeat that names none is not enough to end one
([ADR 0085](adr/0085-a-host-gives-up-an-invocation-it-does-not-have.md)).

**No exit status is lost.** podman keeps the exit status of a container until
somebody removes the container. The agent removes it only once the engine has
acknowledged the report. An agent that cannot reach the engine reports later.
An agent that restarts finds its containers again by their labels, and goes on
with one that still runs. The answer to its first heartbeat says how many
lines of the output the engine holds, so the agent sends the lines after them,
and the engine gets each line once. If the container has exited, the agent
sends those lines before the report. A container that does not run and has no
exit status never started, or its host went down while it ran. The agent
reports it as a fault of the host, never as a completed task.

**The engine's version.** An engine works only with agents of its own
version. After an upgrade of the engine, it refuses the heartbeats of the hosts
that introduced themselves to the engine before it, and their agents introduce
themselves again. An agent of another version is refused. An agent that
`penumbra host add` installed then follows the engine
([ADR 0103](adr/0103-penumbra-host-add-installs-the-agent-over-ssh.md)):

```text
 podman                     agent                      engine
 ──────                     ─────                      ──────
                            introduce          ────►   refuse another version
                            ask what a host    ────►   its version and image
                              needs
 stop, with the grace ◄───  shut down: stop,
                              report, goodbye  ────►   queue the task again
 pull the image      ◄────  pull the engine's
                              image
 tag it              ◄────  move the local tag
                            exit; systemd starts it again from the tag
```

An agent that cannot reach the engine stays as it is, and fences itself.

**Fencing.** Suppose that a host loses the network. The engine has to give its
task to another host. But the first host may still render, and two umbra would
write into one run directory. The engine cannot reach the first one to stop
it. So the agent stops its own invocation once it has had no answer for F
seconds, and takes nothing until the engine answers again. That is fencing.
The engine takes the task of a silent host as lost only after L seconds. L has to be
longer than F, H and the grace period together, so umbra has ended by then.
The engine refuses a configuration where it is not. With the defaults, F is
60 s, H 10 s, the grace period 300 s, and L 420 s.
`apps/penumbra/penumbra/agent/agent.py` draws the timeline, and says what
fencing does not cover.

**The container of an invocation** runs `umbra render` in the job's image, by
its digest. It has:

- the host's network and the host's name, so umbra's messages name the host;
- the farm's mounts, at the same paths as on the host, so a path in a job
  means the same everywhere;
- the host's GPUs, for a task of a GPU job alone, through their CDI name,
  `nvidia.com/gpu=all`. CDI is a file on the host that says what a GPU needs
  in a container;
- labels with its invocation, job and task;
- root as its user. podman is rootless: it runs as a plain user, and the
  container's root is that user on the host. So the files that umbra writes on
  the farm's mounts belong to that user.

**The end.** On SIGTERM or SIGINT, the agent stops its invocation, reports it
and says goodbye. umbra writes a checkpoint and exits with 75. So the engine
queues the task again at once, without the wait of L.

The agent also frees the disk. It removes the images that no unfinished job
uses, and touches only the repositories that jobs take their images from. It
keeps the farm's image.

## 7. Deployment view

umbra needs many libraries, each at one version. Nobody installs them by hand.
Each release is a **container image**: a package that holds the program and
everything it needs. A **container** is the program running from that package,
apart from the rest of the machine. A machine needs only a tool that runs
containers, such as podman.

These are the pieces that a release delivers, and where each one runs:

| Piece | What it runs | Where |
|---|---|---|
| The release image, `ghcr.io/sergioffpc/umbra` | umbra | Any machine that renders |
| The penumbra image, `ghcr.io/sergioffpc/penumbra` | The engine and the agents of a render farm | One machine for the engine, and every host |
| penumbra's wheel, an asset of the GitHub Release | penumbra's command line | The machines that submit jobs |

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
                  ▼ pulled on Linux x86-64 hosts     ▼ pulled on Linux arm64
                                                       hosts, and on Macs

 host: Linux x86-64-v3, or arm64 ───────────────────────────────────────┐
 │                                                                      │
 │  container of the host's platform image  (chiseled Ubuntu)           │
 │  ┌────────────────────────────────────────────────────────────────┐  │
 │  │ /opt/umbra/bin/umbra   (entrypoint, UID 65532, workdir /work)  │  │
 │  │ /opt/umbra/lib/        libumbra-gpu.so, OpenUSD, libc++,       │  │
 │  │                        oneTBB, Embree, OIDN, ...               │  │
 │  │ /opt/umbra/plugin/usd/          OpenUSD's other plugins        │  │
 │  │ /opt/umbra/share/licenses/                                     │  │
 │  │ /opt/umbra/share/source/FFmpeg.tar.gz                          │  │
 │  │ /usr/share/bash-completion/completions/umbra                   │  │
 │  └───────────────┬──────────────────────────────┬─────────────────┘  │
 │                  │ -v "$PWD:/work"              │ --device           │
 │                  │                              │ nvidia.com/gpu=all │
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
 │  │ which finds no GPU: a Mac has no NVIDIA GPU                    │  │
 │  └───────────────┬────────────────────────────────────────────────┘  │
 │                  │ -v "$PWD:/work"                                   │
 │                  ▼                                                   │
 │   scenes and outputs on the Mac       cpu0: the VM's cores           │
 └──────────────────────────────────────────────────────────────────────┘
```

[README.md](../README.md#install) gives the commands that install, run and
verify the image. The rest of this section tells what is in each piece, and
what a machine gives it.

- **The release image** holds umbra, the libraries it loads and their license
  texts (`docker/umbra.Dockerfile`). It is **chiseled**: Chisel cuts out of
  Ubuntu's packages only the files that umbra needs. So the image has no shell
  and no package manager
  ([ADR 0005](adr/0005-releases-are-a-chiseled-image.md)).
  - The image is two platform images, `linux/amd64` and `linux/arm64`, and a
    **manifest list** that names them. The tags name the manifest list, and
    `podman run` pulls the image of its machine. The release workflow builds
    each platform image natively, on a runner of its architecture
    ([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md)).
  - Each platform image is signed with cosign. It carries its SLSA build
    provenance, which says what it was built from, and its SPDX SBOM, the list
    of the software in it. The manifest list is signed too, and carries its
    build provenance.
  - Both platform images carry the GPU module
    ([ADR 0062](adr/0062-gpu-devices-on-both-architectures.md)).
  - FFmpeg's libraries come with their source, as their LGPL asks.
  - umbra comes with its bash completion, for an image built on this one that
    has a shell.
- **Targets.** A CPU that meets an instruction it does not know ends the
  program. So umbra fixes, per architecture, the instructions it may use, its
  baseline. It builds for two targets, umbra and its toolchain and dependency
  layers alike, and the processor of the build machine chooses which
  ([ADR 0029](adr/0029-linux-arm64-is-a-native-target.md),
  [ADR 0060](adr/0060-linux-arm64-is-built-for-armv8-2-a.md)):

  | Target | Baseline | What it asks of the CPU |
  |---|---|---|
  | amd64 | `x86-64-v3` | AVX2, FMA and BMI2 |
  | arm64 | `armv8.2-a+fp16+dotprod+rcpc` | the features of the Neoverse N1, with generic tuning |

  - **The CPU check.** umbra checks that the CPU has the baseline before any
    library initializes. It reads CPUID on amd64, and the kernel's HWCAP bits
    on arm64. If a feature is missing, umbra stops with a fatal line instead of
    an illegal instruction. On arm64 the line names the features
    (`apps/umbra/cpu_check.h`).
  - **No SVE.** The arm64 baseline lacks SVE, a family of vector
    instructions, but the arm64 runners have it. So a library that uses SVE
    would pass CI, and end umbra elsewhere. The deps workflow fails when a
    library of the arm64 image uses SVE outside the functions that it selects
    at run time. For the same reason, ISPC, which compiles Open Image Denoise's
    kernels, gets the core `--cpu=cortex-a78`: it knows no Neoverse, and that
    core has the baseline's features.
  - **The images of the build.** The toolchain and deps images are each a
    manifest list of the two platforms too, built on runners of each
    architecture. The devcontainer pulls the one of its host. CI builds and
    tests umbra on the hosted runners of both.
  - **The GPU code.** The toolchain image carries NVIDIA's development stack
    on both architectures, from the redist archives of `linux-x86_64` and
    `linux-sbsa`, with LLVM's NVPTX backend. CI compiles the GPU module and
    the dependencies' GPU backends on both, without running them
    ([ADR 0062](adr/0062-gpu-devices-on-both-architectures.md)).
- **CPU devices.** A large machine has several NUMA nodes: groups of cores,
  each with memory of its own, which they read faster than the others'. umbra
  makes one CPU device per NUMA node. The device binds the memory policy of its
  oneTBB arena's threads to its node. So its copies, its BVHs, its film and
  everything else that it reads as it renders live in the node's memory
  (`include/umbra/device/cpu/cpu_device.h`). In a container, the default
  seccomp profile allows the binding only with `--cap-add SYS_NICE`. Without
  it, umbra warns once per device, and its memory lies where the kernel places
  it.
- **GPU devices.** umbra has to start on machines without a GPU, where
  NVIDIA's driver is missing. So the code for GPUs is in a library of its own,
  the GPU module, and umbra links only its loader
  (`include/umbra/device/gpu/module.h`). umbra makes one GPU device per usable
  GPU:
  1. The loader opens `libumbra-gpu.so` with `dlopen`, from `lib/` next to
     umbra's `bin/`. Without the file, or without a driver, umbra has no GPU
     devices.
  2. The loader refuses a module whose ABI version is not its own. The ABI is
     how the two lay out what crosses between them. Its version is a hash of
     `module_abi.h` and of every header of umbra's that it includes, which the
     build computes (`cmake/UmbraModuleAbi.cmake`). So umbra does not load a
     module built from other versions of those headers.
  3. The module says which GPUs the machine has, and which of them umbra can
     use.
  4. The module links the CUDA runtime statically. OptiX comes with the
     host's driver. It compiles the module's embedded PTX, an assembly
     language for GPUs, when a device first renders.

  Only libraries that load at run time need the CUDA driver: the GPU module,
  and the CUDA device of Open Image Denoise. `python3 -m forge audit` fails
  when any other does.
- **Clusters.** The coordinator node, `umbra render --cluster=<name>`, and each
  render node, `umbra join --cluster=<name>`, are processes of umbra on
  machines of one local network that carries multicast. [A distributed
  render](#a-distributed-render) and [Finding the coordinator
  node](#finding-the-coordinator-node) tell how they work together. This is
  what they ask of the machines:
  - **mDNS** runs on UDP port 5353, to the group 224.0.0.251. It runs on every
    interface with IPv4 multicast but the loopback, or on the one that
    `--interface` names. Its sockets set `SO_REUSEPORT`, so umbra shares the
    port with an `avahi-daemon` on the same machine.
  - **TCP.** Each render node opens one connection to the coordinator node, at
    the port of `--port` or one that the system chooses. A firewall must let it
    through.
  - **The scene.** Every render node opens the scene by the path that the
    coordinator node gives. So the scene's files are at the same paths on every
    machine, on a file system they share. The coordinator node alone writes the
    images.
  - **The devices.** Each render node renders on its own machine's devices. It
    creates them for each run, and destroys them at the run's end. The
    coordinator node's machine also runs the render node of its fork, a second
    process, unless `--devices` asks for none.
  - **Containers.** Multicast does not cross a container's own network. So
    umbra in a container joins a cluster with `--network host`. It runs with
    `--uts host` too, so that its render node takes the machine's name.
- **tev**, the viewer that shows a render as it goes, runs outside umbra, and
  no image carries it ([ADR 0082](adr/0082-viewers-run-on-the-host.md)). umbra
  connects to it over TCP: on the loopback with `--display=tev`, or wherever
  `--display=tev://<host>[:<port>]` points. umbra in a container has a loopback
  of its own, so it reaches a tev on the host by the second form.
- **A render farm** is run by penumbra
  ([ADR 0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)). [The
  farm's engine](#the-farms-engine) and [A host's agent](#a-hosts-agent) tell
  how it works. It has these parts:
  - One engine, `penumbra engine`, on a machine that the hosts reach over
    HTTP. Its data directory holds its database, a file of SQLite, and the
    output of the invocations. The configuration may name a database on a
    server of PostgreSQL or MariaDB instead. `penumbra setup`, run on that
    machine, writes the configuration and the podman secrets of it and of the
    farm token, and runs the engine on the machine's network as a Quadlet unit
    of the user's systemd.
  - One agent, `penumbra agent`, on every host. It runs in a container that
    gets the rootless podman socket of one of the host's users, the host's
    GPUs, to count them, and the farm's mounts, to check that they are there.
    `penumbra host add` installs it over SSH, from the administrator's
    machine, as a Quadlet unit of that user's systemd. The unit runs the local
    tag `localhost/penumbra-agent:current`, which the agent moves to the
    engine's version.
  - One container of the release image per invocation, pinned by digest, which
    the agent starts beside its own.
  - penumbra's command line, on the machines that submit jobs. The users
    install the release's wheel with pipx. Those machines need podman too: the
    command line checks each job with a dry run of umbra before it queues it.
- **The penumbra image** holds the engine and the agent
  (`docker/penumbra.Dockerfile`). Its tags are those of the release image:
  `X.Y.Z`, `X.Y`, `X` and `latest`.
  - The image is chiseled from Ubuntu, as the release image is. It holds
    Python and the libraries it loads, with no shell, no package manager and no
    podman
    ([ADR 0079](adr/0079-the-agent-drives-podman-through-its-rest-api.md)).
  - penumbra comes from the release's wheel. It lives in a virtual environment
    whose dependencies are pinned by hash. Among them are the drivers for
    PostgreSQL and MariaDB. PostgreSQL's, psycopg, is under the LGPL, whose
    text the image holds
    ([ADR 0083](adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md)).
  - penumbra runs as UID 65532 from `/var/lib/penumbra`, the engine's data
    directory. An agent is started as root of its container instead, since the
    podman socket belongs to the host's user.
  - The image compiles nothing. So the release workflow builds both platforms
    in one build, the arm64 one under QEMU, which emulates an arm64 processor.
    [ADR 0029](adr/0029-linux-arm64-is-a-native-target.md) allows QEMU for an
    image that compiles nothing.
  - The image index, its manifest list, is signed with cosign. It carries its
    SLSA build provenance and its SPDX SBOM.
- **The GitHub Release** of each `vX.Y.Z` tag carries no build of umbra. Its
  notes are the version's section of `CHANGELOG.md`. Its assets are the proofs
  of the images, and penumbra's wheel:

  | Of | Build provenance | Signature | SBOM |
  |---|---|---|---|
  | the manifest list | `umbra-X.Y.Z.intoto.jsonl` | `umbra-X.Y.Z.sigstore.json` | none: each platform image has its own |
  | each platform image | `umbra-X.Y.Z-<arch>.intoto.jsonl` | `umbra-X.Y.Z-<arch>.sigstore.json` | `umbra-X.Y.Z-<arch>.spdx.json` |
  | the penumbra image | `penumbra-X.Y.Z.intoto.jsonl` | `penumbra-X.Y.Z.sigstore.json` | `penumbra-X.Y.Z.spdx.json` |

  The wheel, `penumbra-X.Y.Z-py3-none-any.whl`, is the one program among the
  assets. `pipx install <url>` installs it.

## 8. Crosscutting concepts

This section explains the ideas that hold in every module.

### Host copies, change sets and device memory

A device renders fast only from its own memory. The memory of another NUMA
node, or of the host for a GPU, is slow to reach, and a render reads billions
of times. So every device holds its own copy of the scene ([ADR
0013](adr/0013-devices-render-from-their-own-memory.md)). A frame reaches it in
three steps:

```text
     the host                        each device's own memory
  ┌─────────────┐  change set   ┌────────┐  builds  ┌──────────────┐
  │ host copies ├──────────────▶│ copies ├─────────▶│ acceleration │
  └─────────────┘  of views     └────────┘          │ structures   │
         ▲                                          └──────────────┘
         │ sync
    the stage
```

1. **The sync.** The render delegate converts each prim that changed into a
   host copy, in umbra's types.
2. **The change set.** The commit lists the prims added, updated and removed.
   The change set holds views of the host copies, and copies nothing. So a
   host copy lives until every device has committed the frame.
3. **Each device's commit.** The device copies what the change set shows into
   its own memory, and builds from it what finds the surfaces that rays meet.
   From then on, it reads no host copy.

The change set names each prim by a small number, a dense id. The numbers of
one kind of prim have few gaps, so every device holds its prims in flat
tables.

**Where memory lands.** No type is parametrized by an allocator, and no
function takes one ([ADR
0064](adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md)).
Allocations use the C library's. The memory policy of the thread decides on
which NUMA node they lie. A CPU device binds the threads of its arena to its
node, so what they allocate and touch first is there.

A CPU device has one allocator of its own, for its copies
(`src/device/cpu/copies.h`). A scene may have thousands of small prims, each
with a dozen small arrays. So the arrays that an update replaces together share
a few chunks of memory, which are freed all at once. A commit then makes about
one allocation per group of arrays, not one per array.

**Who counts memory.** Each device counts the bytes that it holds
(`held_bytes`), and splits them by what they are for (`held_by_kind`):

- its copies count their own bytes;
- Embree's memory monitor counts Embree's, for the device whose threads
  allocate them;
- a GPU names a kind as it allocates each buffer
  (`include/umbra/base/bridge/cuda/owners.h`).

`include/umbra/shared/metric/commit_figures.h` lists the kinds, which add up
to `held_bytes`. A device allocates its film and its paths at its first
render. So they count from the commit of the second frame on.

**What a frame would take.** A device also estimates what a frame would take
of its memory, without a commit (`Device::EstimateMemory`,
`include/umbra/device/pipeline/memory_estimate.h`). It takes a whole change
set and the frame's render products, and gives a range of bytes for each prim
and kind, the bytes of no prim, and the device's capacity. A prim that others
share is one entry, which names its users. The estimate allocates no memory
of the device, and changes nothing that it holds
(docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md):

- a CPU device measures its copies as a commit would lay them out, so they
  are known to the byte, with the film and the paths. Embree gives no size
  before a build, so its BVHs and TLAS are ranges, from the counts of
  triangles and instances (`src/device/cpu/estimate.h`);
- a GPU knows the size of every buffer it would upload, and OptiX gives the
  size of each acceleration structure without a build. All but the running
  sums of the lights' powers are known to the byte
  (`src/device/gpu/backend/estimate.cc`).

An estimate becomes a tree of the stage's prims, as `du` shows a directory
tree (`BuildMemoryTree`, `include/umbra/device/pipeline/memory_tree.h`). Each
node holds the bytes of its subtree, and the bytes of no prim are a node of
their own, so the tree sums to the device's estimate. A material or a texture
counts once, at the nearest common ancestor of the prims that use it, and a
prototype at that of its instances, whose paths the caller gives. The tree is
the same for a CPU and a GPU, and a view of it folds the small nodes into one
(`CutForDisplay`).

`umbra check` puts these together. It opens a session without render passes,
which loads the whole stage, and has it estimate each frame
(`Session::EstimateFrame`, `include/umbra/render/frontend/session/session.h`).
The session syncs the frame through Hydra as a render does, dicing included,
and builds the change set of the whole frame against an empty ledger, so that
each frame is whole. It hands the change set to every device's estimate,
commits nothing, and then forgets the frame's Hydra objects. It also gives
the paths that place each prototype, from the instancers' instance locations,
and the meshes that it diced (`include/umbra/render/frontend/session/frame_estimate.h`).
`device/pipeline` judges each device by its tree: it fits when the most the
frame may take fits the capacity, it does not fit when the least does not, and
it cannot tell otherwise. It groups the devices of one kind, capacity and
estimate, and writes their text
(`include/umbra/device/pipeline/memory_check.h`). The hints of a frame that
may not fit, a coarser dicing rate or a smaller texture, are rules of the
session (`include/umbra/render/frontend/session/memory_hints.h`).

The devices do not hold everything. As the last device commits a frame, the
render node reads the RSS, the memory that its process has in RAM. The host
copies are still held then. The render node reports the RSS, and the part of
it that nothing counts: the RSS less the host copies and what the CPU devices
hold. A GPU's bytes are not in the RSS, so they are not taken out. That rest
holds the USD stage, Hydra, and what the libraries keep for themselves.

### The hot path

The hot path is the code that a device repeats for every sample: from a
pixel's camera ray to its color in the film. It runs billions of times, on
many threads at once. A thread that waits there renders nothing. So nothing on
the hot path waits ([ADR 0003](adr/0003-no-allocations-on-the-hot-path.md),
[ADR 0086](adr/0086-nothing-on-the-hot-path-waits.md)):

- it allocates no memory;
- it takes no lock;
- it does no IO, and reads no file mapped into memory;
- on a CPU, no two threads write one variable. Each thread counts its rays in
  memory of its own, and the device adds the counts up between two steps.

What a render needs is allocated off the hot path, at one of three times:

- at the commit: the copies and the acceleration structures;
- at a device's first render: the film, the paths and the sampler's tables,
  and on a GPU the table of the product's image tiles, which grows to the
  largest product;
- between two steps: the list of the zones of a film and their counts of
  passes, which grows as the film gains zones.

On a CPU device, the hot path is the render of an image tile, from its first
pixel to its last. That function and every function that it calls are
`[[clang::nonblocking]]` (`src/device/cpu/render.cc`). To hand a zone's image
tiles out to the threads is outside the hot path
([ADR 0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

Two checks enforce the rule. Neither sees a page fault, or a variable that
several threads write, so review looks for those:

- clang rejects a call from a nonblocking function to anything not declared
  nonblocking. A bridge declares again, as nonblocking, the library functions
  that the hot path calls;
- the tests of the `rtsan` preset fail when such a function allocates, locks
  or blocks as it runs.

### Errors and diagnostics

**Errors are values.** An operation that fails returns
`std::expected<T, Error>`, and does not log. Its caller decides what to do. The
one that gives up reports the error, once, as `fatal:`
(`include/umbra/base/core/error.h`).

**Diagnostics** are the messages about the work. They go to stderr, and
results alone go to stdout
([ADR 0002](adr/0002-cli-diagnostics-on-stderr.md)). They take this way:

```text
  a module of umbra ───────────────┐
  a library ──▶ its bridge ────────┼──▶ diagnostic ──▶ a sink ──▶ stderr, or
  the GPU module ──▶ a log hook ───┘    (filter)       (app)      a file
```

- `diagnostic` filters each message by its level and its component, as
  `UMBRA_LOG` says. It writes nothing itself. Without a sink, nothing is
  written ([ADR
  0061](adr/0061-core-reports-diagnostics-the-app-presents-them.md)).
- A bridge sends its library's messages the same way, under the library's
  name.
- The GPU module links no module of umbra. So the loader hands it a function
  to log through (`include/umbra/base/diagnostic/log_hook.h`).

Each phase of a render, such as the load or the write, is timed once. The log,
the progress and a JSON file per frame all show that one time
([ADR 0023](adr/0023-phases-are-timed-and-reported.md)).

**The exit status** tells a script what happened
(`apps/umbra/commands/command.h`):

| Status | Meaning |
| --- | --- |
| 0 | Success |
| 1 | A failure that umbra gives up on |
| 2 | A usage error: a command line or an environment that umbra cannot accept |
| 3 | Every frame reached the pass of `--to-pass`, and some have passes left |
| 75 | The render was suspended, and the same command resumes it |
| 130 | The render was cancelled |

**The crash report.** A mistake in the program may end umbra with a signal:
SIGSEGV, SIGILL, SIGBUS, SIGFPE or SIGABRT. The shell then says little, and in
a container the core dump is usually out of reach. So umbra writes a report on
stderr first (`apps/umbra/crash_report.h`):

- the signal, its reason, and the addresses involved;
- the version and the build;
- the stack, the calls that the thread was in. Each has its object, its
  function, and its offset in both;
- the build ID of each object, from which `llvm-symbolizer` finds the files
  and the lines later.

The handler runs in the middle of anything, perhaps while a thread holds a
lock. That decides how it works:

1. It runs on a stack of its own, so it reports a stack overflow too.
2. It writes from fixed buffers, and calls almost only what is safe in a
   signal handler.
3. It starts from the registers that the signal interrupted. LLVM's libunwind
   walks the stack by the call frame information that the compiler writes
   beside the code. So it needs no frame pointers.
4. Abseil's symbolizer names the functions from each object's symbol table,
   without malloc. `dladdr` names those that it does not find, when the object
   exports them ([ADR 0034](adr/0034-stack-reports-name-their-functions.md)).
5. It restores the signal's default action, and raises the signal again. So
   the core dump and the exit status are those of a crash without a report.

A few of these calls, `dladdr` and the unwinder among them, may wait for a lock
that another thread holds. A watchdog, SIGALRM ten seconds after the report
starts, ends the process then, with the exit status of the fatal signal. The
kernel chooses the thread that takes the alarm, and it may be the one that
reports. The fatal signals are blocked there, so the alarm's handler unblocks
the fatal signal that it raises. The kernel ignores such a signal in the first
process of a container, so the handler then exits with the same status. A parent
that has SIGALRM blocked starts umbra with it blocked too, and the alarm would
wait forever. So the thread that reports unblocks SIGALRM as it starts the
watchdog.

**The thread stacks.** A render that seems stuck has not crashed. SIGUSR1 has
umbra write the stacks of all its threads on stderr, and carry on. SIGQUIT
(Ctrl-\) writes them, and then ends umbra ([ADR
0033](adr/0033-diagnostic-signals-are-handled-in-process.md)). A thread can
walk only its own stack. So the report takes these steps:

1. The thread that receives the signal lists the others, from
   `/proc/self/task`.
2. It asks each of them with a signal of its own.
3. Each thread walks its stack into a place of its own. No lock is taken.
4. The first thread writes them all once they have answered, or after three
   seconds. A thread that has not answered is listed with `no answer`.

`apps/umbra/thread_stacks.cc` explains the details, such as an answer that
comes too late. The render node that `umbra render` forks may write its stderr
through its coordinator node. Its SIGQUIT report then goes to the terminal
itself ([A render](#a-render)).

These signals interrupt blocking calls, which may then return `EINTR`. umbra's
own calls try again, so asking for the stacks never breaks a connection
([CONTRIBUTING.md](../CONTRIBUTING.md#interrupted-system-calls)).

### Bridges to third-party libraries

Each library that umbra uses has habits of its own. One throws exceptions, one
prints its errors, one hands out objects that the caller has to release. A
bridge, `umbra::base::bridge::<dependency>`, makes one of them fit umbra's
rules, once for all the modules. It sets the library up, returns its failures
as `std::expected`, sends its messages to umbra's log, and owns what it hands
out.

- **A bridge is not a gateway.** Any module may call a dependency directly. It
  uses the bridge when the bridge offers what it needs
  ([ADR 0032](adr/0032-a-bridge-is-not-a-gateway.md)). Imath is the exception
  ([Math](#math)).
- **A bridge holds no logic of umbra.** Algorithms and policies belong to the
  modules ([ADR 0017](adr/0017-ext-is-a-thin-layer-over-each-dependency.md)).
- **Exceptions stay inside.** The bridges are built with exceptions and RTTI.
  Outside them, only `delegate`, `ies`, `commit` and `session` of the render
  frontend are.

[src/base/bridge/README.md](../src/base/bridge/README.md) lists the bridges.

### Color

A color in a scene is three numbers. Light is something else: an amount at
each wavelength, a spectrum. umbra follows light as spectra, so a color changes
form several times on its way from the scene to a file:

```text
  the scene     any color space
      │  1. OpenColorIO
      ▼
  render data   ACEScg
      │  2. the uplift
      ▼
  a path        a spectrum, at four wavelengths
      │  3. the observer
      ▼
  the films     CIE XYZ  ──▶ the wire, the checkpoint
      │  4. ShowPlane
      ▼
  the image     ACEScg   ──▶ the display, the file ──▶ the denoiser
```

1. **Into ACEScg.** ACEScg is the one color space of umbra's scene data.
   OpenColorIO converts every color as the scene syncs, from the color space
   that it was authored in. The config is the one that `$OCIO` names, or else
   OpenColorIO's built-in CG config
   ([ADR 0007](adr/0007-spectral-rendering-from-acescg.md)).
2. **Into a spectrum.** Each path draws four wavelengths ([ADR
   0050](adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md)). Where it
   meets a color, the uplift gives a smooth spectrum of that color, at those
   wavelengths.
3. **Into CIE XYZ.** The observer, the curves of an average eye, turns the
   light of a path into three numbers, X, Y and Z. The films hold them, on
   every device, on the wire, in the product film and in a checkpoint. The
   checkpoint's file says so.
4. **Back into ACEScg.** The coordinator node does this in one place,
   `image::ShowPlane` (`include/umbra/coordinator/image/film_color.h`), before
   the display and the file. The file's `chromaticities` say that its colors
   are ACEScg, and `umbra denoise` reads them so.

The render vars that hold no light do not change: the albedo, the depth and
the normal.

Steps 2 and 3 read tables, about 1.2 MB in all. umbra computes them as it is
built, and embeds them in the executable and in the GPU module. Each device
holds its own copy
([src/render/backend/spectrum/README.md](../src/render/backend/spectrum/README.md)).

A movie takes one step more. A screen cannot show all the light that a file
holds. So the config's display `Rec.2100-PQ - Display`, with its view
`ACES 2.0 - HDR 1000 nits (P3 D65)`, fits the light to one that can show 1000
nits ([ADR 0028](adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)).

`include/umbra/base/bridge/ocio/ocio.h` explains color spaces and configs, and
`include/umbra/base/colorimetry/colorimetry.h` why three numbers describe a
color.

### Materials

A material says what a surface does with light. A stage builds one from small
parts, a network of nodes: MaterialX nodes, UsdPreviewSurface or OSL shaders.
The devices know none of these libraries. So the material changes form twice:

1. **The sync** makes it a neutral network: nodes, parameters and connections
   in umbra's types, with its colors in ACEScg
   ([ADR 0008](adr/0008-materials-cross-as-neutral-networks.md)).
2. **Each device's commit** finds one number per channel in the network, the
   base color: how much light the surface sends back
   (`include/umbra/render/backend/material/base_color.h`).

Every surface then renders matte, in its base color. Not every material gives
one. The base color is 18% gray in these cases:

- the mesh has no material, or one that does not translate;
- the color comes from another node, such as a texture or a value stored on
  the mesh. The mesh's own `displayColor` is such a value;
- the surface is an OSL shader, or a node that umbra does not read.

`include/umbra/render/frontend/delegate/material.h` explains the material
model.

### Math

A place, a move and a facing are all three numbers, and the numbers mean
something only in one coordinate space. Mix two spaces, and the image is wrong
with no error. So the types of `umbra::base::math` say what a value is and
which space it is in
([ADR 0063](adr/0063-points-vectors-and-transforms-carry-their-space.md)). Three
mistakes do not compile:

- a value used in the wrong space;
- a normal carried by a transform as if it were a vector;
- a cosine taken with a vector whose length is not 1.

Points, vectors, directions and normals are typed so. So are transforms, 2D
values, projections, boxes and rotations
([ADR 0067](adr/0067-the-rest-of-imath-carries-its-space.md)).

Imath is the library underneath, from the render delegate down to the GPU
kernels, which nvcc compiles with Imath's `IMATH_HOSTDEVICE` functions. Every
operation that Imath has forwards to Imath's. No module but `math` and the
bridges names Imath, which `checks/imath.py` checks
([ADR 0019](adr/0019-imath-is-the-math-framework.md)).

Other libraries have types of their own, and umbra converts at each crossing.
Gf, OpenUSD's, stays at the Hydra boundary: the render delegate converts it as
it reads. Embree, OptiX and OpenEXR fix the layout of what they take.

The rules are in [CONTRIBUTING.md](../CONTRIBUTING.md#math), and
[src/base/math/README.md](../src/base/math/README.md) says where a newcomer
starts.

### Single-source code

All the devices render samples of one image, and umbra averages them. So a CPU
and a GPU have to compute the same light. If each had source code of its own,
the two would drift apart. So the code that both need is written once, and
compiled twice:

```text
                     ┌─ clang ─▶ the CPU devices
  one source file ───┤
                     └─ nvcc ──▶ the GPU module
```

Its functions are marked `UMBRA_HOST_DEVICE`
(`include/umbra/base/core/single_source.h`). It lives in the modules of the
render backend, on which the devices stand ([ADR
0066](adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md)):

| What it computes | Module |
| --- | --- |
| The random numbers | `sampler` |
| How likely each sample was | `density` |
| A path's wavelengths, and their color | `spectrum` |
| The camera's rays | `camera` |
| Where a sample lands in its pixel, and how it joins the film | `pixel` |
| The lights, and the points drawn on them | `light` |
| How a matte surface scatters light | `material` |
| Which ways light comes from, as a guiding field says | `guiding` |
| The light that a path finds, and how the path goes on | `integrator` |

`math`, `colorimetry`, the typed numbers of `quantity` and the layout of a
film are single-source too.

Each device backend supplies the rest
([ADR 0011](adr/0011-a-wavefront-path-tracer-with-single-source-stages.md),
[ADR 0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)):

- the trace of a ray, by Embree or by OptiX;
- how the paths are laid out, queued and scheduled.

### Determinism

Several render nodes render samples of one frame, and a run may stop and go on
later. That works only when a sample is the same whoever renders it, and
whenever. So a frame's image depends on three things alone: the stage, the
frame, and the frame's number in the run. Two renders of it agree up to the
rounding of floats, since the samples may join the means in another order.

**The samples.** The sampler is seeded by the pixel, the pass and the frame's
number alone. The coordinator node numbers the run's frames from 0, in the
order of their time codes, and announces each frame by its number. So every
render node, and a resumed run, draw the same samples of a frame. Two frames
of a run draw different ones.

The number is the run's own, and the first frame of every run is number 0. So
the first frames of two runs draw the same samples. Two tasks of a penumbra
job are such runs, of one frame each by default. One frame rendered by two
runs over different frames may draw other samples.

**The guiding field.** A guided frame's field depends on the stage and the
frame alone. The units of a learning round, bands of rows of a camera's small
image and a pass, are taken from one counter, and each unit's samples are
drawn by its pixels and pass alone. So the samples are the same, whatever the
number of devices that trace them, and Open PGL trains the same field from the
same samples, whatever their order and its threads. Every render node renders
every pass of the frame with that field. A run with `--devices=none,cpu` or
`none,gpu` has no render node of its own to learn with, so it fails for a
guided stage, and a guided frame never renders some of its passes without a
field ([ADR 0095](adr/0095-path-guiding-learns-before-the-image-renders.md)). A
difference in rounding moves the samples of
paths that pass close to a light, and the field moves with them, so two
processors of other models may learn slightly different fields: the mean of
their images is the same, and the noise may differ.

**The history.** What a session rendered before does not change a frame. A
render node may join at frame 3, and renders it as one that has rendered
frames 1 and 2 (`tests/render/frontend/session/session_test.cc`). For that,
dicing follows from the frame's view alone, and nothing that a pass computes
depends on the value or the order of an id.

**The names.** OpenUSD shares the prims that a stage places many times, and
names each shared one (`/__Prototype_1`, ...). It names them in the order that
its threads find them, which varies from process to process. Render nodes that
open the same stage must agree on the names. OpenUSD orders them alike only
when `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` is 1, so umbra requires it:

- `main` (`apps/umbra/main.cc`) checks it before `devices`, `render`, `join`
  and `encode`. Otherwise umbra stops with a usage error that says why, and
  how to set it.
- umbra cannot set it. OpenUSD reads each of its settings once, as its
  libraries load, before `main`. A variable set in `main` reaches neither the
  process nor the child that it forks.
- The devcontainer, the deps and release images, every test
  (`umbra_add_test`) and the macro benchmarks set it.

### Threads

oneTBB is the one thread pool of a process ([ADR
0001](adr/0001-onetbb-thread-pool.md)). Two pools would each start a thread per
core, and the threads would push each other off the cores. These share it:

- each CPU device, on an arena bound to its node. An arena is a group of the
  pool's threads that works on one thing;
- the sync, in which Hydra converts many prims at once, and a subdivision mesh
  many faces at once;
- OpenImageIO and Open Image Denoise;
- Open PGL, when it trains a guiding field.

The threads that wait, for a network, a disk or a device, are not the pool's.
umbra starts each of them, and names it for what it does.

The threads of a render node:

| Thread | What it does |
| --- | --- |
| The one that serves the run | Receives the coordinator node's messages |
| `device-<n>` | Commits and renders on one device, for the whole run |
| `frames` | Starts the threads of the devices, and waits for them |
| `frame` | Syncs and commits each frame |
| `films` | Merges and sends the partial films |
| `heartbeat` | Posts a heartbeat every second, from the start of the run |
| `outbox` | Sends every small message posted, such as a request for passes (`include/umbra/network/service/outbox.h`) |
| `stop watch` | Turns SIGINT and SIGTERM into a request to leave the run, in `umbra join`, or to stop the encode, in `umbra encode` (`apps/umbra/stop_signals.h`) |

No device waits for the network. A device that needs passes leaves word, and
goes on: the outbox sends the request. The feeds of a frame share one lock,
which a device holds before and after a step, only to read and update their
state (`src/network/service/frame_feeds.h`). The count of the passes in a host
film is read without the film's lock. So no device waits for another that
hands its film over.

The thread of a GPU sleeps while a step runs, since the module makes the
GPU's context with `cudaDeviceScheduleBlockingSync`. So it takes no core from
the CPU device
([ADR 0071](adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

The threads of a coordinator node:

| Thread | What it does |
| --- | --- |
| The one that runs the render | Answers the render nodes, and folds their films |
| `accept` | Accepts the connections of render nodes |
| `cancel watch` | Looks for Ctrl-C while the stage opens, until the first round |
| `training`, one per round of a learning phase | Trains the guided frame's guiding field on the round's light samples, so that the thread that runs the render goes on answering |
| `heartbeat` | Posts the heartbeats to the outboxes |
| `outbox`, one per render node | Sends what is posted to that render node, so that no other thread waits on a send (`include/umbra/network/service/outbox.h`) |
| `send watch` | Has every outbox look for a send that no longer moves |
| `write` | Writes a frame while the next one renders |
| `checkpoint` | Writes the periodic checkpoints |
| `announcer` | Announces the cluster, with `--cluster` |
| `stderr-relay` | Passes on what the forked render node writes, when it writes through its parent |

Two more run in either process:

- `progress`, one for each phase whose progress shows. It draws the line.
- `wait sampler`, while a phase reads or writes files, or devices render. It
  looks at the other threads, every 10 ms or every 100 ms, to find waits that
  the kernel's counters miss ([ADR
  0076](adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md)). A
  render node's heartbeat carries what it found ([ADR
  0077](adr/0077-a-hello-names-the-render-nodes-host.md)).

**What a thread does first.** Some state belongs to one thread alone. So each
thread that umbra starts, and each thread that enters the arena of a CPU device
or of the main thread, sets it up (`include/umbra/base/thread/thread_setup.h`):

- how it computes with numbers very close to zero: they become zero, since
  they are slow;
- the stack on which a crash is reported;
- its name, which `top -H`, a debugger and the thread stacks show. The threads
  of oneTBB's pool are `tbb-worker-<n>`. One that has only served an arena
  that umbra does not watch, such as a library's, keeps the name `umbra`, and
  has no stack for a crash report. The main thread keeps the program's name.

`umbra render` forks its render node before any thread starts, oneTBB's
included. Each of the two processes starts its own threads after the fork.
[A render](#a-render) says why.

### Safety

C++ lets a program read memory that is gone, or share data between threads
with no lock, and says nothing. umbra finds such mistakes in three ways: as it
compiles, as its tests run, and as it runs.

**As it compiles**, the compiler and the analyzers check:

- that no buffer is read without a check, outside regions that a `// SAFETY:`
  comment justifies;
- lifetimes and nullability, which annotations declare;
- the locks, and the order of two locks that one function takes, by Clang's
  Thread Safety Analysis;
- that every conversion that can lose a value is explicit.

**As its tests run**, sanitizers find what the compiler cannot see: bad memory
accesses, undefined behavior, data races, and a wait on the hot path. CI runs
them every night and on a release.

**As it runs**, assertions check what no type expresses
([ADR 0059](adr/0059-invariants-no-type-expresses-are-asserted.md)):

- `UMBRA_ASSERT` checks an invariant between structures, such as that a render
  node holds the passes that the ledger says it holds. It is on in every
  build. A broken one ends umbra with its line and a crash report. Otherwise,
  a frame could be wrong in silence, or a run could hang.
- `UMBRA_DEBUG_ASSERT` is for the hot path, and a Release build leaves it out.
  The rendering modules state their contracts with it, as `UMBRA_EXPECTS` and
  `UMBRA_ENSURES`: a uniform number lies within [0, 1], a direction has the
  length 1, a density is above 0, a value is finite.

**Input from outside** is checked, and never asserted. ClusterFuzzLite gives
umbra's own parsers a great many made-up inputs, to find one that breaks them:

| Where the bytes come from | What is fuzzed |
| --- | --- |
| The network | The mDNS records; the framing and the handshake of a connection, the cluster token's messages included; the messages of a run |
| Files | The photometry and the TILT data of IES profiles; the parts of a checkpoint |

[CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules) holds the rules, and lists
the [fuzz targets](../CONTRIBUTING.md#fuzz-targets).
[docs/security.md](security.md) holds the security requirements, the threat
model and the assurance case.

### Formats that outlive a build

Most of umbra's formats are free to change. A cluster runs one build, and the
handshake refuses another ([ADR
0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)). So the protocol has no
version, and a change to its messages takes nothing but a new build ([ADR
0057](adr/0057-the-protocol-has-no-version-of-its-own.md)).

A few formats are read by another build, or by another program, than the one
that wrote them. They stay still from one build to the next, and a change to
one is a decision of its own. A change is two-way when it can be undone at no
cost to anyone, and one-way when it cannot:

| Format | Read by | Where | A change |
| --- | --- | --- | --- |
| The greeting's layout: the frame's header, the numbers of `kHello` and `kWelcome`, and the greeting's magic, role, render node id and build, then a hello's host ([ADR 0077](adr/0077-a-hello-names-the-render-nodes-host.md)) | Every build, to refuse another naming both. A build of 0.5.0 or earlier reads a hello with a host as no greeting | `include/umbra/network/transport/frame.h`, `include/umbra/network/transport/message.h` | One-way. Builds on either side of the change no longer refuse each other clearly |
| The mDNS service type, `_umbra._tcp` | Every build that browses the link | `include/umbra/network/discovery/cluster.h` | One-way. A render node no longer finds a coordinator node of an earlier build |
| The TXT keys of a coordinator node's build, `version` and `commit` ([ADR 0070](adr/0070-the-txt-record-says-the-build.md)) | People and their scripts, through `avahi-browse`. No program of umbra's reads them | `include/umbra/network/discovery/cluster.h` | Two-way. No build reads them |
| The run directory's file names: `checkpoint.<frame>`, `stats.<frame>.json`, and the directory's own, `<a>-<b>` or `<a>-<b>x<step>` | penumbra, which reads a task's run directory ([ADR 0056](adr/0056-a-tasks-run-directory-decides-its-state.md)) | `src/coordinator/directory/`, `src/coordinator/checkpoint/`, `apps/umbra/stats_report.cc`, `apps/penumbra/penumbra/commands/run_directory.py` | Two-way. penumbra is released with umbra |
| The stats file's schema, its `schema` field | Scripts, run after run, and `umbra stats` of the same build | `apps/umbra/stats_report.cc`, [apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#reporting-a-renders-figures) | Two-way. `schema` is 1 while umbra is 0.X.Y, and a change keeps it. From 1.0, a change other than a new field bumps it |
| The schema of the movies' figures, `stats.encode.json` | Scripts, and `umbra stats` of the same build | `src/movie/encode_stats.cc`, [apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#the-figures-of-the-movies) | Two-way, as the stats file's |
| The schema of the denoise's figures, `stats.denoise.json` | Scripts, `umbra stats` of the same build, and `umbra denoise`, which joins its frames into the file that an earlier command wrote | `src/denoise/denoise_stats.cc`, [apps/umbra/diagnostics.md](../apps/umbra/diagnostics.md#the-figures-of-the-denoise) | Two-way, as the stats file's. A file that another build wrote in another form is refused, and the user removes it |

Two formats look as if they belonged here, and do not:

- **A checkpoint.** A resume demands the build that wrote the checkpoint ([ADR
  0026](adr/0026-a-run-is-suspended-to-a-checkpoint.md)). penumbra pins each
  job's image by digest, so that the job's resumes run that build ([ADR
  0055](adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md)).
- **The line of `umbra render --dry-run`.** penumbra reads it from its own
  release, and refuses another build's.

### Builds and CI

Developers and CI run the same commands, so what passes on one side passes on
the other. They run them through forge (`python3 -m forge`, `forge/`). forge
has one command per domain, such as build, check, bench, image or release. An
option selects each other way to run it, such as `check --all` or
`bench --compare`. One table (`forge/commands.py`) holds the commands and their
options. The command line, its help and the bash completion are written from
it.

A full check takes long, so three things cut the work of a small change:

- **Fewer tests.** `check --since BASE` runs only the tests that a change can
  affect (`forge/test_selection.py`). It follows the include graph from the
  changed files to the targets that compile them (`checks/affected.py`). From
  there, it follows CMake's target graph to the tests that depend on them. It
  helps a developer, and is never the gate.
- **Fewer jobs.** CI sees the repository as a table of components, each with
  its paths and the checks that a change to it needs (`forge/changes.py`). So
  a change of documents builds nothing.
- **Less work per job.** Every CMake preset compiles through ccache, so a build
  recompiles only the files whose source, flags or compiler changed. CI keeps
  that cache between runs, and clang-tidy's results too
  (`checks/clang_tidy_cache.py`). umbra's own rules, such as "no parameter is
  a bool", are custom checks of clang-tidy in `.clang-tidy`. So clang-tidy
  parses each translation unit once for its checks and the rules together,
  and its cache keeps what each run printed, the rules' warnings included
  (`checks/umbra_rules.py`). Each compile loads the standard library's
  headers precompiled, parsed once per build
  (`cmake/UmbraPrecompiledHeaders.cmake`).

CI runs in the deps image, which holds the toolchain and the dependencies. It
checks more as a change moves on:

| When | What runs |
| --- | --- |
| A pull request into `develop` | The debug build with every test, on amd64, and the lint of what it changes, when its components need them. No sanitizer. |
| A push to `develop` | The debug build with every test, on both architectures, when its components need it. |
| Every night, when `develop` holds more than documents since the last night that passed | Every check: every test in the debug and release builds and under each sanitizer, on both architectures, the lint of every file, the fuzzing, and the scan for known vulnerabilities. A night that fails opens an issue. |
| A release pull request into `main` | Every check too. |

Every test and every CI job has a time limit, so a hang ends it. The coverage
and the benchmarks inform, and gate nothing.

A check reports each failure as prose on stderr. With `lint --json`, it also
reports it as a JSON record of its file, line, rule and message. Both come from
one structured failure (`checks/report.py`). `check --junit` has ctest write a
JUnit report. A job that fails turns these into its summary, and keeps them as
artifacts.

These documents hold the details:

- CONTRIBUTING.md holds the commands and the tests' limits
  ([Daily commands](../CONTRIBUTING.md#daily-commands),
  [Testing policy](../CONTRIBUTING.md#testing-policy));
- maintaining.md holds the jobs, their caches and the dependencies
  ([Continuous integration](maintaining.md#continuous-integration),
  [Third-party dependencies](maintaining.md#third-party-dependencies));
- [bench/README.md](../bench/README.md) holds the benchmarks.

### Code that teaches

umbra is also a way to learn how a renderer works, so its code teaches what it
implements ([ADR 0020](adr/0020-code-teaches-rendering-theory.md)). Each C++
file opens with a description that explains the problem, the idea and the
theory. Each concept that several files share has one owner file, which
explains it in full, and the others point at it. [GLOSSARY.md](../GLOSSARY.md)
names the owner of each.

Every comment and document is plain and in the present tense. A newcomer
understands it on the first read: the answer comes first, and plain words come
before the formula
([ADR 0072](adr/0072-comments-and-documents-are-plain-and-say-what-is.md)). The
rules are in [Documentation](../CONTRIBUTING.md#documentation) and
[Writing](../CONTRIBUTING.md#writing).
