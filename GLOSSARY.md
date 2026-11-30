# Umbra

Umbra is a physically based path tracer. This glossary fixes the language of its domain.

## Devices

**Device**:
What a render runs on: a CPU NUMA node (`cpu0`, `cpu1`, …) or a GPU
(`gpu0`, `gpu1`, …). In the hot path, it reads only its own memory
(docs/adr/0004-render-devices.md,
docs/adr/0013-devices-render-from-their-own-memory.md).

**Render data**:
What a device builds and renders from: its acceleration structures, and
the buffers its kernels shade from, in its own memory
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Avoid:_ scene

**Render delegate**:
umbra's Hydra render delegate, `src/delegate`: its prims sync the stage into
host copies, it commits them to every device, and it renders each render
product through a render pass of its own
(docs/adr/0012-umbra-is-a-hydra-renderer.md,
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

**Host copy**:
What a prim of the render delegate converts its sync into, in umbra's
types, and holds until the end of the commit
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Avoid:_ scene, render data

**Change set**:
The prims added, updated and removed since the last commit, by id, with
what changed in each (docs/adr/0013-devices-render-from-their-own-memory.md).

**Commit**:
The hand-off of a frame's change set to a device, which applies it to its
render data when it moves to that frame
(docs/adr/0013-devices-render-from-their-own-memory.md,
docs/adr/0027-devices-run-one-frame-ahead.md).

**Frame parameters**:
What a device receives for each render product of a frame besides render
data: the shutter, the active camera, the image (its resolution, data
window, pixel aspect ratio and how the aperture conforms to it), whether it
renders motion blur and depth of field, the samples per pixel and the render
buffers to fill
(docs/adr/0013-devices-render-from-their-own-memory.md).

**Sample pass**:
One sample of every pixel of a render product's data window; pass s draws
sample s of each pixel's sequence. The unit of work devices take, in
batches, from the counter they share while the product renders, until the
product's samples per pixel are taken
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

**Film**:
Where a device renders its sample passes, in its own memory: the running
mean, in float32, of the samples it has rendered of every render var over a
render product's data window, with the ranges of passes it holds. Once the
devices are done, the films are merged into the render buffers, weighted by
their counts of passes
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

**Pass ranges**:
Which sample passes a film's means average, as sorted, disjoint half-open
ranges of pass numbers, written with the means, so that a merge of films
copied while the devices render knows exactly the passes it holds.
_Avoid:_ pass count, for which passes

**Display**:
What shows the render products while they render, the whole data window
every few hundred milliseconds, merged from copies of the devices' films,
from a host thread of its own: tev, with `--display`
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

## Distributed renders

**Cluster**:
One coordinator and the workers that render for it, named by a string that
both take with `--cluster`
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

**Coordinator**:
The machine of a cluster that runs Hydra, the render pass and the render
buffers, holds the counter of sample passes and merges the films; it
announces its cluster by mDNS
(docs/adr/0022-remote-devices-are-reached-over-tcp.md,
docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

**Worker**:
A process of umbra, `umbra worker`, that renders on its machine's devices
for the coordinator of its cluster, from the change sets it sends; it lives
on from one coordinator to the next
(docs/adr/0022-remote-devices-are-reached-over-tcp.md,
docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
_Avoid:_ node, render node, server

**Block of passes**:
A range of sample passes a worker takes from the coordinator's counter at
once, large enough to keep its devices busy for a few hundred milliseconds,
which its devices then take in batches from a counter of its own
(docs/adr/0022-remote-devices-are-reached-over-tcp.md).

**Snapshot**:
The change set of the whole stage as of the last commit, every prim added,
that a worker joining a run in progress commits first; the change sets of
later commits follow it. The coordinator writes it from its own copy of the
stage, kept by the device that stands for its workers
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

**Returned range**:
Sample passes of a block the coordinator handed out and must hand out
again: the passes a worker that leaves did not render, the rest of the
block it was rendering and every block after it. They join a list the
coordinator keeps beside the product's counter. A worker that asks for a
block takes a returned range before new passes, and a device of the
coordinator takes one once the counter has no new pass
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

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
The render var `denoisedColor`: a render product's color, denoised through
Open Image Denoise from its color, albedo and normal, on the whole image
once the devices have rendered it, with the color's alpha
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Shutter**:
The interval of time a frame integrates, from the camera's `shutter:open` to
its `shutter:close`, relative to the frame; none when the render settings
disable motion blur (docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Motion sample**:
The value of a transform or of a mesh's points at one of the equally spaced
times within the shutter, for a prim that moves
(docs/adr/0012-umbra-is-a-hydra-renderer.md).

**Run**:
One `umbra render` over its frames, from its first frame to its last,
across every process that resumes it; it is pending, running, suspended,
completed, cancelled or failed
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ job, render for the whole run

**Run directory**:
The directory that holds every file a run writes: its render products, its
checkpoint, its report and its movies, at `<root>/<scene>/<settings>/`. It
belongs to umbra (docs/adr/0030-a-run-writes-into-its-own-directory.md).
_Avoid:_ output directory, render folder

**Checkpoint**:
The one file that holds a run's frames in progress, their films and the
passes they hold, with the run's identity, from which a suspended or
failed run is resumed
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ snapshot (a worker's snapshot is a change set)

**Suspend**:
Stopping a running run so that it can be resumed: its devices finish the
batch each renders, and its frame in progress is written to its checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ pause, for a run that ends its process

**Cancel**:
Stopping a running run for good: its devices finish the batch each renders,
nothing of its frame in progress is written, and its checkpoint is deleted
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Avoid:_ abort, kill

**Phase**:
One part of a render that umbra times and reports: loading the stage, the
sync, the commit, and for each render product its render, merge, denoise
and write. Loading the stage happens once; the others happen once per
frame (docs/adr/0023-phases-are-timed-and-reported.md).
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

## Color

**Reference color space**:
ACEScg: the color space of every color value in render data, and of every
texel once the renderer reads it
(docs/adr/0007-spectral-rendering-from-acescg.md).

**Spectral uplift**:
The conversion of an ACEScg color into a spectrum the renderer samples per
wavelength, scaled by its spectral kind: reflectance, unbounded or
illuminant (docs/adr/0007-spectral-rendering-from-acescg.md).
