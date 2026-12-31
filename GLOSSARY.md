# Umbra

Umbra is a physically based path tracer. This glossary fixes the language of
its domain. It says what each concept is, and which file tells it in full.

## How to read an entry

- The text says what the term means.
- _Owner:_ is the file that explains the concept in full. Other files define
  it in one sentence, and point at the owner.
- _Avoid:_ lists the words that umbra does not use for the term.

An entry without an owner names a thing, such as a library or a standard. An
acronym whose concept has an entry of its own names that entry.

## Contents

- [How to read an entry](#how-to-read-an-entry)
- [Devices](#devices)
- [Distributed renders](#distributed-renders)
- [The render farm](#the-render-farm)
- [What umbra renders](#what-umbra-renders)
- [Rendering](#rendering)
- [Geometry](#geometry)
- [Color](#color)
- [The machine](#the-machine)
- [How the code is built](#how-the-code-is-built)
- [Acronyms](#acronyms)

## Devices

**Device**:
A device is what a render runs on. It is a CPU NUMA node (`cpu0`, `cpu1`, …)
or a GPU (`gpu0`, `gpu1`, …). In the hot path, a device reads only its own
memory (docs/adr/0004-render-devices.md,
docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `include/umbra/device/pipeline/device.h`

**Kind of device**:
A device is of one of two kinds, CPU or GPU. A run renders on one kind, and so
does a render node
(docs/adr/0096-a-run-uses-one-kind-of-device.md).
_Owner:_ `include/umbra/shared/metric/device_kind.h`

**Render data**:
Render data is what a device builds and renders from, in its own memory. It
holds the device's acceleration structures and the buffers it shades from
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/shared/prim/render_data.h`
_Avoid:_ scene

**Render delegate**: The render delegate is umbra's Hydra render delegate,
`src/render/frontend/delegate`. It is the renderer of a render node. Its
prims sync the stage into host copies. The render delegate commits the host
copies to every device of the render node. It renders each render product
through a render pass of its own
(docs/adr/0012-umbra-is-a-hydra-renderer.md,
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md,
docs/adr/0035-only-the-render-node-renders.md).
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Session**:
A session is a stage that a render node opened for rendering. The render
delegate renders the stage frame by frame on the render node's devices. A
session lasts from the stage's load to the run's end
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/render/frontend/session/session.h`

**Host copy**:
A host copy is what a prim of the render delegate converts its sync into, in
umbra's types. The prim holds the host copy until every device has committed
the frame it was synced for
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `include/umbra/render/frontend/scene/host_copy.h`
_Avoid:_ render data

**Scene**:
The scene is the host copies taken together: what the stage becomes on the
host, in umbra's types. It is the module `src/render/frontend/scene`. A
coordinator node holds none
(docs/adr/0075-modules-are-grouped-by-component.md).
_Owner:_ `include/umbra/render/frontend/scene/host_copy.h`

**Render backend**:
The render backend is the single-source rendering code, the group
`src/render/backend`. clang compiles it for the CPU devices and nvcc for the
GPU devices (docs/adr/0075-modules-are-grouped-by-component.md).
_Owner:_ `include/umbra/base/core/single_source.h`
_Avoid:_ backend alone

**Device backend**:
A device backend is the code of one kind of device: the module `cpu` or
`gpu` of `src/device`. It traces the rays, and decides how its paths are
laid out, queued and scheduled
(docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Owner:_ `include/umbra/device/pipeline/device.h`
_Avoid:_ backend alone

**Change set**:
A change set lists the prims added, updated and removed since the last
commit. It names each prim by id, with what changed in it
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `include/umbra/shared/prim/change_set.h`

**Commit**:
A commit hands a frame's change set to a device. The device applies the
change set to its render data once the render node commits the frame. The
render node commits the frame as its coordinator node announces it
(docs/adr/0013-devices-render-from-their-own-memory.md,
docs/adr/0036-frames-render-one-after-another.md).
_Owner:_ `include/umbra/render/frontend/commit/commit.h`

**Ledger**:
The ledger is the render delegate's record of what the devices hold after the
last commit. It lists every prim, by kind, under its dense id. The next change
set is the difference between the host copies and the ledger
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `include/umbra/render/frontend/commit/ledger.h`

**Committer**:
The committer is the part of the render delegate that builds each frame's
change set. It compares the host copies with the ledger. Then it updates the
ledger to match (docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `include/umbra/render/frontend/commit/commit.h`

**Range of bytes**:
A range of bytes is what an estimate knows of a size: the fewest bytes and the
most bytes that it may take. A size known to the byte is a range of one number.
Ranges add up, kind by kind, so the ranges of the prims make the range of a
frame.
_Owner:_ `include/umbra/shared/metric/byte_range.h`

**Memory estimate**:
A memory estimate is what a device says a frame would take of its memory,
before it commits the frame. It gives a range of bytes for each prim and kind
of memory, and the bytes that belong to no prim, such as the films and the
paths. A prim that others share, such as a texture, is estimated once, with
its users. A range is one number where the device knows the size, and wider
where it does not. The estimate allocates no memory of the device, and changes
nothing that the device holds
(docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
_Owner:_ `include/umbra/device/pipeline/memory_estimate.h`

**Memory tree**:
A memory tree is a memory estimate laid out over the stage's prims, as `du`
lays out a directory tree. Each node holds the bytes of the prims under its
path, its own included, and the bytes of no prim are a node of their own, so
the tree sums to the estimate. An item that several prims share, such as a
texture, or a prototype of many instances, counts once, at the nearest common
ancestor of the prims that use it. A view of the tree shows its large nodes,
and folds the others into the rest of their parent
(docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
_Owner:_ `include/umbra/device/pipeline/memory_tree.h`

**Memory verdict**:
A memory verdict is what `umbra check` says of a frame on a device, from the
range of its memory tree and the device's capacity. The frame fits when the
most it may take fits the capacity, and does not fit when the least it may
take is above it. Between the two, the check cannot tell, and names the kind
of memory whose range decides. A device that does not know its capacity gets
no verdict. Devices of one kind, capacity and estimate share one verdict
(docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
_Owner:_ `include/umbra/device/pipeline/memory_check.h`

**Frame estimate**:
A frame estimate is what a session gives of one frame that it syncs only to
estimate: each device's memory estimate, the paths that place each
prototype, and the meshes it diced. The session builds the change set of the
whole frame, and commits it to no device.
_Owner:_ `include/umbra/render/frontend/session/frame_estimate.h`

**Frame parameters**:
Frame parameters are what a device receives for each render product of a
frame, besides render data
(docs/adr/0013-devices-render-from-their-own-memory.md). They give the
frame's number in the run, the shutter and the active camera. They describe
the image: its resolution, data window and pixel aspect ratio, and how the
aperture conforms to it. They say whether the device renders motion blur and
depth of field. They give the samples per pixel and the render buffers to
fill.
_Owner:_ `include/umbra/shared/product/frame_parameters.h`

**Sample pass**:
A sample pass is one sample of every pixel of a render product's data window.
Pass s draws sample s of each pixel's sequence at the frame. Sample passes are
the unit of work of the devices. While a product renders, the devices take
zones of its image tiles, with every pass left of them, from a counter they
share. They stop once every image tile is taken
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/shared/pass/image_tile_counter.h`

**Batch**:
A batch is what a device's log records of one render of a product: the passes
of image tiles it rendered, counted as passes of the whole image, and their
time.
_Owner:_ `include/umbra/shared/pass/batch_log.h`
_Avoid:_ image tile; step, which is the passes a device renders of a zone or
an image tile at a time

**Image tile**:
An image tile is a square of pixels of a product's data window. One thread of a
CPU device renders an image tile through every pass of its zone, in steps,
then takes another. The image tiles of a window are numbered along the image
tile order. The devices share the image tiles of a product, a zone each at a
time. A GPU renders all the image tiles of its zone at once
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/shared/product/image_tiles.h`
_Avoid:_ tile alone, which may be a texture tile or a UDIM tile; bucket; image
tile for a batch

**Step**:
A step is the sample passes that a device renders at a time: a thread of a CPU
device of one image tile, a GPU of every pixel of its zone. A step holds 16
passes, or fewer when the last pass comes first, and ends at a multiple of 16.
Between two steps the device may hand its film over, or stop when the run
stops. A GPU waits once per step, and a step of a whole zone of a GPU fills one
wave
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/shared/pass/pass_feed.h`
_Avoid:_ batch, which is what a device's log records of one render of a
product

**Image tile order**:
The image tile order is the path along which the image tiles of a data window
are numbered: a Hilbert curve (`hilbert`, the default), row after row (`scanline`),
or from the middle outwards (`spiral`). A CPU device hands its threads runs of
consecutive numbers, and each thread renders its run in order. The stage chooses it with `umbra:imageTileOrder` on its render
settings. The coordinator node reads it, and each render node gets it with the
run. The image is the same in every order, up to rounding
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/shared/product/image_tiles.h`
_Avoid:_ tile order, bucket order, scan order

**Zone**:
A zone is a run of a product's image tiles with consecutive numbers in its
image tile order, so a patch of the image. The coordinator node hands out the
work of a product as zones, each with every pass left of its image tiles, and
a film says how many passes it holds in each zone. A zone handed to a render
node holds at most the image tiles that it renders in its film interval, by
its rate, and near the end of a product its share by rate of what is left. A
render node with no rate yet gets 64 image tiles on CPU devices, and 256 on
GPUs. The render node's CPU devices take smaller zones from those that it
holds, each its share by rate. A GPU takes at most 256 image tiles, so that 16
passes of its pixels fill its wave. The render node asks for the next zone
before its devices run out (docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/shared/product/image_tiles.h`
_Avoid:_ region, which is a region of a guiding field; bucket; block, which
is 8 × 8 pixels of adaptive sampling

**Texture tile**:
A texture tile is a block of neighboring texels that a texture cache reads from
the texture's file at once. A GPU has no texture cache, so it has no texture
tiles (docs/adr/0013-devices-render-from-their-own-memory.md).
_Owner:_ `docs/adr/0086-nothing-on-the-hot-path-waits.md`
_Avoid:_ tile alone, which may be an image tile or a UDIM tile

**Hot path**:
The hot path is the integrator: what a device repeats for every sample. It
runs from generating a pixel's camera ray to returning the sample's color into
the device film. Nothing on the hot path waits: it allocates no memory, takes
no lock and does no IO. How a device divides a zone of image tiles among its
threads is not on the hot path. Neither is what the device does between two
steps (docs/adr/0003-no-allocations-on-the-hot-path.md,
docs/adr/0086-nothing-on-the-hot-path-waits.md).
_Owner:_ `include/umbra/base/core/single_source.h`

**Wavefront path tracer**:
The wavefront path tracer is umbra's integrator. It splits a path tracer into
wavefront stages joined by path queues. Each wavefront stage processes a whole
path queue at a time. A GPU device runs one wavefront over the pixels of a
zone. A CPU device runs one in each thread, over an image tile. The math of a
path is the same code on both
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Owner:_ `src/device/cpu/paths.h`
_Avoid:_ megakernel, which runs a path's every step in one function

**Wavefront stage**: A wavefront stage is one step of the wavefront path
tracer, run over a whole path queue. The wavefront stages generate camera
rays, intersect, shade, trace shadow rays, and accumulate into the device
film. What a wavefront stage computes for one path is written once for CPU
and GPU devices. Intersection (Embree, OptiX) and OSL shading are the
exceptions. Each device backend decides how a wavefront stage runs over the
path queue
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Owner:_ `src/device/cpu/paths.h`
_Avoid:_ stage alone, which is the USD stage; kernel, which is a GPU's

**Path queue**:
A path queue holds the paths waiting for a wavefront stage, each with its
state. A path's state is its ray, path throughput, wavelengths and bounce.
Path queues live in the device's own memory, and are allocated outside the hot
path. On a GPU, path queues have a fixed capacity, and the whole device shares
them. On a CPU, each thread has a buffer of its own, which holds an image
tile's paths
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Owner:_ `src/device/gpu/backend/paths.h`
_Avoid:_ queue alone, which is the render farm's

**Direct light**:
Direct light goes from a light to a surface without meeting another surface on
the way. From that surface, it goes on along the path
(include/umbra/render/backend/integrator/direct_light.h).
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Indirect light**:
Indirect light reaches a surface by way of other surfaces. A path follows it
by going on from each surface, in a direction that the surface's BSDF draws
(include/umbra/render/backend/integrator/indirect_light.h).
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Path throughput**:
Path throughput, β, is the weight that a path carries from the camera to its
current vertex. It says how much of the light found at the vertex reaches the
camera. The path throughput β is the product, over the path's vertices, of
f |cos θ| over the hero's density, per wavelength. The light that a path finds
is multiplied by β
(include/umbra/render/backend/integrator/path_throughput.h).
_Owner:_ `include/umbra/render/backend/integrator/path_throughput.h`
_Avoid:_ throughput alone, which is also a rate of work or of data

**Hero ratios**:
Hero ratios compare a path's densities at each wavelength with the hero's.
For each wavelength, a path carries the product of its densities over the
hero's product. The path divides its light by the mean of these ratios. That
way the spectral MIS weighs the whole path
(docs/adr/0068-densities-are-typed-by-their-measure.md,
include/umbra/render/backend/density/hero_ratios.h).
_Owner:_ `include/umbra/render/backend/density/hero_ratios.h`

**Russian roulette**:
Russian roulette ends a path at random. The chance that a path goes on follows
the light it may still carry. A path that goes on divides its path throughput
by that chance. The estimate keeps its mean, with no fixed number of bounces
(include/umbra/render/backend/integrator/path_throughput.h).
_Owner:_ `include/umbra/render/backend/integrator/path_throughput.h`

**Shadow ray**:
A shadow ray goes from a surface to a point on a light. The light reaches the
surface only if the shadow ray meets nothing in between
(include/umbra/render/backend/integrator/direct_light.h).
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Power**:
Power is all the light that a Light sends out, in lumens. It is the Light's
luminance, added up over its area and over the directions. A device chooses
which light to sample in proportion to power
(include/umbra/render/backend/light/emitter.h).
_Owner:_ `include/umbra/render/backend/light/emitter.h`

**Film**: A film holds the running mean of a render product's samples, pixel
by pixel. umbra has three films: the device film, the partial film and the
product film. Every film holds, in float32, the mean of the samples of every
render var over the product's data window. It holds each pixel's count of
those samples too. A film layout sets out its planes
(include/umbra/shared/film/film_layout.h). A film holds light as CIE XYZ.
The light becomes ACEScg once the product film is folded
(include/umbra/coordinator/image/film_color.h). Films merge and fold each
pixel weighted by its counts. Each render var folds as its fold kind says
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md,
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). Say which
of the three films is meant whenever it matters.
_Owner:_ `include/umbra/shared/film/film_layout.h`

**Device film**:
A device film holds the samples that one device has rendered of a render
product since its last hand-over. It records how many passes it holds in each
zone.
The device film lives in the device's own memory, and the host holds a copy of
it (`film::HostFilm`, include/umbra/shared/film/host_film.h).
_Owner:_ `include/umbra/shared/film/host_film.h`
_Avoid:_ the device's film, local film

**Partial film**:
A partial film is the device films of one render node, merged with each pixel
weighted by its counts. The render node sends one to its coordinator node
every film interval T (`pass::PartialFilms`,
include/umbra/shared/pass/product_passes.h). The render node first says that a
partial film is ready. It sends the partial film once the coordinator node
grants it (`kFilmSend`). The coordinator node grants one partial film of a
product frame at a time, and only once the product film is started. A partial
film crosses the network as a film of zones.
_Owner:_ `include/umbra/shared/pass/product_passes.h`
_Avoid:_ let a film go

**Film of zones**:
A film of zones holds the pixels of the image tiles of its zones, and no
other. It has the planes of the whole film, each over those pixels: zone by
zone, image tile by image tile, and row by row. Its zone passes name the
zones, so both ends of a connection know which pixels it holds. A partial film
crosses the network as one, so its bytes follow what its render node rendered,
not the size of the image. A pixel run is the pixels of one row of an image
tile, which lie side by side in the whole film too.
_Owner:_ `include/umbra/shared/film/zone_pixels.h`
_Avoid:_ packed film, cropped film

**Product film**:
The product film is the fold of every partial film of one product frame. A
fold reads and writes the image tiles of the partial film's zones alone. The
coordinator node holds it and writes it
(`film::ProductFilm`, include/umbra/shared/film/product_film.h).
_Owner:_ `include/umbra/shared/film/product_film.h`
_Avoid:_ the product's film, global film, coordinator film

**Fold kind**:
A fold kind says how a render var's plane of a film folds with another
film's, pixel by pixel. Running means fold each float alone, and every var that
umbra renders is of this kind. Ranked entries combine a pixel's K keys and their
means by key, and keep the K highest, but no film holds a plane of this kind.
Each var of a product's layout declares its fold kind. No fold splits a pixel
(docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
_Owner:_ `include/umbra/shared/film/film_layout.h`

**Zone passes**:
Zone passes say how many sample passes a film holds in each zone of its image:
a zone, and its count of passes. The passes of a pixel are rendered in order,
so the count says which they are: the first ones of the image tile, or those
after the passes of the films before. No two zones of one set share an image
tile, and passes added to a part of a zone split it, so a film may hold more
passes in some image tiles of a zone than in others. Partial films, losses, the
product film and checkpoints carry them. A pixel in no zone holds no sample,
and the fewest passes that a pixel holds is an image's `umbra:passes`.
_Owner:_ `include/umbra/shared/film/zone_passes.h`

**Display**:
The display shows the render products while they render: tev, with
`--display`. It shows the whole data window, and the product film after each
fold (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).
_Owner:_ `include/umbra/coordinator/image/display.h`

**Image tile counter**:
The image tile counter holds the number of the next image tile of a product
that no device has taken. The devices of one process share it, and each takes
a zone from it, the next image tiles with every pass left of them. On a render
node, a feed of the zones that the coordinator node hands out stands in for
its number.
_Owner:_ `include/umbra/shared/pass/image_tile_counter.h`
_Avoid:_ pass counter, shared pass counter

**Smoothed average**:
A smoothed average moves only part of the way to each new measure, so one odd
measure changes it little.
_Owner:_ `include/umbra/shared/pass/zone_size.h`

**Taker**:
A taker takes a part of some work, renders it, and comes back for more. The
render nodes of a run are the takers of a product frame's zones, and the
devices of a render node are the takers of the zones that it holds.
_Owner:_ `include/umbra/shared/pass/share_by_rate.h`

**Share by rate**:
The share by rate is how much of the work left a taker takes next: half of its
part by its rate among the rates of all the takers. The faster takes more, and
the slower takes less. Until every taker has a rate, it is one part in 2N of
the work left, for N takers. A share is at least one pass of an image tile,
and a zone cut from it holds at least one image tile.
_Owner:_ `include/umbra/shared/pass/share_by_rate.h`
_Avoid:_ rate share, weighted share

**Seat**:
A seat is a place in memory where a device shows the other devices of its
render node its time per pass of an image tile, without a lock. Each product
has 63 of them.
_Owner:_ `include/umbra/shared/pass/takers.h`

**Tail of a product**:
The tail is the end of a render product, when takers without image tiles wait
for the last zones.
_Owner:_ `include/umbra/shared/pass/share_by_rate.h`

**Swap and zero**:
A device hands over its device film whole, and starts another at zero passes.
_Owner:_ `include/umbra/shared/film/host_film.h`

**Film carry**:
A film carry gives the memory of a finished frame's film to the next frame of
the same product.
_Owner:_ `include/umbra/shared/film/film_carry.h`

**Film schedule**:
The film schedule says when a partial film falls due. Each device then hands
its film over after its current step.
_Owner:_ `include/umbra/shared/product/film_schedule.h`

**Double-buffered fold**:
A partial film folds into a second buffer, in the image tiles of its zones.
Those image tiles reach the first buffer only when the partial film is whole.
_Owner:_ `include/umbra/shared/film/product_film.h`

**Frame pipeline**:
In the frame pipeline, each device goes on to the next product of the frame as
soon as it runs out of passes. The devices start a frame only once the frame
before is finished (docs/adr/0036-frames-render-one-after-another.md).
_Owner:_ `include/umbra/device/pipeline/frame_render.h`

**Device sitting out**:
A device sits out after it fails: it renders no more in the run, and the
others take its passes.
_Owner:_ `include/umbra/device/pipeline/frame_render.h`

**Structure of arrays**:
A structure of arrays keeps each quantity of all paths in an array of its own.
_Owner:_ `src/device/cpu/paths.h`

**Warp divergence**:
A GPU runs its threads in groups of 32, called warps. When the threads of a
warp branch differently, the warp runs every branch in turn.
_Owner:_ `src/device/gpu/backend/paths.h`

**Ray packet**:
A ray packet is eight neighboring camera rays traced together.
_Owner:_ `src/device/cpu/trace.h`

**Shader binding table**:
The shader binding table says which program a GPU runs for what a ray hits.
_Owner:_ `src/device/gpu/backend/pipeline.h`

**Traversable graph**:
The traversable graph is what a ray walks on a GPU: the instances, their
motion, then their geometry.
_Owner:_ `src/device/gpu/backend/pipeline.h`

**Dense prim id**:
A dense prim id is a small number that names a prim on every device, and is
reused once free.
_Owner:_ `include/umbra/render/frontend/commit/ledger.h`

**Sync**:
The sync converts each prim that changed into its host copy, many prims at
once.
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Dirty bits**:
Dirty bits mark which parts of a prim changed since its last sync.
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Change set check**:
The change set check compares each change set with a record of what the
devices hold, at the debug level.
_Owner:_ `include/umbra/device/validation/change_set_check.h`

## Distributed renders

**Cluster**:
A cluster is one coordinator node and the render nodes that render for it. A
string names the cluster, and both take it with `--cluster`
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). The
machines of a cluster are one resource, as in the literature's cluster
(Pfister, *In Search of Clusters*). They share each frame's sample passes, so
each frame renders sooner.
_Owner:_ `include/umbra/network/discovery/cluster.h`
_Avoid:_ farm, for this

**Render farm**:
A render farm is machines that each render frames of their own, in runs of
their own. Each machine renders with `--frames=A..B`. A render farm is a task
farm (Cole, *Algorithmic Skeletons*). It renders more frames in an hour, but
none of them sooner. Its machines may be clusters.
_Owner:_ `apps/penumbra/penumbra/__init__.py`
_Avoid:_ cluster, for this

**Cluster token**:
The cluster token is the secret that every machine of a cluster holds. It
comes from `UMBRA_CLUSTER_TOKEN` or `--cluster-token-file`. With it, a
coordinator node and a render node prove to each other that both belong to the
cluster. They prove it by challenge and response. The cluster token never
crosses the network
(docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md). A
cluster without one is open to any machine on the network.
_Owner:_ `include/umbra/network/transport/token.h`
_Avoid:_ password, key, secret, for this

**Build**:
A build is one version of umbra, built from one commit. Every machine of a
cluster runs the same build. A run resumes only in the build that suspended it
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).
_Owner:_ `include/umbra/base/core/build.h`

**Coordinator node**:
The coordinator node orchestrates a render: it is `umbra render`. It reads the
render settings and hands out zones of image tiles, with their sample passes.
It folds the partial films into product films and writes them.
While the run renders, the coordinator node has no devices, runs no sync and
holds no scene
(docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`

**Render node**:
A render node is a process of umbra that renders on its machine's devices. It
opens the stage itself. It renders the zones of image tiles that its
coordinator node hands it, and sends back partial films. A render node is
either `umbra join` or the child that `umbra render` forks. `umbra join` lives
on from one coordinator node of its cluster to the next. The forked child
serves its parent's run alone (docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). A
coordinator node numbers its render nodes from 1, in the order they connect.
That number is the render node's id, which names it on the wire, in the log
and in the reports. "Node" is never written alone.
_Owner:_ `include/umbra/network/service/render_node.h`
_Avoid:_ worker, node, server

**Stage identity**:
The stage identity is what makes two processes render the same scene. It
holds the SHA-1 of each layer of the stage, by the layer's identifier. The
layers of the stage's value clips, and their manifests, count too. The stage
identity also holds the SHA-1 of the OpenColorIO config that the stage's
colors convert through. A coordinator node accepts a render node only when the
render node's stage has the coordinator node's own identity. A checkpoint
records it too, and a run resumes only under the same one
(docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Owner:_ `include/umbra/shared/stage_identity/stage_identity.h`

**Film interval**:
The film interval, T, is how often a render node sends a partial film of each
product frame it renders. So T is also how long each zone keeps the render
node busy. The coordinator node chooses T per render node, from what the
render node's partial films cost the coordinator node. It picks the shortest T
that keeps the partial films of every render node within a tenth of the
coordinator node's time. T stays from 1 s to 60 s. The coordinator node sends
T with each zone
(docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
_Owner:_ `include/umbra/coordinator/run/film_interval.h`
_Avoid:_ partial-film interval

**Film wait**:
The film wait is the time a render node's devices waited for passes, with
none at hand, during a partial film's send. It is summed over the devices.
The frame may lose that time to its partial films.
_Owner:_ `src/network/service/film_waits.h`

**Discovery**:
Discovery is how a render node finds its coordinator node by the cluster's
name, with no address given.
_Owner:_ `include/umbra/network/discovery/cluster.h`

**Claiming a name**:
A coordinator node claims its cluster's name on the network. It asks whether
the name is taken, then announces it.
_Owner:_ `include/umbra/network/discovery/responder.h`

**Backoff**:
With backoff, a render node waits twice as long after each failed try of a
coordinator node, up to 30 s. A try fails when the connection does, or when the
render node is unable to go on with the run it joined.
_Owner:_ `include/umbra/network/discovery/browser.h`

**Handshake**:
The handshake is the first exchange of a connection: a hello, then a welcome
or a refusal.
_Owner:_ `include/umbra/network/transport/transport.h`

**Message framing**:
Message framing puts a header with a kind and a length before each message,
since TCP carries one unbroken run of bytes.
_Owner:_ `include/umbra/network/transport/frame.h`

**Wire format**:
The wire format writes each field at a fixed width and in a fixed byte order,
on every kind of machine.
_Owner:_ `src/network/protocol/wire.h`

**Protocol**:
The protocol is the order of the messages between a coordinator node and a
render node.
_Owner:_ `include/umbra/network/protocol/protocol.h`

**Film grant**:
A film grant is the coordinator node's permission to send one partial film.
_Owner:_ `include/umbra/network/protocol/protocol.h`

**Chunked transfer**:
A chunked transfer sends a long array as several small messages, its chunks,
and puts it back together at the other end. Other messages go between two
chunks.
_Owner:_ `include/umbra/network/protocol/chunks.h`

**Outbox**:
An outbox is a queue of messages with one thread that sends them, so no other
thread waits for the network. Each end of a connection has one. A render
node's outbox sends its films between the messages. An outbox of the
coordinator node closes its connection when a send no longer moves.
_Owner:_ `include/umbra/network/service/outbox.h`

**Heartbeat**:
A heartbeat is a tiny message sent every second. After five missed ones, the
other end counts as lost.
_Owner:_ `include/umbra/network/protocol/liveness.h`

**Pass ledger**:
The pass ledger records where each pass is: not handed out, held by a render
node, returned or folded.
_Owner:_ `src/coordinator/run/pass_ledger.h`

**Progress count**:
The progress counts the passes folded, plus those that render nodes report as
rendered and not sent.
_Owner:_ `include/umbra/coordinator/run/product_progress.h`

**Cluster map**:
The cluster map is the table of each render node's and device's share of a
run.
_Owner:_ `include/umbra/coordinator/run/cluster_map.h`

**Bytes in flight**:
The bytes in flight are those sent and not acknowledged. A link stays busy
only when its buffer holds enough of them.
_Owner:_ `include/umbra/network/transport/tcp_transport.h`

## The render farm

**Engine**:
The engine is penumbra's daemon, `penumbra engine`, one per render farm. Its
database holds the queue, the hosts and the history of every invocation. The
engine serves them over HTTP to the agents and to clients. The engine never
connects to a host
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
`penumbra setup` sets it up on its machine
(`apps/penumbra/penumbra/commands/setup.py`).
_Owner:_ `apps/penumbra/penumbra/engine/__init__.py`
_Avoid:_ server, scheduler, master

**Agent**:
An agent is `penumbra agent`, a container on each host. It introduces the host
to the engine and asks the engine for work. It runs each task it is given as a
container of umbra's release image, through the host's podman. It sends a
heartbeat with the task's output. It stops its task after F seconds without
the engine (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
`penumbra host add` installs it over SSH, and it then moves to the engine's
version by itself
(docs/adr/0103-penumbra-host-add-installs-the-agent-over-ssh.md).
_Owner:_ `apps/penumbra/penumbra/agent/agent.py`
_Avoid:_ worker, daemon, client

**Host**:
A host is a machine of a render farm whose agent runs tasks, one at a time. A
host is enabled, disabled by hand, or quarantined after K faults of its own in
a row (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Owner:_ `apps/penumbra/penumbra/engine/farm.py`
_Avoid:_ node, worker, render node, for this

**Job**:
A job is what a user submits to a render farm. It holds a scene, and the
options of `umbra render` that choose its frames, its kind of device and where
they go. A job
reaches the engine resolved, split into tasks, and pinned to one image of
umbra by digest. A job is not a run: it is many runs, one per task
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md). A job's kind is
`render`, `denoise` or `encode`. A denoise job has one task, which runs
`umbra denoise`, and an encode job one, which runs `umbra encode`
(docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ run, render, for this

**Job followed**:
The job followed is the job that another job names with `--after`. The job
that follows it waits until it completed, is stopped when it is stopped, and
fails when it fails, without running
(docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ parent, dependency, upstream, for this

**Task**:
A task is a chunk of a render job's consecutive frames, rendered as one run:
`umbra render --frames=a..b`. A denoise job and an encode job have one task
each, with no run directory. Each task has a run directory of its own, named
as umbra names it: `<a>-<b>` or `<a>-<b>x<step>`. A task is queued, running,
completed, failed, stopped or cancelled. What its run directory holds decides
whether the task is queued again
(docs/adr/0056-a-tasks-run-directory-decides-its-state.md).
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ chunk, frame, for this

**Invocation**:
An invocation is one process of a task on one host: a container that the
host's agent starts. A task has several invocations when it is suspended and
resumed, retried, or lost and queued again. An invocation ends
exited, with its exit status, or lost. It ends faulted when its host could not
start it, or went down while it ran
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ attempt, execution

**Farm token**:
The farm token is the secret that the engine, its agents and its clients
share. It comes from `PENUMBRA_TOKEN`, or from a file that only its owner can
read. Every call of the engine's API carries it as a bearer token
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Owner:_ `apps/penumbra/penumbra/token.py`
_Avoid:_ cluster token, for this

**Fencing**:
Fencing makes an agent stop its own task when it loses the engine, before the
engine gives that task to another host.
_Owner:_ `apps/penumbra/penumbra/agent/agent.py`

**Task queue**:
The task queue hands out the oldest job first, and its tasks in frame order. A
host with a GPU gets the tasks of GPU jobs before those of CPU jobs, and a host
without one gets none of them
(docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md).
_Owner:_ `apps/penumbra/penumbra/engine/farm.py`

**Exit status**:
The exit status is the number that umbra ends with. It decides what becomes of
the task.
_Owner:_ `apps/penumbra/penumbra/exit_status.py`

**Dry run**:
A dry run makes every check of a render and prints its plan, without
rendering. The dry run of an encode makes the checks that need no frame, and
prints the movies (`apps/umbra/commands/encode.h`).
_Owner:_ `apps/umbra/commands/render.h`

## What umbra renders

**Prototype**:
A prototype is geometry that a device holds once, for every instance of it. A
mesh that is not instanced is a prototype with one instance
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/render/frontend/delegate/instancer.h`

**Instance**:
An instance is a placement of a prototype. It has its transform, and its own
primvars when it has them (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/render/frontend/delegate/instancer.h`

**Light**:
A Light is a UsdLux light, as a device holds it. Its shape is a sphere, rect,
disk, cylinder, distant or dome light, in meters, given by its parameters. Its
emission is an ACEScg color and an optional blackbody temperature. It has a
transform too. A Light only emits, and lights every instance. umbra ignores its
artistic controls, though docs/adr/0087-lights-take-artistic-controls.md decides
to honor them.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`
_Avoid:_ light for a mesh light (an emissive mesh)

**Tilt factor**:
The tilt factor scales one instance of a Light's emission when the Light's IES
profile has TILT data (IESNA LM-63). It is the profile's multiplying factor at
that instance's inclination at the frame. The inclination is the angle between
the profile's nadir, in world space, and the stage's down direction. The tilt
factor is 1 when the profile has no TILT data. It applies whether or not the
profile is normalized.
_Owner:_ `include/umbra/render/frontend/ies/ies_tilt.h`

**Emissive mesh**:
An emissive mesh is a mesh whose surface emits light. Its emission comes from
UsdLux's MeshLightAPI (a mesh light) or from its material. Its shape is its
triangles. It reflects light as well as it emits light: it is geometry, not a
Light.
_Owner:_ `src/render/frontend/delegate/light.cc`

**Emitter**:
An emitter is anything that emits light. The table of emitters, from which a
device samples light, holds one emitter for each instance of a Light. It holds
no emissive mesh, since no device samples one.
_Owner:_ `include/umbra/render/backend/light/emitter.h`

**Limit surface**:
A limit surface is the smooth surface that a mesh stands for when its
`subdivisionScheme` is not `none`. The mesh's points are the cage of the limit
surface. umbra refines the cage into triangles, and renders those triangles
(docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`
_Avoid:_ subdivision surface for the cage

**Dicing rate**:
The dicing rate is the longest that an edge of a limit surface's triangles may
look from the active camera, in pixels. It is `umbra:dicingRate` on the render
settings, 1 by default
(docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
_Owner:_ `include/umbra/render/frontend/subdivision/dicing.h`

**Source face**:
A source face is the polygon of a mesh that a triangle comes from. It is an
index into the mesh's original faces. Per-face texturing (Ptex) maps a hit
through it.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Material network**:
A material network is a material as it crosses from Hydra. Its nodes are
MaterialX nodedef ids or `.oso` shaders, with their parameters and
connections. It holds no shader code
(docs/adr/0008-materials-cross-as-neutral-networks.md).
_Owner:_ `include/umbra/render/frontend/delegate/material.h`

**Fallback material**:
The fallback material is an 18% gray diffuse. A prim gets it when its material
does not translate. A prim also gets it when it has no material and no
`displayColor` (docs/adr/0008-materials-cross-as-neutral-networks.md).
_Owner:_ `include/umbra/render/frontend/delegate/own_materials.h`

**Triangle mesh**:
A mesh is a list of points, and of the flat faces that join them. A device
renders each face as triangles.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Facing**:
The facing of a triangle is its front side, from which its points run
counterclockwise.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Primvar**:
A primvar is a named value on a surface, given per mesh, face, point or
corner.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Barycentric interpolation**:
Barycentric interpolation mixes the values at a triangle's three corners by
how near the point lies to each.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Smooth normals**:
Smooth normals average the normals of the triangles that meet at each point.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Subdivision**:
Subdivision splits the faces of a coarse cage and averages its points, again
and again, toward the limit surface.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Crease**:
A crease is an edge of the cage that resists rounding for as many steps as its
sharpness says.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Limit stencil**:
A limit stencil holds how much each nearby cage point counts in one point of
the limit surface.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Dicing**:
Dicing cuts a limit surface into triangles by how large they look from the
camera.
_Owner:_ `include/umbra/render/frontend/subdivision/dicing.h`

**Watertight tessellation**:
A watertight tessellation cuts the shared edge of two faces at the same
points, so no crack opens.
_Owner:_ `src/render/frontend/subdivision/subdivision_tessellation.cc`

**Portal**:
A portal is a rectangle that marks an opening through which a dome light
shines.
_Owner:_ `include/umbra/shared/prim/light.h`

**IES profile**:
An IES profile is a measured table of how bright a lamp is in each direction.
_Owner:_ `src/render/frontend/delegate/ies_profile.h`

**Light shaping cone**:
A light shaping cone limits a light to the directions near its aim.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Normalized light**:
A normalized light keeps its total light when its size changes.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Exposure**:
Exposure scales light in stops. Each stop more doubles it.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

## Rendering

**Render settings**:
The render settings are the `UsdRender` prim that a render uses. They give the
render's camera, resolution and render products
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/render/frontend/delegate/render_settings_prim.h`

**Render product**:
A render product is an image file that a render writes. It holds render vars
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/shared/product/render_vars.h`

**Render var**:
A render var is one quantity per pixel that a render product holds, such as
the color (`color`) (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/shared/product/render_vars.h`
_Avoid:_ AOV

**Denoised color**:
The denoised color is a frame's color without its noise: the umbraDenoise
layer, which `umbra denoise` adds to the frame's file. Open Image Denoise
computes it from the color, albedo and normal of the whole image. The denoised
color keeps the color's alpha. A run never denoises
(docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
_Owner:_ `include/umbra/denoise/denoiser.h`

**Variance**:
The variance is the render var `variance`. It says how uncertain each pixel's
color still is. It is the variance of the pixel's mean, which falls toward 0
as the pixel's samples accumulate. `relativeVariance` is the variance over the
square of the mean. It gives the noise as a share of the pixel's brightness.
A pixel of mean 0.5 and variance 0.0025 has a relative variance of 0.01
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Owner:_ `docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md`
_Avoid:_ sample variance (the spread of single samples, which does not fall)

**Cryptomatte**:
Cryptomatte is the render vars `cryptoObject` and `cryptoMaterial`. For each
pixel, they hold the K objects or materials that the pixel's samples meet
first. Each has an ID hashed from its USD path. Each has its coverage too: the
share of the pixel's samples that met it. A manifest names every ID, so a
compositor picks a matte by name
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Owner:_ `docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md`
_Avoid:_ ID matte, object ID pass

**Projection**:
A projection is how a camera maps the directions it sees to points of its
image. There are two. In perspective, the rays leave one place and spread, so
far things look smaller. In an orthographic projection, the rays run side by
side, so a thing has one size at any distance.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Omni-directional stereo**:
Omni-directional stereo is a stereo pair of panoramic images from one camera,
one product per eye. Its rays leave a circle around the eye, each across its
own direction. So every direction is seen with the eyes apart
(docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md).
_Owner:_ `docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md`
_Avoid:_ ODS (in prose), stereo camera

**Shutter**:
The shutter is the interval of time that a frame integrates. It runs from the
camera's `shutter:open` to its `shutter:close`, relative to the frame. A frame
has no shutter when the render settings disable motion blur
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/shared/product/frame_parameters.h`

**Frame offset**:
A frame offset is a time relative to a frame, in frames. The frame itself is
at 0, and the next frame at 1. The shutter's open and close are frame
offsets, and so is the time of a motion sample
(docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/shutter_time.h`

**Shutter fraction**:
A shutter fraction is a time within the shutter, from 0 at its open to 1 at
its close. A ray carries the shutter fraction at which it is cast. The
devices move the scene to it (docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/shutter_time.h`

**Time code**:
A time code is a position on a stage's timeline, as USD counts it. Each
frame of a run renders the stage at one time code. The stage's time codes
per second say how long a time code lasts. A time code is not a frame's
number in the run (docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/time_code.h`

**Motion sample**:
A motion sample is the value of a transform or of a mesh's points at one time.
For a prim that moves, the times are equally spaced within the shutter. For
motion vectors when motion blur is disabled, the times are equally spaced
within the frame and the next (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Owner:_ `include/umbra/render/frontend/delegate/motion_samples.h`

**Motion vector**:
The motion vector is the render var `motionVector`. It says where on screen
the thing a pixel shows is moving, in pixels per frame toward the next frame.
Its X axis points right, and its Y axis points up. It comes from the first
hit's velocity at the sample's time, the camera's motion included.
_Owner:_ `docs/adr/0052-render-vars-are-named-as-hydra-names-them.md`

**Run**:
A run is one `umbra render` over its frames, from its first frame to its last.
It spans every process that resumes it. A run is pending, running, suspended,
completed, cancelled or failed
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Owner:_ `include/umbra/coordinator/checkpoint/checkpoint.h`
_Avoid:_ job, render for the whole run

**Run directory**:
The run directory holds every file that a run writes: its render products,
its checkpoints and its report. It is at `<root>/<scene>/<settings>/<frames>/`.
So the tasks of a render farm that share a root each have their own. What the
run directory holds decides whether a run starts, resumes or is refused
(docs/adr/0030-a-run-writes-into-its-own-directory.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Owner:_ `include/umbra/coordinator/directory/run_directory.h`
_Avoid:_ output directory, render folder

**Frame in progress**:
A frame in progress is a frame of a run that is started and not finished. On
the coordinator node, it is the frame whose passes the coordinator node hands
out and folds. Its checkpoint holds it. With `--to-pass`, a frame that reached
the pass and has passes left is in progress too, although nothing renders it. On
a render node, it is the frame that the devices render. The next frame is in
progress too, synced on the host ahead of the devices. So a render node has two
frames in progress at most (docs/adr/0036-frames-render-one-after-another.md).
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`
_Avoid:_ frame in flight

**Checkpoint**:
A checkpoint is the file from which an unfinished frame of a run goes on. It
holds the frame's product films and the passes they hold, with the run's
identity. The coordinator node writes it every 15 minutes while the frame
renders, as the run suspends, and when the frame stops at the pass of
`--to-pass`. A frame with a checkpoint is not finished, whether or not it has
images (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md,
docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md).
_Owner:_ `include/umbra/coordinator/checkpoint/checkpoint.h`
_Avoid:_ snapshot

**Resume**:
To resume is to continue a run that has not completed from the checkpoints in
its run directory. `umbra render` resumes whenever it finds one there, once it
knows that every checkpoint is of the same run. It skips the frames that are
finished. A frame with a checkpoint renders only the passes that the checkpoint
lacks (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Owner:_ `include/umbra/coordinator/checkpoint/resume.h`
_Avoid:_ restart (a run that starts over from its first frame)

**Suspend**:
To suspend is to stop a running run so that it can be resumed. The
coordinator node asks every render node to stop. The devices of each render
node finish the step each renders, and the render node sends its partial
films. A render node that sends no part of them for 15 s is lost. Then the
coordinator node writes the checkpoint of the frame in progress from its
product films, and after it the images of the passes so far
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md,
docs/adr/0093-a-suspend-does-not-wait-for-a-render-node-that-hangs.md).
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`
_Avoid:_ pause, for a run that ends its process

**Cancel**:
To cancel is to stop a running run at once. Its devices finish the step each
renders. The coordinator node writes nothing more of the frame in progress, and
deletes nothing, so what rendered since the last checkpoint is lost
(docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md).
_Owner:_ `include/umbra/coordinator/run/cancel_confirmation.h`
_Avoid:_ abort, kill

**Phase**:
A phase is one part of umbra's work that umbra times and reports
(docs/adr/0023-phases-are-timed-and-reported.md). Loading the stage is a
phase, once per run. The sync and the commit are phases, once per frame. Each
render product has two phases each frame: its render and its write.
The write of each checkpoint is a phase too. In `umbra encode`, measuring a
product's frames and encoding them are phases.
_Owner:_ `include/umbra/base/diagnostic/progress.h`
_Avoid:_ stage or step for a phase

**Hint**:
A hint is advice that umbra gives at the end of a run, on what held the render
back. Most hints find a cause in the system, such as a slow disk or a CPU limit.
The others find a choice of the run itself, such as a GPU left idle, or fewer
passes than devices. A hint says what was
measured, what explains it, and the remedy: what to change, with the value to
give it or the commands that measure one
(docs/adr/0025-a-run-ends-with-measured-hints.md).
_Owner:_ `include/umbra/shared/metric/hints.h`
_Avoid:_ suggestion, tip, recommendation

**Wait sampler**:
The wait sampler is what counts a process's waits on FUSE and virtiofs
mounts, which PSI misses. A thread of its own looks at every other thread of
the process, every 10 ms in a phase that reads or writes a file, and every
100 ms in a render. A look that finds a thread asleep in a read, a write or
a sync on such a mount counts one interval. A wait on virtiofs counts
toward the disk, and a wait on a FUSE network mount toward the network
(docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md). A
render node's heartbeat carries what its sampler caught, so that the IO
line of its coordinator node's machine counts it
(docs/adr/0077-a-hello-names-the-render-nodes-host.md).
_Owner:_ `include/umbra/base/machine/wait_sampler.h`
_Avoid:_ profiler, tracer

**umbraDenoise layer**:
The umbraDenoise layer is the denoised color that `umbra denoise` adds to a
frame's own file, beside the layers that the run wrote. Its attribute
`umbra:denoiseDevice` names the kind of device that denoised it. Its name is a
reserved var name, so no layer of a run takes its place
(docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md). A movie shows
the umbraDenoise layer when every frame of its product has it
(include/umbra/movie/movie_plan.h).
_Owner:_ `include/umbra/denoise/denoise_plan.h`

**Reserved var name**:
A reserved var name starts with `umbra` and an uppercase letter, as
`umbraDenoise` does. umbra keeps such names for the layers that it adds to a
frame's file, and a run refuses a render var so named as it starts. `umbrella`
is not one (docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
_Owner:_ `include/umbra/shared/product/render_vars.h`

**Denoise (the command)**:
`umbra denoise` denoises the frames that a scene's runs have rendered, on
disk, each into its own file, as the umbraDenoise layer. It finds the frames
as `umbra encode` does, and checks that a file is still the one that it read
before it replaces it
(docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
_Owner:_ `include/umbra/denoise/denoise.h`

**Denoise stats**:
The denoise stats are the figures of denoised frames, in `stats.denoise.json`
in the settings' directory: one entry per product and frame that a `umbra
denoise` denoised, with its time, its device and whether it was finished. Each
command joins its frames into the file. `umbra stats` shows them after the
frames.
_Owner:_ `include/umbra/denoise/denoise_stats.h`

**Movie**:
A movie is one HDR10 AV1 file in MP4, for people to play. `umbra encode`
makes it from a sequence of render products
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
_Owner:_ `include/umbra/movie/encode.h`
_Avoid:_ video, clip, sequence (the frames it is made from)

**Encode**:
To encode is to turn the frames of a render product into a movie. `umbra encode`
finds the frames in the run directories through the stage's render settings. A
frame that is not finished takes part with its image so far
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md,
docs/adr/0030-a-run-writes-into-its-own-directory.md,
docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md).
_Owner:_ `include/umbra/movie/encode.h`
_Avoid:_ export, transcode, render (which makes the frames)

**Encode stats**:
The encode stats are the figures of movies, in `stats.encode.json` beside
them: one entry per movie that the most recent `umbra encode` of the settings
makes, keyed by its name. `umbra stats` shows them after the frames.
_Owner:_ `include/umbra/movie/encode_stats.h`

**Reference image**:
A reference image is an image that the repository keeps of a reference scene,
in `tests/references/`. The release build renders it on the CPU device, and
review accepts it. The reference tests render the scene again and compare it
with the image, pixel by pixel, within a tolerance (CONTRIBUTING.md, Testing
policy).
_Owner:_ `tests/references/reference_image.h`
_Avoid:_ golden image, baseline (which is a benchmark's); reference alone,
beside the reference color space

**Measure**:
A measure is what a density is per unit of. It is solid angle for a
direction, area for a point on a surface, or wavelength. A density of one
measure becomes one of another only through the geometry between them. For
example, `ToSolidAngle` takes an `AreaDensity` to a `SolidAngleDensity`
(include/umbra/render/backend/density/density.h).
_Owner:_ `include/umbra/render/backend/density/density.h`

**Density**:
A density says how likely a sampling strategy is to draw a sample. It is per
unit of the strategy's measure, in a coordinate space. A sample's
contribution is divided by its density. Two strategies compare densities only
of one measure and one space. `SolidAngleDensity`, `AreaDensity` and
`WavelengthDensity` are the three types of density. A `SpectralDensity` holds
the four densities that a path's wavelengths give one sample
(docs/adr/0068-densities-are-typed-by-their-measure.md).
_Owner:_ `include/umbra/render/backend/density/density.h`
_Avoid:_ PDF, for this, outside citations; pdf; probability, which is a
discrete choice's

**Probability**: A probability says how likely a discrete choice is, such as
the choice of a light or of a lobe. It is a number in [0, 1], per unit of
nothing. A probability times the density of what is drawn after the choice
gives the sample's density (include/umbra/render/backend/density/density.h).
Choosing one of 4 lights with probability 0.25, then a direction of density
2 per steradian, gives a density of 0.5 per steradian.
_Owner:_ `include/umbra/render/backend/density/discrete_choice.h`
_Avoid:_ density, for this

**Delta**:
A delta is what a strategy has instead of a density when it draws a single
sample. A point light, a distant light of angle 0 and a perfectly specular
lobe each have one. Only that strategy can draw the sample, so its MIS weight
is 1. A `SampledDensity` is a density or a `Delta`
(include/umbra/render/backend/density/sampled_density.h).
_Owner:_ `include/umbra/render/backend/density/sampled_density.h`

**Ray**:
A ray is a straight line from a point, in one direction. The renderer follows
it to the first surface it meets.
_Owner:_ `include/umbra/base/math/ray.h`

**Path**:
A path is the chain of rays that one sample follows, from the camera, from
surface to surface, toward a light.
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Bounce**:
A bounce is the point where a path meets a surface and goes on in another
direction.
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Rendering equation**:
The rendering equation says that the light leaving a point is what the point
gives off, plus the light it receives and sends on.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Radiance**:
Radiance is the light that one ray carries. It is what a pixel averages.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Flux, intensity and irradiance**:
Flux is all the light that a source gives. Intensity is what it sends one way.
Irradiance is what lands on a patch of surface.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Photometry**:
Photometry measures light as an eye sees it, in lumens, candelas, lux and
nits.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Cosine factor**:
The cosine factor makes slanted light count less, since it spreads over more
surface.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Albedo**:
The albedo is the share of the arriving light that a surface sends back.
_Owner:_ `include/umbra/render/frontend/delegate/material.h`

**Matte surface**:
A matte surface, or Lambert's surface, sends light back evenly, so it looks
equally bright from every side.
_Owner:_ `include/umbra/render/backend/material/lambert.h`

**BSDF sampling**:
BSDF sampling draws the next direction of a path more often where the surface
sends more light.
_Owner:_ `include/umbra/render/backend/material/bsdf_sample.h`

**Light sampling**:
Light sampling draws a point on a light, and joins the surface to it by a
shadow ray.
_Owner:_ `include/umbra/render/backend/light/light_sampling.h`

**Path guiding**:
Path guiding learns, from the paths already traced, from which directions
light reaches each part of the scene. Later bounces go those ways more often.
A stage is guided only when its render settings author
`umbra:pathGuiding = true`
(docs/adr/0095-path-guiding-learns-before-the-image-renders.md).
_Owner:_ `include/umbra/render/backend/integrator/guided_bsdf.h`

**Guiding field**:
A guiding field is what path guiding learns: the scene split into regions,
each with a few lobes of the directions that light comes from. It gives a
density per steradian for a point and a direction, and draws directions with
that density.
_Owner:_ `include/umbra/render/backend/guiding/guiding_field.h`

**Main direction**:
The main direction of a guiding field at a point of a surface is the mean of
the heaviest lobe of the region that answers there, turned toward the point,
among the lobes in front of the surface: where the field expects the most light
to come from. The `guiding` render var shows it at each
pixel's first hit.
_Owner:_ `include/umbra/render/backend/guiding/guiding_field.h`

**Learning phase**:
A learning phase starts each guided frame. The coordinator node's own render
node traces small images of the frame through each camera, in a few rounds, and
the coordinator node trains the frame's guiding field on their light samples.
Every render node then renders the frame with that field. A display shows the
small images, enlarged, until the frame's own pixels replace them
(docs/adr/0095-path-guiding-learns-before-the-image-renders.md).
_Owner:_ `include/umbra/shared/pass/learning.h`

**Light sample**:
A light sample is what a bounce of a learning phase's path keeps: where the
bounce was, the direction it went in, the light that came back from there, the
density it was drawn with, and how far the light came from.
_Owner:_ `include/umbra/shared/pass/learning.h`

**Bounce record**:
A bounce record is what a path of a learning phase keeps of one of its first
bounces until it ends: where the bounce was, the direction it drew, the density
of that direction, the path throughput after it, the path's light so far, and
how far the next ray went. Once the path ends, each record gives a light sample.
_Owner:_ `include/umbra/render/backend/integrator/light_samples.h`

**Own render node**:
The own render node is the render node that `umbra render` forks on the
coordinator node's machine. It joins marked as such, and it alone traces a
learning phase. A run with `--devices=none,cpu` or `--devices=none,gpu` has
none, and fails when a frame of its stage is guided.
_Owner:_ `include/umbra/network/protocol/protocol.h`

**Guided bounce**:
A guided bounce draws its direction from a guiding field or from the BSDF, one
or the other at random, and divides by the density of the mix of the two. The
field's density is first multiplied by the cosine with the surface's normal.
The guided share, `kGuidedShare`, is the probability that the field draws.
_Owner:_ `include/umbra/render/backend/integrator/guided_bsdf.h`

**Guiding lobe**:
A guiding lobe is a bump of directions of a guiding field around one
direction, its mean: dense toward the mean, and thinner the farther a direction
turns away. It is a von Mises-Fisher lobe, whose width a number κ sets. A
BSDF's lobes are another thing: the directions into which a surface sends much
of its light.
_Owner:_ `include/umbra/render/backend/guiding/guiding_field.h`

**Infinite emitter**:
An infinite emitter is a distant light or a dome, so far away that every point
of the scene sees it alike.
_Owner:_ `include/umbra/render/backend/light/infinite_lights.h`

**Solid angle**:
A solid angle is how much of all directions a thing covers, seen from a point.
Its unit is the steradian.
_Owner:_ `include/umbra/render/backend/density/density.h`

**Integral**:
An integral is a sum over a continuous range, such as all the light that
reaches a pixel. Cut the range into many small pieces, and add up the value on
each piece times the size of the piece. The thinner the pieces, the closer the
sum comes to the integral.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Expected value**:
An expected value is what random draws give on average: the mean to which many
draws come closer and closer. It is each result times its probability, added
up. A single draw may never give it.
_Owner:_ `include/umbra/render/backend/density/density.h`

**Monte Carlo estimation**:
Monte Carlo estimation finds a total too complex to compute from the mean of
random samples.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Noise**:
Noise is what is left of the error of random samples. Four times the samples
halve it.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Firefly**:
A firefly is a pixel far too bright, from one rare sample that counts for too
much.
_Owner:_ `include/umbra/render/backend/density/mis_weight.h`

**Importance sampling**:
Importance sampling draws more samples where more light is, and lets each
count for less.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Stratification**:
Stratification draws one sample in each cell of a grid, so samples neither
clump nor leave gaps.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**PMJ02 sequence**:
A PMJ02 sequence orders the samples so that every prefix of it is well spread.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Blue noise**:
Blue noise makes the errors of neighboring pixels differ, so the image's noise
looks fine.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Sampling domain**:
A sampling domain is the set of random numbers that one choice of a sample
draws from, apart from the others.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Multiple importance sampling**:
Multiple importance sampling joins the samples of two strategies, each
weighted by how well its strategy suits it.
_Owner:_ `include/umbra/render/backend/density/mis_weight.h`

**Inversion**:
Inversion turns a uniform number (see **Uniform number**) into an uneven
choice. Inversion lays the choices end to end over the number's range, each as
wide as its probability, and takes the one where the number falls.
_Owner:_ `include/umbra/render/backend/density/discrete_choice.h`

**Uniform sampling of a shape**:
Uniform sampling makes every square centimeter of a shape as likely as any
other.
_Owner:_ `include/umbra/render/backend/light/shape_sampling.h`

**Pinhole camera**:
A pinhole camera sees every point through one tiny hole, so everything is
sharp.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Thin lens**:
A thin lens gathers light over an opening, and brings one distance into focus.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Depth of field**:
Depth of field is the range of distances that looks sharp. It narrows as the
lens opens.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Motion blur**:
Motion blur is the smear of what moves while the shutter is open.
_Owner:_ `include/umbra/render/frontend/delegate/motion.h`

**Pixel filter**:
The pixel filter says where around its center a pixel takes its samples, and
how often.
_Owner:_ `include/umbra/render/backend/pixel/pixel_filter.h`

**Running mean**:
A running mean is kept up to date as samples arrive, with only the mean and
their count.
_Owner:_ `include/umbra/shared/film/film_layout.h`

**Alpha**:
Alpha is the share of a pixel that is covered by what the camera sees.
_Owner:_ `include/umbra/shared/product/render_vars.h`

**Light path expression**:
A light path expression picks the light of the paths whose events match a
pattern.
_Owner:_ `include/umbra/shared/product/render_vars.h`

**Data window**:
The data window is the rectangle of pixels that is rendered, inside the image
or beyond its edges.
_Owner:_ `include/umbra/shared/product/image.h`

**Crop**:
A crop is a rectangle of pixels that one run renders, chosen on the command
line. Each product renders the part that its data window and the crop both
cover.
_Owner:_ `include/umbra/shared/product/crop.h`
_Avoid:_ render region, border

**Aspect ratio conform**:
Conforming fits the camera's aperture to an image of another shape.
_Owner:_ `include/umbra/shared/product/image.h`

**Denoising**:
Denoising replaces each pixel by a blend of similar pixels near it.
_Owner:_ `include/umbra/denoise/denoiser.h`

**Denoise features**:
The denoise features are clean images of the albedo and the normals, which
show where the real edges are.
_Owner:_ `include/umbra/denoise/denoiser.h`

**Display view**:
A display view fits the wide range of a scene's light into what a screen can
show.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Render plan**:
A render plan lists the files and frames that a stage will give, before
anything slow starts.
_Owner:_ `include/umbra/render/frontend/session/session.h`

## Geometry

**Coordinate space**:
A coordinate space is a frame: an origin and three right-handed axes in
meters. A point, a vector or a normal is given by its coordinates in one.
umbra has six: world, object, camera, light, dome and shading
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ coordinate system, frame of reference, basis

**World space**:
World space is the stage's frame once its units are meters. Every prim is
placed in it, and every ray of a render travels in it.
_Owner:_ `include/umbra/base/math/spaces.h`

**Object space**:
Object space is a prototype's own frame, in which its points are authored.
Each instance places it in world space.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ local space, model space

**Camera space**:
Camera space is the camera's frame. Its origin is at the center of the lens,
and the camera looks down its −Z axis. Its X axis points to the right of the
image, and its Y axis points up.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ view space, eye space

**Light space**:
Light space is a light's own frame, in which the light's shape is centered at
the origin.
_Owner:_ `include/umbra/base/math/spaces.h`

**Dome space**:
Dome space is the frame of a dome light's texture, with its top pole along
+Y. The directions that look up the texture are given in it. The dome's
orientation carries dome space into the dome's light space. When the stage
asks for it, the orientation aligns the pole with the stage's up axis.
_Owner:_ `include/umbra/base/math/spaces.h`

**Shading space**:
Shading space is the frame of a surface at a point, with the surface's normal
along an axis. A BSDF is written in it.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ tangent space, for this

**Point**:
A point is a position in a coordinate space. Two points do not add. Their
difference is a vector.
_Owner:_ `include/umbra/base/math/values.h`

**Vector**:
A vector is a displacement in a coordinate space, of any length. The
difference of two points is a vector, and so is a ray's direction before it
is normalized. A transform carries a vector without the translation.
_Owner:_ `include/umbra/base/math/values.h`

**Direction**:
A direction is a vector of unit length. Normalizing a vector makes one, and
gives the vector's length too. A construction that checks the length makes
one as well. A cosine is taken only between directions and normals. A
transform carries a direction as a vector. The image is a vector, since the
transform may scale it.
_Owner:_ `include/umbra/base/math/direction.h`

**Ray parameter**:
The ray parameter t says how far along a ray a point lies, in o + t·d. It
counts lengths of the ray's direction d. It is a distance in meters only when
d is a direction, of unit length. With d of length 2, t = 3 lies 6 m from o.
_Owner:_ `include/umbra/base/math/ray.h`
_Avoid:_ distance, for a ray whose direction may have any length

**Normal**:
A normal is the unit vector perpendicular to a surface at a point. A
transform carries a normal by the inverse transpose of its linear part, not as
it carries a vector. That keeps the normal perpendicular to the surface.
_Owner:_ `include/umbra/base/math/values.h`

**Transform**:
A transform is an affine map from one coordinate space to another, for row
vectors. It carries the points, vectors and normals of the one space into the
other. Two transforms compose left to right
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Owner:_ `include/umbra/base/math/transform.h`
_Avoid:_ matrix, for this

**Quantity**:
A quantity is a number with its unit. An angle in radians, a length in
meters, a luminance in nits, a duration and a size in bytes are quantities.
Quantities of one unit add and compare. They change unit only through a named
conversion (docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/quantity.h`

**Index**:
An index is a position in an ordered sequence of one kind: a frame, a pass or
a render product. Indices step and order. The difference of two indices is a
count (docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/index.h`

**Count**:
A count is how many of one kind there are, such as samples per pixel or
passes. Counts of different kinds do not mix
(docs/adr/0069-quantities-carry-their-unit.md).
_Owner:_ `include/umbra/base/quantity/index.h`

**Screen space**:
Screen space is the flat window that the camera looks through, with y up.
_Owner:_ `include/umbra/base/math/spaces.h`

**Raster space**:
Raster space is the image's grid of pixels, counted from the top left.
_Owner:_ `include/umbra/base/math/spaces.h`

**Unit square**:
The unit square is where a pair of uniform numbers (see **Uniform number**)
lies, before it is mapped onto a lens or a light.
_Owner:_ `include/umbra/base/math/spaces.h`

**Interpolation**:
Interpolation finds a value part of the way between two known ones.
_Owner:_ `include/umbra/base/math/values.h`

**Dot product**:
The dot product of two directions says how closely they agree: 1 when alike, 0
at a right angle.
_Owner:_ `include/umbra/base/math/direction.h`

**Self-intersection**:
Self-intersection is a ray that hits the surface it leaves, since rounding put
its start a little below it.
_Owner:_ `include/umbra/base/math/reach.h`

**Reach**:
A point's reach is the size of the numbers that placed it. It says how far
rounding may have moved the point.
_Owner:_ `include/umbra/base/math/reach.h`

**Scale of a transform**:
The scale of a transform is how much it grows a small patch of surface or of
directions.
_Owner:_ `include/umbra/base/math/transform.h`

**Perspective divide**:
The perspective divide shrinks each thing by its distance.
_Owner:_ `include/umbra/base/math/projection.h`

**Rotation**:
A rotation is a turn about an axis, held as four numbers.
_Owner:_ `include/umbra/base/math/rotation.h`

**Slerp**:
Slerp blends two rotations at an even speed along the shorter way round.
_Owner:_ `include/umbra/base/math/rotation.h`

**Polar decomposition**:
The polar decomposition splits a transform into a stretch, a turn and a slide.
_Owner:_ `include/umbra/base/math/decomposition.h`

**Box**:
A box is the space between two corners, with its sides along the axes.
_Owner:_ `include/umbra/base/math/box.h`

**Acceleration structure**:
An acceleration structure is a tree of boxes around the geometry, or BVH. A
ray that misses a box skips all it holds.
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Surface area heuristic**:
The surface area heuristic says how costly a tree of boxes is to search, from
the boxes' surface areas.
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Refit and rebuild**:
A refit resizes the boxes of a tree whose geometry moved. A rebuild sorts the
geometry into boxes afresh.
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Watertight tracing**:
Watertight tracing never lets a ray slip between two triangles that share an
edge.
_Owner:_ `src/device/cpu/bvh.cc`

## Color

**Reference color space**:
The reference color space is ACEScg. It is the color space of every color
value in render data, and of every texel once the renderer reads it
(docs/adr/0007-spectral-rendering-from-acescg.md).
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Spectral uplift**:
Spectral uplift converts an ACEScg color into a spectrum that the renderer
samples per wavelength. It scales the spectrum by its spectral kind:
reflectance, unbounded or illuminant
(docs/adr/0007-spectral-rendering-from-acescg.md,
include/umbra/render/backend/spectrum/uplift.h).
_Owner:_ `include/umbra/render/backend/spectrum/uplift.h`

**Hero wavelength**:
The hero wavelength is the wavelength that a path draws. It leads the three
others that the path carries. Each of them lies a quarter of the visible range
after the one before
(docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md,
include/umbra/render/backend/spectrum/wavelengths.h).
_Owner:_ `include/umbra/render/backend/spectrum/wavelengths.h`

**Observer**:
The observer is the CIE 1931 2° standard observer: an eye's response to each
wavelength. umbra reduces the light of a path to CIE XYZ through it
(include/umbra/render/backend/spectrum/observer.h).
_Owner:_ `include/umbra/render/backend/spectrum/observer.h`

**White**:
White is the spectrum whose color is ACEScg's (1, 1, 1), that of daylight near
6000 K. An authored reflectance color is the color the reflectance has under
white. An illuminant's uplift is scaled by white
(include/umbra/render/backend/spectrum/observer.h).
_Owner:_ `include/umbra/render/backend/spectrum/observer.h`

**Spectrum**:
A spectrum is how much light there is at each wavelength.
_Owner:_ `include/umbra/render/backend/spectrum/sampled_spectrum.h`

**Spectral density**:
A spectral density holds how likely each of a path's four wavelengths was to
draw a sample.
_Owner:_ `include/umbra/render/backend/density/spectral_density.h`

**CIE XYZ**:
CIE XYZ describes a color by three numbers, one per response of the eye.
_Owner:_ `include/umbra/base/colorimetry/colorimetry.h`

**Chromaticity**:
Chromaticity is a color without its brightness.
_Owner:_ `include/umbra/base/colorimetry/colorimetry.h`

**Color space**:
A color space says what red, green, blue and white a triple of numbers means.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Linear and encoded values**:
Linear values grow as the light does. Encoded values are bent to suit the eye
and the screen.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Chromatic adaptation**:
Chromatic adaptation converts colors from one white to another, so that white
stays white.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Blackbody**:
A blackbody glows only from its heat, and its temperature alone sets its
color.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Tone mapping**:
Tone mapping squeezes light with no upper limit into the range of a screen.
_Owner:_ `include/umbra/movie/encode.h`

**Perceptual quantizer**:
The perceptual quantizer, PQ, spaces the steps of brightness as the eye tells
them apart.
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

**HDR10 metadata**:
HDR10 metadata tells a player how bright a movie was mastered, and how bright
it gets.
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

**Chroma subsampling**:
Chroma subsampling keeps a brightness for every pixel, and a color for each
block of four. The color lies on the block's top left pixel.
_Owner:_ `include/umbra/movie/hdr10.h`

**Video coding**:
Video coding predicts each picture from others, and stores only what the
prediction missed.
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

## The machine

**NUMA node**:
A NUMA node is a group of CPU cores with memory of its own. The memory of
another node is slower to reach.
_Owner:_ `include/umbra/base/machine/cpu_topology.h`

**First touch**:
Linux places a page of memory on the node of the first thread that touches it,
not of the one that asked for it.
_Owner:_ `include/umbra/base/machine/memory_policy.h`

**Affinity**:
A thread's affinity is the set of logical CPUs that it may run on. A new thread
starts with the affinity of the thread that creates it.
_Owner:_ `include/umbra/base/machine/cpu_affinity.h`

**Shared caches**:
A cache is a small, fast memory close to a core. Some cores and threads share
one.
_Owner:_ `include/umbra/base/machine/cpu_topology.h`

**Page cache**:
The page cache keeps file pages that were read in free memory, in case they
are read again.
_Owner:_ `include/umbra/base/machine/io_wait.h`

**Control group**:
A control group, or cgroup, is a set of processes whose memory and CPU time
Linux limits together.
_Owner:_ `src/base/machine/cgroup.h`

**CPU throttling**:
CPU throttling stops a cgroup that has spent its CPU time, until its next
period starts. The throttled share is the share of the periods in which that
happened.
_Owner:_ `include/umbra/base/machine/system_figures.h`

**Memory reclaim**:
Memory reclaim takes pages back from a cgroup at its memory limit.
_Owner:_ `include/umbra/base/machine/system_figures.h`

**Thermal throttling**:
Thermal throttling slows a processor that gets too hot.
_Owner:_ `include/umbra/base/machine/node_figures.h`

**Pressure stall information**:
Pressure stall information, PSI, is the share of time that some task stood
still, for want of CPU, memory or IO.
_Owner:_ `include/umbra/base/machine/io_wait.h`

**FUSE wait**:
A FUSE wait is a thread asleep until a server outside the kernel answers its
read.
_Owner:_ `include/umbra/base/machine/thread_wait.h`

**Counter growth**:
A counter only rises, so two readings of it tell what happened between them.
_Owner:_ `include/umbra/base/machine/machine_sample.h`

**Kind of file system**:
The kind of file system says whether a file is on a local disk or across a
network.
_Owner:_ `include/umbra/base/machine/file_system.h`

**Floating-point number**:
A floating-point number keeps a fixed count of digits, so large numbers have
large gaps between them.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Subnormal number**:
A subnormal number is so close to zero that it has fewer digits. Many
processors handle it slowly.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Flush to zero**:
Flush to zero is a mode of a thread that turns subnormal numbers into zero.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Thread setup**:
Each thread sets its floating-point mode, its signal stack and its name before
it works.
_Owner:_ `include/umbra/base/thread/thread_setup.h`

**Signal stack**:
A signal stack is spare memory for the crash handler, for a thread that has
used up its own.
_Owner:_ `include/umbra/base/thread/signal_stack.h`

**Signal-safe code**:
Signal-safe code runs inside a signal handler. It neither allocates nor locks,
since the thread may hold that lock.
_Owner:_ `apps/umbra/stack_trace.h`

**Thread stacks**:
The thread stacks are the report, on demand, of the calls that each thread is
in.
_Owner:_ `apps/umbra/thread_stacks.h`

**Multicast DNS**:
Multicast DNS, mDNS, asks every machine of the local network for a name, with
no server.
_Owner:_ `include/umbra/base/bridge/mdns/records.h`

**Service records**:
Service records, or DNS-SD, say which services a network has, and at which
address and port.
_Owner:_ `include/umbra/base/bridge/mdns/records.h`

**Message authentication code**:
A message authentication code, such as HMAC, is a tag that only a holder of
the secret key can make.
_Owner:_ `include/umbra/base/bridge/sodium/sodium.h`

**Constant-time comparison**:
A constant-time comparison checks every byte, even after one differs, so its
duration tells nothing.
_Owner:_ `include/umbra/base/bridge/sodium/sodium.h`

**Crash-safe write**:
A crash-safe write puts a file beside the old one, then renames it over the
old one.
_Owner:_ `include/umbra/base/bridge/oiio/oiio.h`

## How the code is built

**Single-source code**:
Single-source code is written once, and compiled for CPUs and GPUs alike.
_Owner:_ `include/umbra/base/core/single_source.h`

**Nonblocking function**:
A nonblocking function never allocates memory and never waits for a lock.
_Owner:_ `include/umbra/base/core/single_source.h`

**Invariant**:
An invariant is a condition that always holds. An assertion checks it, and
stops the program when it is broken.
_Owner:_ `include/umbra/base/core/safety.h`

**Contract**:
A contract is what a function asks of its caller, and what it promises in
return.
_Owner:_ `include/umbra/base/core/safety.h`

**Lock order**:
A lock order says which of two locks a thread takes first when it holds both.
Every thread follows it, so no two threads wait for each other's lock forever.
_Owner:_ `include/umbra/base/core/safety.h`

**Error as a value**:
A function that may fail returns either its result or an error, which the
caller must look at.
_Owner:_ `include/umbra/base/core/error.h`

**Handle owner**:
A handle owner holds a resource of a library, and releases it when it goes.
_Owner:_ `include/umbra/base/core/handle_owner.h`

**Bridge**:
A bridge makes one dependency easy to use from umbra: its errors, its handles
and its log.
_Owner:_ `src/base/bridge/README.md`

**Scene index chain**:
A scene index chain is a row of filters that the stage's prims pass on their
way to the renderer.
_Owner:_ `src/render/frontend/delegate/scene_index.h`

**Composed stage**:
A stage is one tree of prims, composed from layers of files.
_Owner:_ `include/umbra/base/bridge/usd/stage.h`

**Value clips**:
Value clips are files that each hold a span of an animation.
_Owner:_ `include/umbra/base/bridge/usd/stage.h`

**Log filter and sink**:
The log filter drops the messages that nobody asked for. The sink shows the
others.
_Owner:_ `include/umbra/base/diagnostic/log.h`

**Fraction**:
A fraction is a share of a whole, from 0 to 1.
_Owner:_ `include/umbra/base/quantity/fraction.h`

**Uniform number**:
A uniform number is a random number from 0 up to 1, with 1 left out, where
every part of the range is as likely as any other of its size. It is the
sampler's draw, which inversion turns into a choice. It is not a fraction: it
is a place to land, not a share of a whole.
_Owner:_ `include/umbra/base/quantity/uniform_number.h`

**Largest remainders**:
The method of largest remainders rounds shares so that they still add up to
the whole.
_Owner:_ `include/umbra/base/quantity/apportion.h`

**Rational**:
A rational is an exact ratio of two whole numbers, such as a frame rate of
24000/1001.
_Owner:_ `include/umbra/base/quantity/rational.h`

**Module graph**:
The module graph says which modules may use which. It has no cycles.
_Owner:_ `forge/modules.py`

**Affected checks**:
The affected checks are those that a change needs, by the files it touches.
_Owner:_ `forge/changes.py`

**Content digest**:
A content digest is a short code computed from bytes. It changes when any of
them does.
_Owner:_ `forge/layer_image.py`

**Fuzzing corpus**:
A fuzzing corpus is the kept inputs that led a program down new ways.
_Owner:_ `forge/fuzz_code_change.py`

**Median and spread**:
The median is the middle value of many timings. The spread is the width of
their middle half.
_Owner:_ `bench/micro.h`

**Noise band**:
The noise band is the range within which two timings do not differ for
certain.
_Owner:_ `bench/micro.h`

**Mark with hysteresis**:
A mark with hysteresis appears at a high threshold, and goes only below a
lower one.
_Owner:_ `apps/umbra/figure_marks.h`

**Stats comparison**:
The stats comparison sets each frame of a run beside the same frame of
another.
_Owner:_ `apps/umbra/stats_compare.h`

**Frame to look at**:
A frame to look at is a frame of a run that `umbra stats` names as possibly
wrong: black or almost black, much brighter or darker than both its
neighbors, with dropped samples far above the run's, or sat out by a device.
Its finding is a warning.
_Owner:_ `apps/umbra/stats_findings.h`

**Lit pixels**:
The lit pixels of a product are the pixels of its color whose red, green or
blue is not 0. The report of a frame keeps their count. A count of 0 makes
the frame black, and a count under 1% of the pixels almost black.
_Owner:_ `include/umbra/coordinator/image/lit_pixels.h`

**Mean luminance**:
The mean luminance of a product is how bright its color is, on average over
its pixels, as the eye sees it. The report of a frame keeps it, and a frame
whose product is much brighter or darker than in both its neighbors is a
frame to look at.
_Owner:_ `include/umbra/coordinator/image/lit_pixels.h`

## Acronyms

This section says what the acronyms and abbreviations of umbra's documents
and code stand for. Where umbra has a term of its own for the concept, the
entry names it.

**AABB**:
Axis-aligned bounding box: the smallest box, with faces parallel to the axes,
that holds a piece of geometry. Every node of a BVH holds one
(include/umbra/base/math/box.h).
See **Box**.

**ABI**:
Application binary interface: how compiled code calls other compiled code. It
covers the calling convention, type layouts and symbol names.

**ACES**:
Academy Color Encoding System: the framework of color spaces and transforms
for film and television, from the Academy of Motion Picture Arts and Sciences.

**ACEScg**:
The ACES color space for computer graphics. It is linear, on the AP1
primaries, with the ACES white point, near D60. It is umbra's reference color
space.
See **Reference color space**.

**ACLE**:
Arm C Language Extensions: the intrinsics and macros through which C and C++
reach Arm instructions and system registers, such as the FPCR.

**ACM**:
Association for Computing Machinery: the society that publishes TOG and holds
SIGGRAPH.

**ADR**:
Architecture decision record: one decision about how umbra is built, with its
context and its consequences, in `docs/adr/`.

**AOV**:
Arbitrary output variable: a quantity per pixel that a renderer writes besides
its color. Hydra binds render buffers by AOV name. umbra says render var.

**AP1**:
ACES primaries 1: the red, green and blue primaries of ACEScg.

**Ar**:
Asset resolution: OpenUSD's library that resolves an asset path to the file it
names. The path is, for example, a texture's or an `.oso` shader's.

**ASan**:
AddressSanitizer: a compiler instrumentation that stops a program at an
out-of-bounds access, a use after free or a leak.

**AV1**:
AOMedia Video 1: the royalty-free video codec of the Alliance for Open Media.
libaom encodes it. It is the codec of a movie.

**AVX2, AVX-512**:
Advanced Vector Extensions 2 and 512: x86 SIMD instruction sets on 256-bit and
512-bit registers.

**BLAS**: Bottom-level acceleration structure: the BVH over one prototype's
triangles, or over one shaped light's single primitive, in its object space.
The TLAS places it once per instance. At a commit, a device keeps, refits or
rebuilds each BLAS (include/umbra/device/memory/accel_update.h). A CPU
device's BLASes are Embree's geometry scenes. A GPU's are OptiX's GASes.
See **Acceleration structure**.

**BMI2**:
Bit Manipulation Instruction Set 2: x86 instructions on the bits of an
integer, part of `x86-64-v3`.

**BOLT**:
Binary Optimization and Layout Tool: LLVM's optimizer that reorders the code
of a linked binary from a profile of its runs.

**BRDF**:
Bidirectional reflectance distribution function: the reflective half of a
BSDF (include/umbra/render/frontend/delegate/material.h).

**BSDF**: Bidirectional scattering distribution function: how much of the
light that arrives at a surface point from one direction leaves it in
another. The light leaves by reflection or transmission
(include/umbra/render/frontend/delegate/material.h).
_Owner:_ `include/umbra/render/frontend/delegate/material.h`

**BT.709, BT.2020, BT.2100**:
ITU-R Recommendations of the BT series (broadcasting service, television),
also written Rec.709, Rec.2020 and Rec.2100. BT.709 is the color space of HD
television. BT.2020 is the wide gamut of UHD television. BT.2100 is HDR
television, whose PQ encoding a movie uses.

**BTDF**:
Bidirectional transmittance distribution function: the transmissive half of a
BSDF (include/umbra/render/frontend/delegate/material.h).

**BVH**:
Bounding volume hierarchy: a tree of AABBs over geometry. Through it, a ray
finds what it hits without testing every triangle. A CPU device's
acceleration structures are BVHs, and so are OptiX's GAS and IAS on a GPU
(include/umbra/device/memory/accel_update.h).
See **Acceleration structure**.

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
Illumination. Its 1931 standard observer defines the XYZ color space. Every
RGB color space is built from XYZ. The primaries and white points of an RGB
color space are given in CIE xy chromaticities.

**CLF, CTF**:
Common LUT Format, of the Academy, and Color Transform Format, its OpenColorIO
superset. Both are files that hold a chain of color transforms.

**CTA-861**:
The Consumer Technology Association's standard for uncompressed video over
digital interfaces. Its part 3, CTA-861.3, defines MaxCLL and MaxFALL.

**CUDA**:
NVIDIA's platform and C++ dialect for programs that run on its GPUs. The name
first stood for Compute Unified Device Architecture.

**D60, D65**:
CIE daylight illuminants of about 6000 K and 6504 K, used as white points. D60
is near the ACES white point. D65 is the white point of sRGB, BT.2020 and
P3-D65.

**DAZ**:
Denormals are zero: a floating-point mode that reads subnormal inputs as zero
(include/umbra/base/thread/floating_point.h).
See **Flush to zero**.

**DCC**:
Digital content creation: an application that artists build scenes in, such
as Houdini, Maya or Blender.

**DCO**:
Developer Certificate of Origin: the statement, in `DCO`, that a contributor
signs off on each commit, with `git commit -s`.

**DNS-SD**:
DNS-based service discovery (RFC 6763): finding the instances of a service
through their PTR, SRV and TXT records. A render node finds its coordinator
node by DNS-SD over mDNS
(docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
See **Service records**.

**DOI**:
Digital object identifier: the persistent identifier of a paper, resolved at
`https://doi.org/`.

**DSSE**:
Dead Simple Signing Envelope: the format of a signed attestation. It holds an
in-toto statement and its signatures.

**EGSR**:
Eurographics Symposium on Rendering: the yearly conference on rendering of the
Eurographics association.

**ELF**:
Executable and Linkable Format: the file format of Linux executables and
shared libraries.

**EXR**:
OpenEXR: the high dynamic range image file format of render products and
checkpoints. Its channels are floating-point, in one part or several.

**F16C**:
x86 instructions that convert between 16-bit and 32-bit floats.

**FMA**:
Fused multiply-add: `a × b + c` in one instruction, rounded once.

**FNV-1a**:
Fowler–Noll–Vo hash, variant 1a: a fast, non-cryptographic hash of bytes.

**FPCR**:
Floating-point control register: the arm64 register of a thread that sets the
thread's rounding and its FTZ mode (include/umbra/base/thread/floating_point.h).

**FTZ**:
Flush to zero: a floating-point mode that writes subnormal results as zero
(include/umbra/base/thread/floating_point.h).
See **Flush to zero**.

**FUSE**:
Filesystem in userspace: a Linux file system whose reads and writes a
server outside the kernel answers. sshfs is one. virtiofs works the same
way, with the host of a virtual machine as its server
(include/umbra/base/machine/thread_wait.h).
See **FUSE wait**.

**GAS**:
Geometry acceleration structure: OptiX's BLAS, a BVH over the triangles of a
prototype (src/device/gpu/backend/accel.h).
See **Acceleration structure**.

**GHCR**:
GitHub Container Registry, `ghcr.io`: where umbra's container images are
published.

**HDR**:
High dynamic range: images and displays whose luminance reaches far beyond a
paper white, as opposed to SDR.

**HDR10**:
The HDR video format of a movie: 10-bit PQ on BT.2020 primaries. It carries
the static metadata of SMPTE ST 2086 and CTA-861.3
(include/umbra/base/bridge/ffmpeg/movie.h).
See **HDR10 metadata**.

**HMAC**:
Hash-based message authentication code (RFC 2104): a tag computed from a
secret key and a message, through a hash. A coordinator node and a render node
prove that they hold the cluster token with it. Each sends the HMAC-SHA-256 of
the other's challenge (include/umbra/network/transport/token.h).
See **Message authentication code**.

**HPG**:
High-Performance Graphics: the yearly conference on the performance of
graphics systems and algorithms.

**I3D**:
ACM SIGGRAPH Symposium on Interactive 3D Graphics and Games.

**IAS**:
Instance acceleration structure: OptiX's TLAS, a BVH over the instances. Each
instance points at its prototype's GAS (src/device/gpu/backend/accel.h).
See **Acceleration structure**.

**IES**:
Illuminating Engineering Society: the North American lighting society. An IES
profile is a file in its LM-63 format. A light's `shaping:ies:file` names the
profile (src/render/frontend/delegate/ies_profile.h).
See **IES profile**.

**IESNA**:
Illuminating Engineering Society of North America: the IES's former name. LM-63
was first published under it.

**IETF**:
Internet Engineering Task Force: the body that publishes the internet's
standards as RFCs.

**ISA**:
Instruction set architecture: the instructions a processor runs, such as
x86-64 with AVX2, or arm64 with NEON.

**ISOBMFF**:
ISO base media file format (ISO/IEC 14496-12): the structure of boxes that MP4
files are made of.

**ISPC**:
Intel Implicit SPMD Program Compiler: the compiler of Open Image Denoise's CPU
kernels. It runs one instance of a program per SIMD lane.

**IWYU**:
Include what you use: the rule, and its tool, that a file includes the header
of every name it uses, and no other.

**JCGT**:
Journal of Computer Graphics Techniques: an open-access journal of practical
rendering methods.

**LFS**:
Git Large File Storage: a Git extension that keeps large files outside the
repository, by pointer.

**LM-63**:
The IES standard file format for photometric data (ANSI/IES LM-63-19), in
which an IES profile is written. LM names the IES's series of lighting
measurement documents (src/render/frontend/delegate/ies_profile.h).

**LPE**:
Light path expression: a regular expression over the events of a light path.
It is the source of a render var whose `sourceType` is `lpe`
(include/umbra/shared/product/render_vars.h).
See **Light path expression**.

**LTO**:
Link-time optimization: optimizing across translation units when the program
is linked. The release preset uses it.

**MaxCLL, MaxFALL**:
Maximum content light level and maximum frame-average light level
(CTA-861.3), in cd/m². MaxCLL is the brightest pixel of a movie. MaxFALL is
the brightest mean of one of its frames. An HDR10 player reads them to
tone-map the movie.
See **HDR10 metadata**.

**mDNS**:
Multicast DNS (RFC 6762): DNS questions and answers sent to every host on the
local link, with no DNS server. A coordinator node announces its cluster by
mDNS (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
See **Multicast DNS**.

**MIS**:
Multiple importance sampling: combining samples drawn from several
distributions. Each sample is weighted by how well its distribution suits it.
MIS compares densities of one measure
(docs/adr/0068-densities-are-typed-by-their-measure.md).
See **Multiple importance sampling**.

**MP4**:
MPEG-4 Part 14 (ISO/IEC 14496-14): the file format, on ISOBMFF, that holds a
movie.

**MPI**:
Message Passing Interface: the standard interface of programs that run across
the machines of a cluster.

**MXCSR**:
The control and status register of x86 SSE. It sets a thread's rounding and
its FTZ and DAZ modes (include/umbra/base/thread/floating_point.h).

**NDC**: Normalized device coordinates: positions on an image or a screen
window, scaled so that the window spans 0 to 1 on each axis
(include/umbra/base/math/spaces.h). NDC is not a coordinate
space, since the camera's projection onto its image is not affine.
_Owner:_ `include/umbra/base/math/spaces.h`

**NEON**:
Arm's SIMD instruction set on 128-bit registers, Advanced SIMD. NEON is a
name, not an acronym.

**NTSC**:
National Television System Committee. Its color television slowed frame rates
by 1000/1001, so 24 frames per second became 23.976.

**NUMA**:
Non-uniform memory access: a machine whose memory is split among nodes, each
closest to its own cores. A CPU device is one NUMA node.
See **NUMA node**.

**OBU**:
Open bitstream unit: the unit an AV1 stream is made of, a header and its
payload.

**OCI**:
Open Container Initiative: the specifications of container images and
runtimes that umbra's images follow.

**OCIO**:
OpenColorIO: the library of color transforms. `$OCIO` names its config.

**OIDC**:
OpenID Connect: an identity layer over OAuth 2.0. A GitHub Actions job proves
its identity by an OIDC token when it signs a release.

**OIDN**:
Intel Open Image Denoise: the library that denoises a frame's color into its
denoised color, for `umbra denoise`.

**OIIO**:
OpenImageIO: the library that reads and writes umbra's images.

**OpenSSF**:
Open Source Security Foundation: the foundation whose Best Practices badge
umbra holds.

**OSL**:
Open Shading Language: a language of shaders for path tracers. An `.oso` file
is a shader compiled by `oslc`.

**P3, P3-D65**:
The wide color gamut of DCI-P3, from the Digital Cinema Initiatives. P3-D65
has the D65 white point. It is the mastering display of a movie.

**PBRT**:
Physically Based Rendering: From Theory to Implementation, by Pharr, Jakob and
Humphreys, and its renderer, pbrt.

**PCIe**:
PCI Express (Peripheral Component Interconnect Express): the bus that joins a
GPU to its host's CPU and memory.

**PDF**:
Probability density function: in a Monte Carlo estimator, the density with
which a sample is drawn. The sample's contribution is divided by it
(include/umbra/render/backend/sampler/sampler.h). umbra says density.
See **Density**.

**PGL**:
Intel Open Path Guiding Library, or Open PGL: the library that trains guiding
fields, behind the bridge of `include/umbra/base/bridge/openpgl/field.h`.
See **Path guiding**.

**PMJ02**:
Progressive multi-jittered (0, 2) sequence: the sequence that a pixel's
samples are drawn from. It is well spread at every prefix
(include/umbra/render/backend/sampler/sampler.h).
See **PMJ02 sequence**.

**PQ**:
Perceptual quantizer (SMPTE ST 2084): the transfer function of HDR10. It
encodes absolute luminance, up to 10000 cd/m², in steps the eye cannot tell
apart (include/umbra/base/bridge/ffmpeg/movie.h).
See **Perceptual quantizer**.

**PSI**:
Pressure stall information: the share of time that tasks stalled waiting for
CPU, memory or IO. Linux reports it per system and per cgroup
(include/umbra/base/machine/io_wait.h).
See **Pressure stall information**.

**PTR, SRV, TXT**:
DNS records (RFC 6763). A PTR (pointer) record names an instance of a
service. An SRV (service) record gives the instance's host and port. A TXT
(text) record gives its attributes.

**PTX**:
Parallel Thread Execution: NVIDIA's virtual instruction set. NVIDIA's driver
compiles it to a GPU's SASS when a module is loaded.

**QUIC**:
A transport protocol over UDP, with streams and built-in encryption
(RFC 9000). QUIC is a name, not an acronym.

**RDMA**:
Remote direct memory access: one machine's network card reads or writes
another machine's memory, without either machine's CPU.

**RFC**:
Request for Comments: the IETF's numbered documents, the internet's standards
among them.

**RSS**:
Resident set size: the memory of a process held in RAM. A run reports the
host's peak RSS. A render node also reports its RSS as its devices commit
each frame, and the part of it that no figure counts.

**RTSan**:
RealtimeSanitizer: a compiler instrumentation that stops a program when a
function declared `[[clang::nonblocking]]` allocates, locks or makes a
blocking call.

**RTTI**:
Run-time type information: the type data that `dynamic_cast` and `typeid`
read. umbra's code is built without it, except its bridges and its render
delegate.

**SAH**:
Surface area heuristic: the expected cost of tracing a ray through a BVH,
from the surface areas of its nodes. It is the standard measure of a tree's
quality (include/umbra/device/memory/accel_update.h).
See **Surface area heuristic**.

**SARIF**:
Static Analysis Results Interchange Format: the JSON format of the results
that GitHub's code scanning reads.

**SASS**:
NVIDIA's native instruction set of one GPU architecture, to which PTX is
compiled.

**SBOM**:
Software bill of materials: the list of every component of a release and its
license, written in SPDX.

**SBT**:
Shader binding table: OptiX's table of records, each a program's header and
its data. A ray's hit picks from it the program that shades the hit
(src/device/gpu/backend/pipeline.h).
See **Shader binding table**.

**SDR**:
Standard dynamic range: images and displays of a conventional range of
luminance, up to a paper white of about 100 cd/m².

**SHA-1**:
Secure Hash Algorithm 1, with a 160-bit digest: the hash of each layer in a
stage identity (include/umbra/shared/stage_identity/stage_identity.h).

**SHA-256**:
Secure Hash Algorithm 2 with a 256-bit digest: the hash that pins a download.

**SIGGRAPH**:
The ACM's Special Interest Group on Computer Graphics and Interactive
Techniques, and its yearly conference. Its papers appear in TOG.

**SIMD**:
Single instruction, multiple data: one instruction applied to every lane of a
vector register, such as AVX2's or NEON's.

**SLSA**:
Supply-chain Levels for Software Artifacts: the framework of the build
provenance that a release attests. The provenance says what workflow built the
release, from what commit.

**SMPTE ST 2084, ST 2086**:
Standards of the Society of Motion Picture and Television Engineers. ST 2084
defines PQ. ST 2086 defines the metadata of a mastering display: its
primaries, white point and range of luminance.

**SPDX**:
Software Package Data Exchange: the standard identifiers of licenses, and the
format of an SBOM. Every file declares its license in its
`SPDX-License-Identifier` header.

**sRGB**:
Standard RGB (IEC 61966-2-1): the BT.709 primaries with the D65 white point,
and an encoding near a gamma of 2.2. It is the usual color space of 8-bit
textures.

**SSE**:
Streaming SIMD Extensions: the x86 SIMD instruction sets on 128-bit
registers. Their control register is the MXCSR.

**TBB**:
Threading Building Blocks, oneTBB: the library of the thread pool and the
parallel loops that umbra's CPU work runs on
(docs/adr/0001-onetbb-thread-pool.md).

**TILT**:
Not an acronym: a keyword of an IES profile, and the data its line points at.
The TILT line says whether a lamp's output changes with the inclination of its
luminaire. Its value is `NONE`, `INCLUDE` or the name of a file. The tilt
factor comes from the TILT data (include/umbra/render/frontend/ies/ies_tilt.h).
See **Tilt factor**.

**TLAS**:
Top-level acceleration structure: the BVH over a device's instances. Each of
its leaves places a prototype's or a shaped light's BVH in world space, with
its transform. A device rebuilds the TLAS at every commit
(include/umbra/device/memory/accel_update.h). A CPU device's TLAS is Embree's
instance scene. A GPU's is OptiX's IAS.
See **Acceleration structure**.

**TOG**:
ACM Transactions on Graphics: the journal in which SIGGRAPH and SIGGRAPH Asia
technical papers appear.

**TSan**:
ThreadSanitizer: a compiler instrumentation that stops a program at a data
race.

**TTL**:
Time to live: how long, in seconds, a cache may keep a DNS record. A withdrawn
announcement has a TTL of 0.

**TU**:
Translation unit: one source file with the headers it includes, as the
compiler sees it.

**UBSan**:
UndefinedBehaviorSanitizer: a compiler instrumentation that stops a program at
undefined behavior, such as a signed overflow or a misaligned access.

**UCX**:
Unified Communication X: a library of communication over RDMA and other fast
networks.

**UDIM**:
U dimension: a texture split into UDIM tiles of 1 × 1 in UV space. The UDIM
tile at (u, v) is numbered 1001 + u + 10 v. A `<UDIM>` token in the texture's
path names the UDIM tiles' files.

**USD**:
Universal Scene Description: Pixar's scene format and its library, OpenUSD.
umbra renders USD stages through Hydra.

**VFX**:
Visual effects: imagery made or added in computer graphics for film and
television.
