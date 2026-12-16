# Umbra

Umbra is a physically based path tracer. This glossary fixes the language of its domain.

## Contents

- [Devices](#devices)
- [Distributed renders](#distributed-renders)
- [The render farm](#the-render-farm)
- [What umbra renders](#what-umbra-renders)
- [Rendering](#rendering)
- [Geometry](#geometry)
- [Color](#color)
- [Acronyms](#acronyms)

## Devices

**Device**:
What a render runs on: a CPU NUMA node (`cpu0`, `cpu1`, …) or a GPU
(`gpu0`, `gpu1`, …). In the hot path, it reads only its own memory
(docs/adr/0004-render-devices.md,
docs/adr/0013-devices-render-from-their-own-memory.md).

**Render data**:
What a device builds and renders from: its acceleration structures, and
the buffers it shades from, in its own memory
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Avoid:_ scene

**Render delegate**:
umbra's Hydra render delegate, `src/delegate`, a render node's renderer: its
prims sync the stage into host copies, it commits them to every device of
the render node, and it renders each render product through a render pass
of its own
(docs/adr/0012-umbra-is-a-hydra-renderer.md,
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md,
docs/adr/0035-only-the-render-node-renders.md).

**Session**:
A stage a render node opened for rendering: the render delegate rendering
it frame by frame on the render node's devices, from the stage's load to
the run's end (docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Host copy**:
What a prim of the render delegate converts its sync into, in umbra's
types, and holds until every device has committed the frame it was synced
for (docs/adr/0013-devices-render-from-their-own-memory.md).
_Avoid:_ scene, render data

**Change set**:
The prims added, updated and removed since the last commit, by id, with
what changed in each (docs/adr/0013-devices-render-from-their-own-memory.md).

**Commit**:
The hand-off of a frame's change set to a device, which applies it to its
render data once the render node commits the frame, as its coordinator
announces it
(docs/adr/0013-devices-render-from-their-own-memory.md,
docs/adr/0036-frames-render-one-after-another.md).

**Ledger**:
The render delegate's record of what the devices hold after the last
commit: every prim, by kind, under its dense id. The next change set is the
difference between the host copies and it
(docs/adr/0013-devices-render-from-their-own-memory.md).

**Committer**:
The part of the render delegate that builds each frame's change set, by
comparing the host copies with the ledger, and updates the ledger to match
(docs/adr/0013-devices-render-from-their-own-memory.md).

**Frame parameters**:
What a device receives for each render product of a frame besides render
data: the frame's number in the run, the shutter, the active camera, the
image (its resolution, data window, pixel aspect ratio and how the aperture
conforms to it), whether it renders motion blur and depth of field, the
samples per pixel and the render buffers to fill
(docs/adr/0013-devices-render-from-their-own-memory.md).

**Sample pass**:
One sample of every pixel of a render product's data window; pass s draws
sample s of each pixel's sequence at the frame. The unit of work devices
take, in batches, from the counter they share while the product renders,
until the product's samples per pixel are taken
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

**Batch**:
Consecutive sample passes a device takes at once and renders over the whole
data window before it takes more, as many as it renders in about 100 ms;
between two batches, off the hot path, it may copy its device film or stop
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
_Avoid:_ tile, which is the part of a batch one CPU thread renders

**Tile**:
A square of pixels of a batch's data window, which one thread of a CPU
device renders through every pass of the batch before it takes another. It
is inside a device: devices share passes, never tiles, and a GPU has none
(docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Avoid:_ bucket; tile for a batch

**Hot path**:
The integrator: what a device repeats for every sample, from generating a
pixel's camera ray to returning its color into the device film. Nothing on it
allocates. How a device divides a batch of sample passes among its threads,
and what it does between two batches, is not on it
(docs/adr/0003-no-allocations-on-the-hot-path.md).

**Wavefront path tracer**:
umbra's integrator: a path tracer split into wavefront stages joined by
path queues, each wavefront stage processing a whole path queue at a time.
A GPU device runs one wavefront over the whole data window, a CPU device
one in each thread, over a tile; the math of a path is the same code on both
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Avoid:_ megakernel, which runs a path's every step in one function

**Wavefront stage**:
One step of the wavefront path tracer, run over a whole path queue:
generating camera rays, intersecting, shading, tracing shadow rays, or
accumulating into the device film. What it computes for one path is written once
for CPU and GPU devices, except intersection (Embree, OptiX) and OSL
shading; how it runs over the queue is each backend's
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Avoid:_ stage alone, which is the USD stage; kernel, which is a GPU's

**Path queue**:
The paths waiting for a wavefront stage, each with its state (its ray,
throughput, wavelengths and bounce), in the device's own memory, allocated
outside the hot path: on a GPU, queues of a fixed capacity that the whole
device shares; on a CPU, a buffer of each thread's own, which holds a tile's
paths
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Avoid:_ queue alone, which is the render farm's

**Direct light**:
The light that goes from a light to a surface without meeting another
surface on the way, and from there on along the path
(include/umbra/integrator/direct_light.h).

**Indirect light**:
The light that reaches a surface by way of other surfaces. A path follows it
by going on from each surface in a direction its BSDF draws
(include/umbra/integrator/indirect_light.h).

**Throughput**:
What a path carries from the camera to its current vertex, β: the product of
f |cos θ| over the hero's density at each vertex, per wavelength. The light a
path finds is multiplied by it
(include/umbra/integrator/path_throughput.h).

**Hero ratios**:
The ratios, per wavelength, of the product of a path's densities to the
hero's. A path carries them, and divides its light by their mean, so that the
spectral MIS weighs the whole path
(docs/adr/0068-densities-are-typed-by-their-measure.md,
include/umbra/sampling/hero_ratios.h).

**Russian roulette**:
Ending a path at random, with a probability that follows the light it may
still carry, and dividing the throughput of the paths that go on by the
probability they had to. It keeps the estimate's mean, without a fixed number
of bounces (include/umbra/integrator/path_throughput.h).

**Shadow ray**:
A ray from a surface to a point on a light. The light reaches the surface only
if the ray meets nothing in between
(include/umbra/integrator/direct_light.h).

**Power**:
All the light that a Light sends out, in lumens: its luminance, added up over
its area and over the directions. A device chooses which light to sample in
proportion to it (include/umbra/light/emitter.h).

**Film**:
What umbra's three films share: the running mean, in float32, of the
samples of every render var over a render product's data window, with each
pixel's count of those samples, laid out by a film layout
(include/umbra/device/film_layout.h). It holds light as CIE XYZ, which becomes
ACEScg once the product film is folded (include/umbra/render/film_color.h).
Films merge and fold each pixel weighted by its counts, each render var as
its fold kind says
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
Say which of the three films is meant whenever it matters.

**Device film**:
The film of the samples one device has rendered of a render product since
its last hand-over, with the ranges of passes it holds. It lives in the
device's own memory, and the host holds a copy of it
(`device::HostFilm`, include/umbra/device/host_film.h).
_Avoid:_ the device's film, local film

**Partial film**:
The device films of one render node merged, each pixel weighted by its
counts, which the render node sends its coordinator every film interval T
(`device::PartialFilms`, include/umbra/device/product_passes.h).
The render node says a partial film is ready, and sends it once the
coordinator grants it (`kFilmSend`). The coordinator grants one partial
film of a product frame at a time, and only once the product film is
started.
_Avoid:_ let a film go

**Product film**:
The fold of every partial film of one product frame, which the coordinator
holds, denoises and writes (`coordinator::ProductFilm`,
include/umbra/coordinator/product_film.h).
_Avoid:_ the product's film, global film, coordinator film

**Fold kind**:
How a render var's plane of a film folds with another film's, pixel by
pixel: as running means, each float alone, or as ranked entries, a pixel's
K keys and their means combined by key and the K highest kept. Each var of
a product's layout declares it, and no fold splits a pixel
(docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).

**Pass ranges**:
Which sample passes a film's means average, as sorted, disjoint half-open
ranges of pass numbers, written with the means, so that a merge of films
copied while the devices render knows exactly the passes it holds.
_Avoid:_ pass count, for which passes

**Display**:
What shows the render products while they render, the whole data window,
the product film after each fold: tev, with `--display`
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

## Distributed renders

**Cluster**:
One coordinator and the render nodes that render for it, named by a string
that both take with `--cluster`
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). Its
machines are one resource, as the literature's cluster is (Pfister, *In
Search of Clusters*): they share each frame's sample passes, so that each
frame renders sooner.
_Avoid:_ farm, for this

**Render farm**:
Machines that each render frames of their own, in runs of their own, with
`--frames=A..B` on each: a task farm (Cole, *Algorithmic Skeletons*), which
renders more frames in an hour but none of them sooner. Its machines may be
clusters.
_Avoid:_ cluster, for this

**Cluster token**:
The secret every machine of a cluster holds, of `UMBRA_CLUSTER_TOKEN` or
`--cluster-token-file`, with which a coordinator and a render node prove to
each other, by challenge and response, that both belong to the cluster; it
never crosses the network
(docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md). A
cluster without one is open to any machine on the network.
_Avoid:_ password, key, secret, for this

**Build**:
One version of umbra built from one commit. Every machine of a cluster runs
the same build, and a run is resumed by the build that suspended it
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).

**Coordinator**:
What orchestrates a render, `umbra render`: it reads the render settings,
hands out blocks of sample passes, folds the partial films into product
films, denoises and writes. It has no devices, runs no sync and holds no
scene while the run renders
(docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).

**Render node**:
A process of umbra that opens the stage itself and renders the blocks of
sample passes its coordinator hands it on its machine's devices, sending
back partial films: `umbra join`, which lives on from one
coordinator of its cluster to the next, or the child of `umbra render`'s
fork, which serves its parent's run alone
(docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
"Node" is never written alone.
_Avoid:_ worker, node, server

**Stage identity**:
What makes two processes render the same scene: the SHA-1 of each layer of
the stage, its value clips' layers and manifests included, by its
identifier, and of the OpenColorIO config its colors
convert through. A coordinator accepts a render node only when the identity
of the stage it opened is its own, and a checkpoint records the layers'
digests (docs/adr/0035-only-the-render-node-renders.md).

**Block of passes**:
A range of sample passes of one product frame that the coordinator hands
one render node at once, as many as the render node renders in its film
interval at the rate measured from its partial films. Its devices take their
batches from its blocks, and it asks for the next block before they run
out (docs/adr/0035-only-the-render-node-renders.md).

**Film interval**:
T: how often a render node sends a partial film of each product frame it
renders, and so how long each of its blocks keeps it busy. The coordinator
chooses it per render node from what its partial films cost it, the
shortest that keeps every render node's partial films within a tenth of its
time, from 1 s to 60 s, and sends it with each block
(docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
_Avoid:_ partial-film interval

## The render farm

**Engine**:
penumbra's daemon, `penumbra engine`, one per render farm: it holds the
queue, the hosts and the history of every invocation in its database, and
serves them over HTTP to the agents and to clients. It never connects to a
host (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Avoid:_ server, scheduler, master

**Agent**:
`penumbra agent`, a container on each host: it introduces the host to the
engine, asks it for work, runs each task it is given as a container of
umbra's release image through the host's podman, sends a heartbeat with
its output, and stops its task after F seconds without the engine
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Avoid:_ worker, daemon, client

**Host**:
A machine of a render farm whose agent runs tasks, one at a time: enabled,
disabled by hand, or quarantined after K faults of its own in a row
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Avoid:_ node, worker, render node, for this

**Job**:
What a user submits to a render farm: a scene and the options of `umbra
render` that choose its frames and where they go, resolved and split into
tasks, and pinned to one image of umbra by digest. A job is not a run: it
is many runs, one per task
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).
_Avoid:_ run, render, for this

**Task**:
A chunk of a job's consecutive frames, rendered as one run,
`umbra render --frames=a..b`, in a run directory of its own, named as
umbra names it, `<a>-<b>` or `<a>-<b>x<step>`: queued, running, completed,
failed, stopped or cancelled. What its run directory holds decides whether
it is queued again (docs/adr/0056-a-tasks-run-directory-decides-its-state.md).
_Avoid:_ chunk, frame, for this

**Invocation**:
One process of a task on one host, a container its agent starts: a task
suspended and resumed, retried, or lost with its host and queued again has
several. Each ends exited, with its exit status, lost, or faulted, when its
host could not run it
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Avoid:_ attempt, execution

**Farm token**:
The secret the engine, its agents and its clients share, sent as a bearer
token on every call of the engine's API, from `PENUMBRA_TOKEN` or a file
only its owner can read
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Avoid:_ cluster token, for this

## What umbra renders

**Prototype**:
Geometry a device holds once, for every instance of it; a mesh that is not
instanced is a prototype with one instance
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Instance**:
A placement of a prototype: its transform, and its own primvars when it
has them (docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Light**:
A UsdLux light, as a device holds it: its shape (sphere, rect, disk, cylinder,
distant or dome) in meters, given by its parameters, its emission, as an
ACEScg color and an optional blackbody temperature, and its transform. It
only emits, lights every instance and has no artistic control
(docs/adr/0010-lights-are-physical.md).
_Avoid:_ light for a mesh light (an emissive mesh)

**Tilt factor**:
What scales one instance of a Light's emission when its IES profile has
TILT data (IESNA LM-63): the profile's multiplying factor at the
inclination of that instance at the frame, the angle between the profile's
nadir, in world space, and the stage's down direction. It is 1 when the
profile has no TILT data, and applies whether or not the profile is
normalized.

**Emissive mesh**:
A mesh whose surface emits light: its emission authored by UsdLux's
MeshLightAPI (a mesh light) or by its material. Its shape is its triangles,
and it reflects light as well as it emits: it is geometry, not a Light.

**Emitter**:
Anything that emits light: a Light or an emissive mesh.

**Limit surface**:
The smooth surface a mesh whose `subdivisionScheme` is not `none` stands
for, of which its points are the cage; umbra renders its triangles,
refined from the cage
(docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
_Avoid:_ subdivision surface for the cage

**Dicing rate**:
The longest, in pixels, an edge of the triangles of a limit surface may
look from the active camera: `umbra:dicingRate` on the render settings,
1 by default (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).

**Source face**:
The polygon of a mesh a triangle comes from, as an index into the mesh's
original faces: per-face texturing (Ptex) maps a hit through it.

**Material network**:
A material as it crosses from Hydra: nodes that are MaterialX nodedef ids or
`.oso` shaders, with their parameters and connections, and no shader code
(docs/adr/0008-materials-cross-as-neutral-networks.md).

**Fallback material**:
An 18% gray diffuse: the material of a prim whose material does not
translate, or that has none and no `displayColor`
(docs/adr/0008-materials-cross-as-neutral-networks.md).

## Rendering

**Render settings**:
The `UsdRender` prim a render uses: its camera, resolution and render
products (docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Render product**:
An image file a render writes, holding render vars
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Render var**:
One quantity per pixel a render product holds, such as the color (`color`)
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Avoid:_ AOV

**Denoised color**:
The render var `denoised`: a render product's color, denoised through
Open Image Denoise from its color, albedo and normal, on the whole image
once the devices have rendered it, with the color's alpha
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Variance**:
The render var `variance`: how uncertain each pixel's color still is, as
the variance of the pixel's mean, which falls toward 0 as its samples
accumulate; `relativeVariance` is that over the square of the mean, the
noise as a share of the pixel's brightness
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Avoid:_ sample variance (the spread of single samples, which does not fall)

**Cryptomatte**:
The render vars `cryptoObject` and `cryptoMaterial`: for each pixel, the K
objects or materials its samples meet first, each by an ID hashed from its
USD path and with its coverage, the share of the pixel's samples that met
it, and a manifest naming every ID, so a compositor picks a matte by name
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Avoid:_ ID matte, object ID pass

**Projection**:
How a camera maps the directions it sees to points of its image: the
thin lens's perspective or orthographic, or a panoramic latlong or fisheye
whose rays leave one point in every direction it covers
(docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md).

**Omni-directional stereo**:
A stereo pair of panoramic images, one product per eye from one camera,
whose rays leave a circle around the eye, each across its own direction,
so that every direction is seen with the eyes apart
(docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md).
_Avoid:_ ODS (in prose), stereo camera

**Shutter**:
The interval of time a frame integrates, from the camera's `shutter:open` to
its `shutter:close`, relative to the frame; none when the render settings
disable motion blur (docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Motion sample**:
The value of a transform or of a mesh's points at one of the equally spaced
times within the shutter, for a prim that moves, or, for motion vectors when
motion blur is disabled, within the frame and the next
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Motion vector**:
The render var `motionVector`: where on screen what a pixel shows is
moving, in pixels per frame toward the next, +X right and +Y up, from the
first hit's velocity at the sample's time, the camera's motion included.

**Run**:
One `umbra render` over its frames, from its first frame to its last,
across every process that resumes it; it is pending, running, suspended,
completed, cancelled or failed
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ job, render for the whole run

**Run directory**:
The directory that holds every file a run writes: its render products, its
checkpoint and its report, at `<root>/<scene>/<settings>/<frames>/`, so
that the tasks of a render farm sharing a root each have their own. What it
holds decides whether a run starts, resumes or is refused
(docs/adr/0030-a-run-writes-into-its-own-directory.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Avoid:_ output directory, render folder

**Frame in progress**:
A frame of a run that is started and not finished: on the coordinator, the
frame whose passes it hands out and folds, and which a checkpoint holds;
on a render node, the frame its devices render, and the next, synced on
the host ahead of them, so a render node has two at most
(docs/adr/0036-frames-render-one-after-another.md).
_Avoid:_ frame in flight

**Checkpoint**:
The one file that holds a run's frame in progress, its product films and the
passes they hold, with the run's identity, from which a suspended or
failed run is resumed; written every 15 minutes while the run renders, and
as it suspends
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Avoid:_ snapshot

**Resume**:
Continuing a suspended or failed run from the checkpoint in its run
directory, which `umbra render` does whenever it finds one there, once the
checkpoint is known to be of the same run: the frames written before it
are skipped, and the frame in progress renders only the passes the
checkpoint lacks
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Avoid:_ restart (a run that starts over from its first frame)

**Suspend**:
Stopping a running run so that it can be resumed: every render node is
asked to stop, its devices finish the batch each renders and it sends its
partial films, and the coordinator writes the checkpoint from its product
films
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ pause, for a run that ends its process

**Cancel**:
Stopping a running run for good: its devices finish the batch each renders,
nothing of its frame in progress is written, and its checkpoint is deleted
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ abort, kill

**Phase**:
One part of umbra's work that it times and reports: loading the stage, the
sync, the commit, for each render product its render, denoise and
write, and the write of each checkpoint; and, in `umbra encode`, measuring
a product's frames and encoding them. Loading the stage happens once; the
sync, the commit and the products' phases once per frame
(docs/adr/0023-phases-are-timed-and-reported.md).
_Avoid:_ stage or step for a phase

**Hint**:
Advice umbra gives at the end of a run when its figures show the render
waited on the system: what was measured, the state of the system that
explains it, and the setting that would lift it, as a value or as the
commands that measure one
(docs/adr/0025-a-run-ends-with-measured-hints.md).
_Avoid:_ suggestion, tip, recommendation

**Movie**:
One HDR10 AV1 file in MP4 that `umbra encode` makes from a sequence of
render products, for people to play
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
_Avoid:_ video, clip, sequence (the frames it is made from)

**Encode**:
Turning the frames of a render product of a completed run into a movie,
finding them in the run directory through the stage's render settings
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md,
docs/adr/0030-a-run-writes-into-its-own-directory.md).
_Avoid:_ export, transcode, render (which makes the frames)

**Reference image**:
An image the repository keeps of a reference scene, `tests/references/`,
rendered on the CPU device by the release build and accepted in review;
the reference tests render the scene again and compare it with the image,
pixel by pixel, within a tolerance (CONTRIBUTING.md, Testing policy).
_Avoid:_ golden image, baseline (which is a benchmark's); reference alone,
beside the reference color space

**Measure**:
What a density is per unit of: solid angle, for a direction; area, for a
point on a surface; or wavelength. A density of one measure becomes one
of another only through the geometry between them, as `ToSolidAngle` takes
an `AreaDensity` to a `SolidAngleDensity`
(include/umbra/sampling/density.h).

**Density**:
How likely a sampling strategy is to draw a sample, per unit of its
measure and in a coordinate space, by which the sample's contribution is
divided; two strategies compare densities of one measure and space only.
`SolidAngleDensity`, `AreaDensity` and `WavelengthDensity` are the three
types of it, and a `SpectralDensity` the four a path's wavelengths give one
sample (docs/adr/0068-densities-are-typed-by-their-measure.md).
_Avoid:_ PDF, for this, outside citations; pdf; probability, which is a
discrete choice's

**Probability**:
How likely a discrete choice is, of a light or of a lobe: a number in
[0, 1], per unit of nothing. Times the density of what is drawn after the
choice, it gives the sample's density (include/umbra/sampling/density.h).
_Avoid:_ density, for this

**Delta**:
What a strategy that draws a single sample, with no density, has instead
of one: a point light, a distant light of angle 0, a perfectly specular
lobe. Only that strategy can draw the sample, and its MIS weight is 1. A
`SampledDensity` is a density or a `Delta`
(include/umbra/sampling/sampled_density.h).

## Geometry

**Coordinate space**:
A frame, an origin and three right-handed axes in meters, in which a
point, a vector or a normal is given by its coordinates. umbra has six:
world, object, camera, light, dome and shading
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Avoid:_ coordinate system, frame of reference, basis

**World space**:
The stage's frame once its units are meters, in which every prim is placed
and every ray of a render travels.

**Object space**:
A prototype's own frame, in which its points are authored; each instance
places it in world space.
_Avoid:_ local space, model space

**Camera space**:
The camera's frame: its origin at the center of the lens, looking down its
−Z axis, +X to the right of the image and +Y up.
_Avoid:_ view space, eye space

**Light space**:
A light's own frame, in which its shape is centered at the origin.

**Dome space**:
The frame of a dome light's texture, its top pole along +Y, in which the
directions its texture is looked up with are given. The dome's orientation
carries it into the dome's light space, aligning its pole with the stage's
up axis when the stage asks for it.

**Shading space**:
The frame of a surface at a point, its normal along an axis, in which a
BSDF is written.
_Avoid:_ tangent space, for this

**Point**:
A position in a coordinate space. Two points do not add; their difference
is a vector.

**Vector**:
A displacement in a coordinate space, of any length: the difference of two
points, or a ray's direction before it is normalized. A transform carries
it without the translation.

**Direction**:
A vector of unit length: made by normalizing a vector, which gives its
length too, or by a construction that checks it. A cosine is taken between
directions and normals only. A transform carries it as a vector, and its
image is a vector, since the transform may scale it.

**Ray parameter**:
How far along a ray a point lies, t in o + t·d, in lengths of the ray's
direction d: a distance in meters only when d is a direction, of unit
length.
_Avoid:_ distance, for a ray whose direction may have any length

**Normal**:
The unit vector perpendicular to a surface at a point. A transform carries
it by the inverse transpose of its linear part, so that it stays
perpendicular to the surface, not as it carries a vector.

**Transform**:
An affine map from one coordinate space to another, for row vectors, which
carries the points, vectors and normals of the one into the other; two
compose left to right
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Avoid:_ matrix, for this

**Quantity**:
A number with its unit, such as an angle in radians, a length in meters, a
duration or a size in bytes; quantities of one unit add and compare, and
change unit only through a named conversion
(docs/adr/0069-quantities-carry-their-unit.md).

**Index**:
A position in an ordered sequence of one kind, a frame, a pass or a render
product, which steps and orders; the difference of two is a count
(docs/adr/0069-quantities-carry-their-unit.md).

**Count**:
How many of one kind there are, samples per pixel or passes; counts of
different kinds do not mix
(docs/adr/0069-quantities-carry-their-unit.md).

## Color

**Reference color space**:
ACEScg: the color space of every color value in render data, and of every
texel once the renderer reads it
(docs/adr/0007-spectral-rendering-from-acescg.md).

**Spectral uplift**:
The conversion of an ACEScg color into a spectrum the renderer samples per
wavelength, scaled by its spectral kind: reflectance, unbounded or
illuminant (docs/adr/0007-spectral-rendering-from-acescg.md,
include/umbra/spectrum/uplift.h).

**Hero wavelength**:
The wavelength a path draws, which leads the three others it carries, each a
quarter of the visible range after the one before
(docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md,
include/umbra/spectrum/wavelengths.h).

**Observer**:
The CIE 1931 2° standard observer: the response of an eye to each
wavelength, through which the light of a path is reduced to CIE XYZ
(include/umbra/spectrum/observer.h).

**White**:
The spectrum whose color is ACEScg's (1, 1, 1), that of daylight near
6000 K: what a reflectance is seen under when its color is authored, and
what an illuminant's uplift is scaled by (include/umbra/spectrum/observer.h).

## Acronyms

What the acronyms and abbreviations of umbra's documents and code stand
for. Where umbra has a term of its own for the concept, the entry names it.

**AABB**:
Axis-aligned bounding box: the smallest box, with faces parallel to the
axes, that holds a piece of geometry; every node of a BVH holds one
(include/umbra/device/accel_update.h).

**ABI**:
Application binary interface: how compiled code calls other compiled code,
its calling convention, type layouts and symbol names.

**ACES**:
Academy Color Encoding System: the Academy of Motion Picture Arts and
Sciences' framework of color spaces and transforms for film and television.

**ACEScg**:
The ACES color space for computer graphics: linear, on the AP1 primaries,
with the ACES white point, near D60. It is umbra's reference color space.

**ACLE**:
Arm C Language Extensions: the intrinsics and macros through which C and
C++ reach Arm instructions and system registers, such as the FPCR.

**ACM**:
Association for Computing Machinery: the society that publishes TOG and
holds SIGGRAPH.

**ADR**:
Architecture decision record: one decision about how umbra is built, with
its context and its consequences, in `docs/adr/`.

**AOV**:
Arbitrary output variable: a quantity per pixel a renderer writes besides
its color; Hydra binds render buffers by AOV name. umbra says render var.

**AP1**:
ACES primaries 1: the red, green and blue primaries of ACEScg.

**Ar**:
Asset resolution: OpenUSD's library that resolves an asset path, such as a
texture's or an `.oso` shader's, to the file it names.

**ASan**:
AddressSanitizer: a compiler instrumentation that stops a program at an
out-of-bounds access, a use after free or a leak.

**AV1**:
AOMedia Video 1: the royalty-free video codec of the Alliance for Open
Media, which libaom encodes; the codec of a movie.

**AVX2, AVX-512**:
Advanced Vector Extensions 2 and 512: x86 SIMD instruction sets on 256-bit
and 512-bit registers.

**BLAS**:
Bottom-level acceleration structure: the BVH over one prototype's
triangles, or one shaped light's single primitive, in its object space,
which the TLAS places once per instance. A device keeps, refits or
rebuilds each at a commit (include/umbra/device/accel_update.h): Embree's
geometry scenes on a CPU device, OptiX's GASes on a GPU.

**BMI2**:
Bit Manipulation Instruction Set 2: x86 instructions on the bits of an
integer, part of `x86-64-v3`.

**BOLT**:
Binary Optimization and Layout Tool: LLVM's optimizer that reorders the
code of a linked binary from a profile of its runs.

**BRDF**:
Bidirectional reflectance distribution function: the reflective half of a
BSDF (src/delegate/material.h).

**BSDF**:
Bidirectional scattering distribution function: how much of the light
arriving at a surface point from one direction leaves it in another, by
reflection or transmission (src/delegate/material.h).

**BT.709, BT.2020, BT.2100**:
ITU-R Recommendations of the BT series (broadcasting service, television),
also written Rec.709, Rec.2020 and Rec.2100: the color spaces of HD
television, of UHD television's wide gamut, and of HDR television, whose
PQ encoding a movie uses.

**BTDF**:
Bidirectional transmittance distribution function: the transmissive half
of a BSDF (src/delegate/material.h).

**BVH**:
Bounding volume hierarchy: a tree of AABBs over geometry, through which a
ray finds what it hits without testing every triangle. A CPU device's
acceleration structures are BVHs, and so are OptiX's GAS and IAS on a GPU
(include/umbra/device/accel_update.h).

**CCCL**:
CUDA Core Compute Libraries: the C++ libraries of the CUDA toolkit (Thrust,
CUB and libcu++).

**CDI**:
Container Device Interface: the specification by which a container runtime
gives a container its host's devices, such as its GPUs.

**CI**:
Continuous integration: the GitHub Actions workflows that build and check
every pull request.

**CIE**:
Commission Internationale de l'Éclairage, the International Commission on
Illumination. Its 1931 standard observer defines the XYZ color space, from
which every RGB color space is built, and the xy chromaticities its
primaries and white points are given in.

**CLF, CTF**:
Common LUT Format, of the Academy, and Color Transform Format, its
OpenColorIO superset: files that hold a chain of color transforms.

**CTA-861**:
The Consumer Technology Association's standard for uncompressed video over
digital interfaces; its part 3, CTA-861.3, defines MaxCLL and MaxFALL.

**CUDA**:
NVIDIA's platform and C++ dialect for programs that run on its GPUs;
originally Compute Unified Device Architecture.

**D60, D65**:
CIE daylight illuminants of about 6000 K and 6504 K, used as white points:
D60 is near the ACES white point, D65 is that of sRGB, BT.2020 and P3-D65.

**DAZ**:
Denormals are zero: a floating-point mode that reads subnormal inputs as
zero (include/umbra/core/floating_point.h).

**DCC**:
Digital content creation: an application artists build scenes in, such as
Houdini, Maya or Blender.

**DCO**:
Developer Certificate of Origin: the statement, in `DCO`, that a
contributor signs off on each commit, with `git commit -s`.

**DNS-SD**:
DNS-based service discovery (RFC 6763): finding the instances of a service
through their PTR, SRV and TXT records. Over mDNS, a render node finds its
coordinator by it
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

**DOI**:
Digital object identifier: the persistent identifier of a paper, resolved
at `https://doi.org/`.

**DSSE**:
Dead Simple Signing Envelope: the format of a signed attestation, which
holds an in-toto statement and its signatures.

**EGSR**:
Eurographics Symposium on Rendering: the yearly conference on rendering of
the Eurographics association.

**ELF**:
Executable and Linkable Format: the file format of Linux executables and
shared libraries.

**EXR**:
OpenEXR: the high dynamic range image file format, of floating-point
channels in one or several parts, that render products and checkpoints are
written in.

**F16C**:
x86 instructions that convert between 16-bit and 32-bit floats.

**FMA**:
Fused multiply-add: `a × b + c` in one instruction, rounded once.

**FNV-1a**:
Fowler–Noll–Vo hash, variant 1a: a fast, non-cryptographic hash of bytes.

**FPCR**:
Floating-point control register: the arm64 register of a thread that sets
its rounding and its FTZ mode (include/umbra/core/floating_point.h).

**FTZ**:
Flush to zero: a floating-point mode that writes subnormal results as zero
(include/umbra/core/floating_point.h).

**GAS**:
Geometry acceleration structure: OptiX's BLAS, a BVH over the triangles
of a prototype (src/device/gpu/backend/accel.h).

**GHCR**:
GitHub Container Registry, `ghcr.io`: where umbra's container images are
published.

**HDR**:
High dynamic range: images and displays whose luminance reaches far beyond
a paper white, as opposed to SDR.

**HDR10**:
The HDR video format of a movie: 10-bit PQ on BT.2020 primaries, with the
static metadata of SMPTE ST 2086 and CTA-861.3
(include/umbra/movie/hdr10.h).

**HMAC**:
Hash-based message authentication code (RFC 2104): a tag computed from a
secret key and a message, through a hash. A coordinator and a render node
prove that they hold the cluster token by the HMAC-SHA-256 of each other's
challenge (include/umbra/cluster/token.h).

**HPG**:
High-Performance Graphics: the yearly conference on the performance of
graphics systems and algorithms.

**I3D**:
ACM SIGGRAPH Symposium on Interactive 3D Graphics and Games.

**IAS**:
Instance acceleration structure: OptiX's TLAS, a BVH over the instances,
each pointing at its prototype's GAS (src/device/gpu/backend/accel.h).

**IES**:
Illuminating Engineering Society: the North American lighting society. An
IES profile is a file in its LM-63 format, which a light's
`shaping:ies:file` names (src/delegate/ies_profile.h).

**IESNA**:
Illuminating Engineering Society of North America: the IES's former name,
under which LM-63 was first published.

**IETF**:
Internet Engineering Task Force: the body that publishes the internet's
standards as RFCs.

**ISA**:
Instruction set architecture: the instructions a processor runs, such as
x86-64 with AVX2, or arm64 with NEON.

**ISOBMFF**:
ISO base media file format (ISO/IEC 14496-12): the structure of boxes MP4
files are made of.

**ISPC**:
Intel Implicit SPMD Program Compiler: the compiler of Open Image Denoise's
CPU kernels, which runs one instance of a program per SIMD lane.

**IWYU**:
Include what you use: the rule, and its tool, that a file includes the
header of every name it uses, and no other.

**JCGT**:
Journal of Computer Graphics Techniques: an open-access journal of
practical rendering methods.

**LFS**:
Git Large File Storage: a Git extension that keeps large files outside the
repository, by pointer.

**LM-63**:
The IES standard file format for photometric data (ANSI/IES LM-63-19), in
which an IES profile is written; LM names the IES's series of lighting
measurement documents (src/delegate/ies_profile.h).

**LPE**:
Light path expression: a regular expression over the events of a light
path, the source of a render var whose `sourceType` is `lpe`
(include/umbra/render/render_vars.h).

**LTO**:
Link-time optimization: optimizing across translation units when the
program is linked; the release preset uses it.

**MaxCLL, MaxFALL**:
Maximum content light level and maximum frame-average light level
(CTA-861.3): the brightest pixel of a movie and the brightest mean of one
of its frames, in cd/m², which an HDR10 player reads to tone-map it.

**mDNS**:
Multicast DNS (RFC 6762): DNS questions and answers sent to every host on
the local link, with no DNS server. A coordinator announces its cluster by
it (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

**MIS**:
Multiple importance sampling: combining samples drawn from several
distributions, each weighted by how well its distribution suits it; it
compares densities of one measure
(docs/adr/0068-densities-are-typed-by-their-measure.md).

**MP4**:
MPEG-4 Part 14 (ISO/IEC 14496-14): the file format, on ISOBMFF, that holds
a movie.

**MPI**:
Message Passing Interface: the standard interface of programs that run
across the machines of a cluster.

**MXCSR**:
The control and status register of x86 SSE: it sets a thread's rounding
and its FTZ and DAZ modes (include/umbra/core/floating_point.h).

**NDC**:
Normalized device coordinates: positions on an image or a screen window,
scaled so the window spans 0 to 1 on each axis
(include/umbra/camera/camera_rays.h). Not a coordinate space: the camera's
projection onto its image is not affine.

**NEON**:
Arm's SIMD instruction set on 128-bit registers, Advanced SIMD; a name, not
an acronym.

**NTSC**:
National Television System Committee: its color television slowed frame
rates by 1000/1001, so that 24 frames per second became 23.976.

**NUMA**:
Non-uniform memory access: a machine whose memory is split among nodes,
each closest to its own cores. A CPU device is one NUMA node.

**OBU**:
Open bitstream unit: the unit an AV1 stream is made of, a header and its
payload.

**OCI**:
Open Container Initiative: the specifications of container images and
runtimes that umbra's images follow.

**OCIO**:
OpenColorIO: the library of color transforms; `$OCIO` names its config.

**OIDC**:
OpenID Connect: an identity layer over OAuth 2.0; a GitHub Actions job
proves its identity by an OIDC token when it signs a release.

**OIDN**:
Intel Open Image Denoise: the library that denoises a render product's
color into its denoised color.

**OIIO**:
OpenImageIO: the library that reads and writes umbra's images.

**OpenSSF**:
Open Source Security Foundation: the foundation whose Best Practices badge
umbra holds.

**OSL**:
Open Shading Language: a language of shaders for path tracers; an `.oso`
file is a shader compiled by `oslc`.

**P3, P3-D65**:
The wide color gamut of DCI-P3, from the Digital Cinema Initiatives, here
with the D65 white point: the mastering display of a movie.

**PBRT**:
Physically Based Rendering: From Theory to Implementation, by Pharr, Jakob
and Humphreys, and its renderer, pbrt.

**PCIe**:
PCI Express (Peripheral Component Interconnect Express): the bus that joins
a GPU to its host's CPU and memory.

**PDF**:
Probability density function: in a Monte Carlo estimator, the density with
which a sample is drawn, by which its contribution is divided
(include/umbra/sampling/sampler.h). umbra says density.

**PMJ02**:
Progressive multi-jittered (0, 2) sequence: the sequence a pixel's samples
are drawn from, well spread at every prefix
(include/umbra/sampling/sampler.h).

**PQ**:
Perceptual quantizer (SMPTE ST 2084): the transfer function of HDR10, which
encodes absolute luminance, up to 10000 cd/m², in steps the eye cannot
tell apart (include/umbra/movie/hdr10.h).

**PSI**:
Pressure stall information: the share of time Linux reports that tasks
stalled waiting for CPU, memory or IO, per system and per cgroup
(include/umbra/core/io_wait.h).

**PTR, SRV, TXT**:
DNS records: a PTR (pointer) record names an instance of a service, an SRV
(service) record its host and port, and a TXT (text) record its
attributes (RFC 6763).

**PTX**:
Parallel Thread Execution: NVIDIA's virtual instruction set, which its
driver compiles to a GPU's SASS when a module is loaded.

**QUIC**:
A transport protocol over UDP, with streams and built-in encryption
(RFC 9000); a name, not an acronym.

**RDMA**:
Remote direct memory access: one machine's network card reading or writing
another machine's memory without either machine's CPU.

**RFC**:
Request for Comments: the IETF's numbered documents, the internet's
standards among them.

**RSS**:
Resident set size: the memory of a process held in RAM; a run reports the
host's peak RSS.

**RTSan**:
RealtimeSanitizer: a compiler instrumentation that stops a program when a
function declared `[[clang::nonblocking]]` allocates, locks or makes a
blocking call.

**RTTI**:
Run-time type information: the type data `dynamic_cast` and `typeid` read;
umbra's code is built without it, except its bridges and its render
delegate.

**SAH**:
Surface area heuristic: the expected cost of tracing a ray through a BVH,
from the surface areas of its nodes; the standard measure of a tree's
quality (include/umbra/device/accel_update.h).

**SARIF**:
Static Analysis Results Interchange Format: the JSON format of the results
GitHub's code scanning reads.

**SASS**:
NVIDIA's native instruction set of one GPU architecture, to which PTX is
compiled.

**SBOM**:
Software bill of materials: the list of every component of a release and
its license, written in SPDX.

**SBT**:
Shader binding table: OptiX's table of records, each a program's header and
its data, from which a ray's hit picks the program that shades it
(src/device/gpu/backend/pipeline.h).

**SDR**:
Standard dynamic range: images and displays of a conventional range of
luminance, up to a paper white of about 100 cd/m².

**SHA-1**:
Secure Hash Algorithm 1, with a 160-bit digest: the hash of each layer in
a stage identity (include/umbra/render/stage_identity.h).

**SHA-256**:
Secure Hash Algorithm 2 with a 256-bit digest: the hash that pins a
download.

**SIGGRAPH**:
The ACM's Special Interest Group on Computer Graphics and Interactive
Techniques, and its yearly conference, whose papers appear in TOG.

**SIMD**:
Single instruction, multiple data: one instruction applied to every lane of
a vector register, such as AVX2's or NEON's.

**SLSA**:
Supply-chain Levels for Software Artifacts: the framework whose build
provenance a release attests, which says what workflow built it from what
commit.

**SMPTE ST 2084, ST 2086**:
Standards of the Society of Motion Picture and Television Engineers: ST 2084
defines PQ, and ST 2086 the metadata of a mastering display, its
primaries, white point and range of luminance.

**SPDX**:
Software Package Data Exchange: the standard identifiers of licenses, which
every file declares in its `SPDX-License-Identifier` header, and the format
of an SBOM.

**sRGB**:
Standard RGB (IEC 61966-2-1): the BT.709 primaries with the D65 white point
and an encoding near a gamma of 2.2; the usual color space of 8-bit
textures.

**SSE**:
Streaming SIMD Extensions: the x86 SIMD instruction sets on 128-bit
registers, whose control register is the MXCSR.

**TBB**:
Threading Building Blocks, oneTBB: the library of the thread pool and the
parallel loops umbra's CPU work runs on
(docs/adr/0001-onetbb-thread-pool.md).

**TILT**:
Not an acronym: the keyword of the line of an IES profile that says whether
a lamp's output changes with the inclination of its luminaire, as `NONE`,
`INCLUDE` or the name of a file, and the data that line points at, from
which the tilt factor comes (src/delegate/ies_tilt.h).

**TLAS**:
Top-level acceleration structure: the BVH over a device's instances,
whose leaves each place a prototype's or a shaped light's BVH in world
space with its transform. A device rebuilds it at every commit: Embree's
instance scene on a CPU device, OptiX's IAS on a GPU
(include/umbra/device/accel_update.h).

**TOG**:
ACM Transactions on Graphics: the journal in which SIGGRAPH and SIGGRAPH
Asia technical papers appear.

**TSan**:
ThreadSanitizer: a compiler instrumentation that stops a program at a data
race.

**TTL**:
Time to live: how long, in seconds, a cache may keep a DNS record; a
withdrawn announcement has a TTL of 0.

**TU**:
Translation unit: one source file with the headers it includes, as the
compiler sees it.

**UBSan**:
UndefinedBehaviorSanitizer: a compiler instrumentation that stops a program
at undefined behavior, such as a signed overflow or a misaligned access.

**UCX**:
Unified Communication X: a library of communication over RDMA and other
fast networks.

**UDIM**:
U dimension: a texture split into tiles of 1 × 1 in UV space, the tile at
(u, v) numbered 1001 + u + 10 v, whose files a `<UDIM>` token in its path
names.

**USD**:
Universal Scene Description: Pixar's scene format and its library,
OpenUSD; umbra renders USD stages through Hydra.

**VFX**:
Visual effects: imagery made or added in computer graphics for film and
television.
