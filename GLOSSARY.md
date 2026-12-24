# Umbra

Umbra is a physically based path tracer. This glossary fixes the language of
its domain, and gives each concept one picture.

## How to read an entry

- The text says what the term means.
- _Picture:_ is the canonical analogy of the concept: a scene from everyday
  life that behaves as the concept does. The code and the documents use this
  picture, and no other.
- _Owner:_ is the file that tells the concept in full, with its picture.
  Other files give it in one sentence, and point at the owner.
- _Avoid:_ lists the words that umbra does not use for the term.

An entry without a picture names a thing, such as a library or a standard.
An acronym whose concept has an entry of its own names that entry.

Related concepts share one world, so that their pictures join:

| World | What it pictures |
|---|---|
| A thread wound around nails in a dark room | Rays, paths, bounces and shadow rays |
| A wall in the spray of a hose | What a surface does to light: the BSDF, the albedo |
| A lawn sprinkler | How a lamp gives out light: power, flux, an IES profile |
| Cups on a rainy field | Random samples: densities, noise, importance sampling |
| Four friends on one walk | The four wavelengths of a path |
| Three listeners at a piano | Spectra, and the colors an eye makes of them |
| Photo studios that average grainy photographs | Devices, sample passes, films and the cluster |
| A laundry with one machine per job | The wavefront path tracer, its stages and its queues |
| One recipe book for every kitchen | Single-source code, and the backends that run it |
| A film set and its workshop | The scene, change sets and commits |
| A bakery chain with an order desk | The render farm |
| A book and its bookmark | A run, its checkpoint and its frames |
| A city map and directions | Coordinate spaces, points and vectors |
| A carver and a block of wood | Subdivision surfaces |
| Boxes packed inside boxes | Acceleration structures |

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
_Picture:_ A photographer with a private studio, who has a full copy of the
set and never walks to a neighbor's to look at something.
_Owner:_ `include/umbra/device/pipeline/device.h`

**Render data**:
Render data is what a device builds and renders from, in its own memory. It
holds the device's acceleration structures and the buffers it shades from
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ The copy of the set in a photographer's own studio, built for
shooting from.
_Owner:_ `include/umbra/contract/prim/render_data.h`
_Avoid:_ scene

**Render delegate**: The render delegate is umbra's Hydra render delegate,
`src/render/frontend/delegate`. It is the renderer of a render node. Its
prims sync the stage into host copies. The render delegate commits the host
copies to every device of the render node. It renders each render product
through a render pass of its own
(docs/adr/0012-umbra-is-a-hydra-renderer.md,
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md,
docs/adr/0035-only-the-render-node-renders.md).
_Picture:_ The set workshop: it turns the author's script into set pieces, and
delivers them to every photographer.
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Session**:
A session is a stage that a render node opened for rendering. The render
delegate renders the stage frame by frame on the render node's devices. A
session lasts from the stage's load to the run's end
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ A film set that stays standing for the whole shoot. Between two
shots, the crew moves only what changed.
_Owner:_ `include/umbra/render/frontend/session/session.h`

**Host copy**:
A host copy is what a prim of the render delegate converts its sync into, in
umbra's types. The prim holds the host copy until every device has committed
the frame it was synced for
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Picture:_ A set piece built in the workshop, kept there until every
photographer has made a copy of it.
_Owner:_ `include/umbra/render/frontend/scene/host_copy.h`
_Avoid:_ render data

**Scene**:
The scene is the host copies taken together: what the stage becomes on the
host, in umbra's types. It is the module `src/render/frontend/scene`. A
coordinator node holds none
(docs/adr/0075-modules-are-grouped-by-component.md).
_Picture:_ The workshop floor with every set piece on it, before the
photographers copy them.
_Owner:_ `include/umbra/render/frontend/scene/host_copy.h`

**Render backend**:
The render backend is the single-source rendering code, the group
`src/render/backend`. clang compiles it for the CPU devices and nvcc for the
GPU devices (docs/adr/0075-modules-are-grouped-by-component.md).
_Picture:_ The one recipe book that every kitchen cooks from, whatever stove
it has.
_Owner:_ `include/umbra/base/core/single_source.h`
_Avoid:_ backend alone

**Device backend**:
A device backend is the code of one kind of device: the module `cpu` or
`gpu` of `src/device`. It traces the rays, and decides how its paths are
laid out, queued and scheduled
(docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Picture:_ The kitchen itself: its stoves, and how its cooks share the work of
the one recipe book.
_Owner:_ `include/umbra/device/pipeline/device.h`
_Avoid:_ backend alone

**Change set**:
A change set lists the prims added, updated and removed since the last
commit. It names each prim by id, with what changed in it
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Picture:_ A delivery note that lists only the set pieces to bring in, to
alter and to take away, not the whole set again.
_Owner:_ `include/umbra/contract/prim/change_set.h`

**Commit**:
A commit hands a frame's change set to a device. The device applies the
change set to its render data once the render node commits the frame. The
render node commits the frame as its coordinator node announces it
(docs/adr/0013-devices-render-from-their-own-memory.md,
docs/adr/0036-frames-render-one-after-another.md).
_Picture:_ The moment a photographer carries out the delivery note, before the
first photograph of the next shot.
_Owner:_ `include/umbra/render/frontend/commit/commit.h`

**Ledger**:
The ledger is the render delegate's record of what the devices hold after the
last commit. It lists every prim, by kind, under its dense id. The next change
set is the difference between the host copies and the ledger
(docs/adr/0013-devices-render-from-their-own-memory.md).
_Picture:_ The workshop's stock list of what stands in the photographers'
studios, read instead of visiting them.
_Owner:_ `include/umbra/render/frontend/commit/ledger.h`

**Committer**:
The committer is the part of the render delegate that builds each frame's
change set. It compares the host copies with the ledger. Then it updates the
ledger to match (docs/adr/0013-devices-render-from-their-own-memory.md).
_Picture:_ The clerk who compares the workshop floor with the stock list,
writes the delivery note, and corrects the list.
_Owner:_ `include/umbra/render/frontend/commit/commit.h`

**Frame parameters**:
Frame parameters are what a device receives for each render product of a
frame, besides render data
(docs/adr/0013-devices-render-from-their-own-memory.md). They give the
frame's number in the run, the shutter and the active camera. They describe
the image: its resolution, data window and pixel aspect ratio, and how the
aperture conforms to it. They say whether the device renders motion blur and
depth of field. They give the samples per pixel and the render buffers to
fill.
_Picture:_ The instructions for one shot, pinned to the studio door: which
camera, how long the exposure, how large the photograph. The set stays as it
is.
_Owner:_ `include/umbra/contract/product/frame_parameters.h`

**Sample pass**:
A sample pass is one sample of every pixel of a render product's data window.
Pass s draws sample s of each pixel's sequence at the frame. Sample passes are
the unit of work of the devices. While a product renders, the devices take
its passes in batches, from a counter they share. They stop once the
product's samples per pixel are taken
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
_Picture:_ One quick, grainy photograph of the whole scene. Stack many of
them, take their average, and the grain fades.
_Owner:_ `include/umbra/contract/pass/pass_counter.h`

**Batch**:
A batch is the consecutive sample passes that a device takes at once. The
device renders them over the whole data window before it takes more. A batch
holds as many passes as the device renders in about 100 ms. Between two
batches, off the hot path, the device may copy its device film or stop
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
_Picture:_ The handful of numbered tickets that a photographer tears off the
roll at once, to shoot without walking back for each photograph.
_Owner:_ `include/umbra/contract/pass/batch_size.h`
_Avoid:_ tile, which is the part of a batch one CPU thread renders

**Tile**:
A tile is a square of pixels of a batch's data window. One thread of a CPU
device renders a tile through every pass of the batch, then takes another.
Tiles exist only inside a device. Devices share passes, never tiles, and a GPU
has no tiles
(docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Picture:_ One square of a large mural. A painter finishes every coat of that
square before moving to the next, with the same paints at hand.
_Owner:_ `src/device/cpu/render.h`
_Avoid:_ bucket; tile for a batch

**Hot path**:
The hot path is the integrator: what a device repeats for every sample. It
runs from generating a pixel's camera ray to returning the sample's color into
the device film. Nothing on the hot path allocates. How a device divides a
batch of sample passes among its threads is not on the hot path. Neither is
what the device does between two batches
(docs/adr/0003-no-allocations-on-the-hot-path.md).
_Picture:_ The moving belt of a factory: whatever a worker needs is within
reach before the belt starts, for one who walks to the storeroom holds up the
line.
_Owner:_ `include/umbra/base/core/single_source.h`

**Wavefront path tracer**:
The wavefront path tracer is umbra's integrator. It splits a path tracer into
wavefront stages joined by path queues. Each wavefront stage processes a whole
path queue at a time. A GPU device runs one wavefront over the whole data
window. A CPU device runs one in each thread, over a tile. The math of a path
is the same code on both
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Picture:_ A laundry that washes every shirt, then dries every shirt, then
irons every shirt, rather than taking one shirt through all three.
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
_Picture:_ One machine of the laundry. It does one job, to every shirt in its
basket.
_Owner:_ `src/device/cpu/paths.h`
_Avoid:_ stage alone, which is the USD stage; kernel, which is a GPU's

**Path queue**:
A path queue holds the paths waiting for a wavefront stage, each with its
state. A path's state is its ray, path throughput, wavelengths and bounce.
Path queues live in the device's own memory, and are allocated outside the hot
path. On a GPU, path queues have a fixed capacity, and the whole device shares
them. On a CPU, each thread has a buffer of its own, which holds a tile's
paths
(docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md,
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
_Picture:_ The basket in front of a machine of the laundry, with the shirts
that wait for it.
_Owner:_ `src/device/gpu/backend/paths.h`
_Avoid:_ queue alone, which is the render farm's

**Direct light**:
Direct light goes from a light to a surface without meeting another surface on
the way. From that surface, it goes on along the path
(include/umbra/render/backend/integrator/direct_light.h).
_Picture:_ A thread that runs straight from a lamp to the wall, with no nail
in between.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Indirect light**:
Indirect light reaches a surface by way of other surfaces. A path follows it
by going on from each surface, in a direction that the surface's BSDF draws
(include/umbra/render/backend/integrator/indirect_light.h).
_Picture:_ A thread that reaches the wall after turning around other nails. It
is why a room is not black under the table.
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Path throughput**:
Path throughput, β, is the weight that a path carries from the camera to its
current vertex. It says how much of the light found at the vertex reaches the
camera. The path throughput β is the product, over the path's vertices, of
f |cos θ| over the hero's density, per wavelength. The light that a path finds
is multiplied by β
(include/umbra/render/backend/integrator/path_throughput.h).
_Picture:_ A stack of tinted glasses. Each surface on the path adds one, and
the stack says how much of a lamp's light still gets through.
_Owner:_ `include/umbra/render/backend/integrator/path_throughput.h`
_Avoid:_ throughput alone, which is also a rate of work or of data

**Hero ratios**:
Hero ratios compare a path's densities at each wavelength with the hero's.
For each wavelength, a path carries the product of its densities over the
hero's product. The path divides its light by the mean of these ratios. That
way the spectral MIS weighs the whole path
(docs/adr/0068-densities-are-typed-by-their-measure.md,
include/umbra/render/backend/density/hero_ratios.h).
_Picture:_ Four friends take one walk, and one of them picks every turn. Each
other friend keeps a running score of how readily they pick the same turns,
compared with the leader.
_Owner:_ `include/umbra/render/backend/density/hero_ratios.h`

**Russian roulette**:
Russian roulette ends a path at random. The chance that a path goes on follows
the light it may still carry. A path that goes on divides its path throughput
by that chance. The estimate keeps its mean, with no fixed number of bounces
(include/umbra/render/backend/integrator/path_throughput.h).
_Picture:_ Of five scouts with little left to find, four go home by lot. The
report of the fifth counts five times, so the average stays right.
_Owner:_ `include/umbra/render/backend/integrator/path_throughput.h`

**Shadow ray**:
A shadow ray goes from a surface to a point on a light. The light reaches the
surface only if the shadow ray meets nothing in between
(include/umbra/render/backend/integrator/direct_light.h).
_Picture:_ A thread pulled tight from the wall to a lamp. If it touches
anything on the way, the wall is in shadow.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Power**:
Power is all the light that a Light sends out, in lumens. It is the Light's
luminance, added up over its area and over the directions. A device chooses
which light to sample in proportion to power
(include/umbra/render/backend/light/emitter.h).
_Picture:_ All the water a lawn sprinkler throws in a second, whichever way it
goes.
_Owner:_ `include/umbra/render/backend/light/emitter.h`

**Film**: A film holds the running mean of a render product's samples, pixel
by pixel. umbra has three films: the device film, the partial film and the
product film. Every film holds, in float32, the mean of the samples of every
render var over the product's data window. It holds each pixel's count of
those samples too. A film layout sets out its planes
(include/umbra/contract/film/film_layout.h). A film holds light as CIE XYZ.
The light becomes ACEScg once the product film is folded
(include/umbra/coordinator/image/film_color.h). Films merge and fold each
pixel weighted by its counts. Each render var folds as its fold kind says
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). Say which
of the three films is meant whenever it matters.
_Picture:_ The average of a stack of grainy photographs, with a note on each
square of how many went into it.
_Owner:_ `include/umbra/contract/film/film_layout.h`

**Device film**:
A device film holds the samples that one device has rendered of a render
product since its last hand-over. It records the ranges of passes it holds.
The device film lives in the device's own memory, and the host holds a copy of
it (`film::HostFilm`, include/umbra/contract/film/host_film.h).
_Picture:_ The average photograph on one photographer's own desk.
_Owner:_ `include/umbra/contract/film/host_film.h`
_Avoid:_ the device's film, local film

**Partial film**:
A partial film is the device films of one render node, merged with each pixel
weighted by its counts. The render node sends one to its coordinator node
every film interval T (`pass::PartialFilms`,
include/umbra/contract/pass/product_passes.h). The render node first says that a
partial film is ready. It sends the partial film once the coordinator node
grants it (`kFilmSend`). The coordinator node grants one partial film of a
product frame at a time, and only once the product film is started.
_Picture:_ The average photograph that a studio mails to the head studio, with
the number of photographs behind it written on the back.
_Owner:_ `include/umbra/contract/pass/product_passes.h`
_Avoid:_ let a film go

**Product film**:
The product film is the fold of every partial film of one product frame. The
coordinator node holds it, denoises it and writes it
(`film::ProductFilm`, include/umbra/contract/film/product_film.h).
_Picture:_ The master print at the head studio, into which every mailed
photograph is averaged.
_Owner:_ `include/umbra/contract/film/product_film.h`
_Avoid:_ the product's film, global film, coordinator film

**Fold kind**:
A fold kind says how a render var's plane of a film folds with another
film's, pixel by pixel. Running means fold each float alone. Ranked entries
combine a pixel's K keys and their means by key, and keep the K highest. Each
var of a product's layout declares its fold kind. No fold splits a pixel
(docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
_Picture:_ Two ways to join two class reports: average the marks, or keep the
top three names of the two lists.
_Owner:_ `include/umbra/contract/film/film_layout.h`

**Pass ranges**:
Pass ranges say which sample passes a film's means average. They are sorted,
disjoint, half-open ranges of pass numbers, written with the means. So a merge
of films copied while the devices render knows exactly the passes it holds.
_Picture:_ The ticket numbers written on the back of a print, such as "0 to 3,
12 to 15". They show what is missing, and what must not count twice.
_Owner:_ `include/umbra/contract/film/pass_ranges.h`
_Avoid:_ pass count, for which passes

**Display**:
The display shows the render products while they render: tev, with
`--display`. It shows the whole data window, and the product film after each
fold (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
_Picture:_ A window in the darkroom door: visitors watch the master print
clear up as photographs arrive.
_Owner:_ `include/umbra/coordinator/image/display.h`

**Shared pass counter**:
The shared pass counter holds the number of the next sample pass that no
device has taken.
_Picture:_ The roll of numbered tickets at a shop counter. Each photographer
tears off the next ones when ready, so a fast one takes more.
_Owner:_ `include/umbra/contract/pass/pass_counter.h`

**Smoothed average**:
A smoothed average moves only part of the way to each new measure, so one odd
measure changes it little.
_Picture:_ A cook who changes the salt by half of what the last guest asked
for, not by all of it.
_Owner:_ `include/umbra/contract/pass/batch_size.h`

**Tail of a product**:
The tail is the end of a render product, when devices without passes wait for
the last batches.
_Picture:_ The end of a dinner party, when the table waits for the slowest
eater.
_Owner:_ `include/umbra/contract/pass/batch_size.h`

**Stepping aside**:
A slow device steps aside when the faster devices can render the last passes
sooner than it can.
_Picture:_ A slow swimmer who gives up the last leg of a relay to a fast one,
since the team then finishes sooner.
_Owner:_ `include/umbra/contract/pass/takers.h`

**Swap and zero**:
A device hands over its device film whole, and starts another at zero passes.
_Picture:_ A waiter hands in a full tip jar and takes an empty one, so no coin
is ever counted twice.
_Owner:_ `include/umbra/contract/film/host_film.h`

**Film carry**:
A film carry gives the memory of a finished frame's film to the next frame of
the same product.
_Picture:_ A blackboard wiped for the next lesson, rather than a new
blackboard bought.
_Owner:_ `include/umbra/contract/film/film_carry.h`

**Film schedule**:
The film schedule says when a partial film falls due. Each device then hands
its film over after its current batch.
_Picture:_ The postman rings the bell, and each photographer finishes the
photograph in hand before coming to the door.
_Owner:_ `include/umbra/contract/product/film_schedule.h`

**Double-buffered fold**:
A partial film folds into a second buffer, which replaces the first only when
the partial film is whole.
_Picture:_ A painter who retouches a copy, and swaps it onto the wall only
once it is finished. If the work stops halfway, the wall is unharmed.
_Owner:_ `include/umbra/contract/film/product_film.h`

**Frame pipeline**:
In the frame pipeline, each device goes on to the next product or frame as
soon as it runs out of passes.
_Picture:_ Checkout clerks who each call the next customer when free, rather
than wait until every till is empty.
_Owner:_ `include/umbra/device/pipeline/frame_render.h`

**Device sitting out**:
A device sits out after it fails: it renders no more in the run, and the
others take its passes.
_Picture:_ An injured player who leaves the field. The team plays on with
fewer.
_Owner:_ `include/umbra/device/pipeline/frame_render.h`

**Structure of arrays**:
A structure of arrays keeps each quantity of all paths in an array of its own.
_Picture:_ A kitchen with one drawer for all forks and one for all knives. Who
needs forks opens one drawer, not every guest's box.
_Owner:_ `src/device/cpu/paths.h`

**Warp divergence**:
A GPU runs its threads in groups of 32, called warps. When the threads of a
warp branch differently, the warp runs every branch in turn.
_Picture:_ A guided tour of 32 people who must stay together. If some want the
tower and some the garden, all of them walk to both.
_Owner:_ `src/device/gpu/backend/paths.h`

**Ray packet**:
A ray packet is eight neighboring camera rays traced together.
_Picture:_ Eight friends who ask for the same street with one question.
_Owner:_ `src/device/cpu/trace.h`

**Shader binding table**:
The shader binding table says which program a GPU runs for what a ray hits.
_Picture:_ A hotel switchboard: the room number picks who answers the call.
_Owner:_ `src/device/gpu/backend/pipeline.h`

**Traversable graph**:
The traversable graph is what a ray walks on a GPU: the instances, their
motion, then their geometry.
_Picture:_ Signs at an airport that lead from the terminal, to the gate, to
the seat.
_Owner:_ `src/device/gpu/backend/pipeline.h`

**Dense prim id**:
A dense prim id is a small number that names a prim on every device, and is
reused once free.
_Picture:_ A coat-check number. It leads straight to the hook, and a returned
number goes to the next guest.
_Owner:_ `include/umbra/render/frontend/commit/ledger.h`

**Sync**:
The sync converts each prim that changed into its host copy, many prims at
once.
_Picture:_ Carpenters who each build one set piece alone, at the same time,
before anyone puts the pieces together.
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Dirty bits**:
Dirty bits mark which parts of a prim changed since its last sync.
_Picture:_ Sticky notes on the furniture that say "repaint" or "move", so
nobody checks what has no note.
_Owner:_ `include/umbra/render/frontend/delegate/hydra.h`

**Change set check**:
The change set check compares each change set with a record of what the
devices hold, at the debug level.
_Picture:_ A storekeeper who checks a delivery note against the shelves before
signing it.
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
_Picture:_ Several photo studios that work on one photograph together, so it
is done sooner.
_Owner:_ `include/umbra/network/discovery/cluster.h`
_Avoid:_ farm, for this

**Render farm**:
A render farm is machines that each render frames of their own, in runs of
their own. Each machine renders with `--frames=A..B`. A render farm is a task
farm (Cole, *Algorithmic Skeletons*). It renders more frames in an hour, but
none of them sooner. Its machines may be clusters.
_Picture:_ Several bakeries that each bake whole cakes of their own. More
cakes come out per hour, but no cake bakes faster.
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
_Picture:_ Two spies who share a code book. Each asks for a different page
every time, and nobody ever says the whole book aloud.
_Owner:_ `include/umbra/network/transport/token.h`
_Avoid:_ password, key, secret, for this

**Build**:
A build is one version of umbra, built from one commit. Every machine of a
cluster runs the same build. A run resumes only in the build that suspended it
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).
_Picture:_ The edition printed on a textbook. Two pupils who work together
need the same edition, or page 40 differs.
_Owner:_ `include/umbra/base/core/build.h`

**Coordinator node**:
The coordinator node orchestrates a render: it is `umbra render`. It reads the
render settings and hands out blocks of sample passes. It folds the partial
films into product films, denoises them and writes them. While the run
renders, the coordinator node has no devices, runs no sync and holds no scene
(docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
_Picture:_ The head studio. It takes no photographs: it hands out ticket
numbers, and averages the prints that come back.
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`

**Render node**:
A render node is a process of umbra that renders on its machine's devices. It
opens the stage itself. It renders the blocks of sample passes that its
coordinator node hands it, and sends back partial films. A render node is
either `umbra join` or the child that `umbra render` forks. `umbra join` lives
on from one coordinator node of its cluster to the next. The forked child
serves its parent's run alone (docs/adr/0035-only-the-render-node-renders.md,
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). A
coordinator node numbers its render nodes from 1, in the order they connect.
That number is the render node's id, which names it on the wire, in the log
and in the reports. "Node" is never written alone.
_Picture:_ A studio in another town, with its photographers. It gets ticket
numbers by mail, and mails prints back.
_Owner:_ `include/umbra/network/service/render_node.h`
_Avoid:_ worker, node, server

**Stage identity**:
The stage identity is what makes two processes render the same scene. It
holds the SHA-1 of each layer of the stage, by the layer's identifier. The
layers of the stage's value clips, and their manifests, count too. The stage
identity also holds the SHA-1 of the OpenColorIO config that the stage's
colors convert through. A coordinator node accepts a render node only when the
render node's stage has the coordinator node's own identity. A checkpoint
records the layers' digests (docs/adr/0035-only-the-render-node-renders.md).
_Picture:_ Two musicians who compare a fingerprint of every page of the score
before they play together.
_Owner:_ `include/umbra/contract/provenance/stage_identity.h`

**Block of passes**:
A block of passes is a range of sample passes of one product frame. The
coordinator node hands it to one render node at once. A block holds as many
passes as the render node renders in its film interval. The coordinator node
measures that rate from the render node's partial films. The render node's
devices take their batches from its blocks. The render node asks for the next
block before they run out (docs/adr/0035-only-the-render-node-renders.md).
_Picture:_ A strip of numbered tickets that the head studio mails to one
studio, so its photographers do not write for each ticket.
_Owner:_ `include/umbra/contract/pass/blocks.h`

**Film interval**:
The film interval, T, is how often a render node sends a partial film of each
product frame it renders. So T is also how long each block keeps the render
node busy. The coordinator node chooses T per render node, from what the
render node's partial films cost the coordinator node. It picks the shortest T
that keeps the partial films of every render node within a tenth of the
coordinator node's time. T stays from 1 s to 60 s. The coordinator node sends
T with each block
(docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
_Picture:_ How often a studio's courier leaves with prints. Too often, and the
head studio only opens parcels. Too rarely, and the news is old.
_Owner:_ `include/umbra/coordinator/run/film_interval.h`
_Avoid:_ partial-film interval

**Film wait**:
The film wait is the time a render node's devices waited for passes, with
none at hand, during a partial film's send. It is summed over the devices.
The frame may lose that time to its partial films.
_Picture:_ Photographers with no tickets left, idle while the parcel is
loaded.
_Owner:_ `src/network/service/film_waits.h`

**Aside wait**:
The aside wait is the time a render node's devices waited after they stepped
aside, during a partial film's send. It is summed over the devices. The faster devices render meanwhile, so the frame goes on
(docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
_Picture:_ The slow swimmer's rest on the bench while the fast ones finish the
relay. The race goes on.
_Owner:_ `src/network/service/film_waits.h`
_Avoid:_ idle wait, tail wait

**Discovery**:
Discovery is how a render node finds its coordinator node by the cluster's
name, with no address given.
_Picture:_ Someone who calls a friend's name across a square, rather than
looks up where the friend stands.
_Owner:_ `include/umbra/network/discovery/cluster.h`

**Claiming a name**:
A coordinator node claims its cluster's name on the network. It asks whether
the name is taken, then announces it.
_Picture:_ A guest who asks "Is this seat taken?" three times. If nobody
answers, the guest sits down and says so aloud.
_Owner:_ `include/umbra/network/discovery/responder.h`

**Backoff**:
With backoff, a render node waits twice as long after each failed connection,
up to 30 s.
_Picture:_ Someone who knocks at a door, waits a minute, knocks again, then
waits two.
_Owner:_ `include/umbra/network/discovery/browser.h`

**Handshake**:
The handshake is the first exchange of a connection: a hello, then a welcome
or a refusal.
_Picture:_ Two people who say their names and languages before they talk
business.
_Owner:_ `include/umbra/network/transport/transport.h`

**Message framing**:
Message framing puts a header with a kind and a length before each message,
since TCP carries one unbroken run of bytes.
_Picture:_ Letters pasted end to end on one long ribbon. A note before each
one says how long it is, so the reader knows where to cut.
_Owner:_ `include/umbra/network/transport/frame.h`

**Wire format**:
The wire format writes each field at a fixed width and in a fixed byte order,
on every kind of machine.
_Picture:_ A printed form with one box per digit. Everyone fills it in the
same way, whatever their handwriting.
_Owner:_ `src/network/protocol/wire.h`

**Protocol**:
The protocol is the order of the messages between a coordinator node and a
render node.
_Picture:_ A chess clock's rule of turns: each player knows whose move it is,
and which moves are legal.
_Owner:_ `include/umbra/network/protocol/protocol.h`

**Film grant**:
A film grant is the coordinator node's permission to send one partial film.
_Picture:_ A loading dock with one bay. A truck says it is there, and drives
in when waved on.
_Owner:_ `include/umbra/network/protocol/protocol.h`

**Outbox**:
An outbox is a queue of messages with one thread that sends them, so no other
thread waits for the network.
_Picture:_ A tray on an office desk. Everyone drops letters into it and goes
back to work, and one clerk walks to the post.
_Owner:_ `src/network/service/outbox.h`

**Heartbeat**:
A heartbeat is a tiny message sent every second. After five missed ones, the
other end counts as lost.
_Picture:_ A climber who tugs the rope every so often. When the tugs stop, the
partner knows that something is wrong.
_Owner:_ `include/umbra/network/protocol/liveness.h`

**Pass ledger**:
The pass ledger records where each pass is: not handed out, held by a render
node, returned or folded.
_Picture:_ A library's loan register. When a reader disappears, the books on
that reader's page go to the next one.
_Owner:_ `include/umbra/contract/pass/pass_ledger.h`

**Progress count**:
The progress counts the passes folded, plus those that render nodes report as
rendered and not sent.
_Picture:_ A baker who counts the loaves on the shelf, and those the ovens
report as done.
_Owner:_ `include/umbra/coordinator/run/product_progress.h`

**Cluster map**:
The cluster map is the table of each render node's and device's share of a
run.
_Picture:_ The team sheet after a match: who played, how much, and who sat on
the bench.
_Owner:_ `include/umbra/coordinator/run/cluster_map.h`

**Bytes in flight**:
The bytes in flight are those sent and not acknowledged. A link stays busy
only when its buffer holds enough of them.
_Picture:_ A long garden hose: water leaves the far end without a pause only
when the whole hose is full.
_Owner:_ `include/umbra/network/transport/tcp_transport.h`

## The render farm

**Engine**:
The engine is penumbra's daemon, `penumbra engine`, one per render farm. Its
database holds the queue, the hosts and the history of every invocation. The
engine serves them over HTTP to the agents and to clients. The engine never
connects to a host
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Picture:_ The order desk of the bakery chain. It writes down orders, and
answers the phone. It never calls a bakery.
_Owner:_ `apps/penumbra/penumbra/engine/__init__.py`
_Avoid:_ server, scheduler, master

**Agent**:
An agent is `penumbra agent`, a container on each host. It introduces the host
to the engine and asks the engine for work. It runs each task it is given as a
container of umbra's release image, through the host's podman. It sends a
heartbeat with the task's output. It stops its task after F seconds without
the engine (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Picture:_ The foreman of one bakery, who phones the order desk for work, and
reports how the oven is doing.
_Owner:_ `apps/penumbra/penumbra/agent/agent.py`
_Avoid:_ worker, daemon, client

**Host**:
A host is a machine of a render farm whose agent runs tasks, one at a time. A
host is enabled, disabled by hand, or quarantined after K faults of its own in
a row (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Picture:_ One bakery with one oven, so it bakes one order at a time. After
several burnt batches in a row it closes for inspection.
_Owner:_ `apps/penumbra/penumbra/engine/farm.py`
_Avoid:_ node, worker, render node, for this

**Job**:
A job is what a user submits to a render farm. It holds a scene, and the
options of `umbra render` that choose its frames and where they go. A job
reaches the engine resolved, split into tasks, and pinned to one image of
umbra by digest. A job is not a run: it is many runs, one per task
(docs/adr/0054-penumbra-is-umbras-render-farm-manager.md).
_Picture:_ A customer's order: two hundred cakes of one recipe.
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ run, render, for this

**Task**:
A task is a chunk of a job's consecutive frames, rendered as one run:
`umbra render --frames=a..b`. Each task has a run directory of its own, named
as umbra names it: `<a>-<b>` or `<a>-<b>x<step>`. A task is queued, running,
completed, failed, stopped or cancelled. What its run directory holds decides
whether the task is queued again
(docs/adr/0056-a-tasks-run-directory-decides-its-state.md).
_Picture:_ One line of the order, small enough for one bakery: cakes 11 to 20.
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ chunk, frame, for this

**Invocation**:
An invocation is one process of a task on one host: a container that the
host's agent starts. A task has several invocations when it is suspended and
resumed, retried, or lost with its host and queued again. An invocation ends
exited, with its exit status, or lost. It ends faulted when its host could not
run it (docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Picture:_ One attempt of one bakery at one line of the order. If the power
fails, another attempt finishes the line.
_Owner:_ `apps/penumbra/penumbra/models.py`
_Avoid:_ attempt, execution

**Farm token**:
The farm token is the secret that the engine, its agents and its clients
share. It comes from `PENUMBRA_TOKEN`, or from a file that only its owner can
read. Every call of the engine's API carries it as a bearer token
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).
_Picture:_ The staff password that the order desk asks for on every call.
_Owner:_ `apps/penumbra/penumbra/token.py`
_Avoid:_ cluster token, for this

**Fencing**:
Fencing makes an agent stop its own task when it loses the engine, before the
engine gives that task to another host.
_Picture:_ A diver who has lost the boat surfaces after ten minutes. The boat
sends another diver only after fifteen, so two never work in one spot.
_Owner:_ `apps/penumbra/penumbra/agent/agent.py`

**Task queue**:
The task queue hands out the oldest job first, and its tasks in frame order.
_Picture:_ A line at a counter. Whoever was interrupted halfway goes back to
the front of their own order.
_Owner:_ `apps/penumbra/penumbra/engine/farm.py`

**Exit status**:
The exit status is the number that umbra ends with. It decides what becomes of
the task.
_Picture:_ The colored flag a race car's crew raises at the end: finished,
back soon, try again, or out.
_Owner:_ `apps/penumbra/penumbra/exit_status.py`

**Dry run**:
A dry run makes every check of a render and prints its plan, without
rendering.
_Picture:_ A theater rehearsal with the lights off: everyone finds their
place, and nothing is performed.
_Owner:_ `apps/umbra/commands/render.h`

## What umbra renders

**Prototype**:
A prototype is geometry that a device holds once, for every instance of it. A
mesh that is not instanced is a prototype with one instance
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ The one tree that a forest is made of, kept once.
_Owner:_ `include/umbra/render/frontend/delegate/instancer.h`

**Instance**:
An instance is a placement of a prototype. It has its transform, and its own
primvars when it has them (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ A flag in the ground that says "that tree, here, turned this way".
A forest is one tree and a million flags.
_Owner:_ `include/umbra/render/frontend/delegate/instancer.h`

**Light**:
A Light is a UsdLux light, as a device holds it. Its shape is a sphere, rect,
disk, cylinder, distant or dome light, in meters, given by its parameters. Its
emission is an ACEScg color and an optional blackbody temperature. It has a
transform too. A Light only emits, lights every instance and has no artistic
control (docs/adr/0010-lights-are-physical.md).
_Picture:_ A lamp from a shop, with a size, a brightness and a color. It has
no switch that real lamps lack.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`
_Avoid:_ light for a mesh light (an emissive mesh)

**Tilt factor**:
The tilt factor scales one instance of a Light's emission when the Light's IES
profile has TILT data (IESNA LM-63). It is the profile's multiplying factor at
that instance's inclination at the frame. The inclination is the angle between
the profile's nadir, in world space, and the stage's down direction. The tilt
factor is 1 when the profile has no TILT data. It applies whether or not the
profile is normalized.
_Picture:_ A candle burns lower when it leans. The factor says how much, for
this lamp at this lean.
_Owner:_ `include/umbra/render/frontend/ies/ies_tilt.h`

**Emissive mesh**:
An emissive mesh is a mesh whose surface emits light. Its emission comes from
UsdLux's MeshLightAPI (a mesh light) or from its material. Its shape is its
triangles. It reflects light as well as it emits light: it is geometry, not a
Light.
_Picture:_ A neon sign or a glowing coal: an object that shines, and that
light falls on too.
_Owner:_ `src/render/frontend/delegate/light.cc`

**Emitter**:
An emitter is anything that emits light: a Light or an emissive mesh.
_Picture:_ Whatever still shows in a room with no other light: the lamp, and
the glowing coal.
_Owner:_ `include/umbra/render/backend/light/emitter.h`

**Limit surface**:
A limit surface is the smooth surface that a mesh stands for when its
`subdivisionScheme` is not `none`. The mesh's points are the cage of the limit
surface. umbra refines the cage into triangles, and renders those triangles
(docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
_Picture:_ The smooth pebble hidden in a rough block of wood. Each cut takes
the corners off, and brings the block closer to it.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`
_Avoid:_ subdivision surface for the cage

**Dicing rate**:
The dicing rate is the longest that an edge of a limit surface's triangles may
look from the active camera, in pixels. It is `umbra:dicingRate` on the render
settings, 1 by default
(docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
_Picture:_ The largest mosaic stone allowed, as it looks from where the viewer
stands.
_Owner:_ `include/umbra/render/frontend/subdivision/dicing.h`

**Source face**:
A source face is the polygon of a mesh that a triangle comes from. It is an
index into the mesh's original faces. Per-face texturing (Ptex) maps a hit
through it.
_Picture:_ The number written on every slice of a cake, that says which cake
it was cut from.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Material network**:
A material network is a material as it crosses from Hydra. Its nodes are
MaterialX nodedef ids or `.oso` shaders, with their parameters and
connections. It holds no shader code
(docs/adr/0008-materials-cross-as-neutral-networks.md).
_Picture:_ A recipe card with its steps joined by arrows. It says what to mix,
and holds no cooked food.
_Owner:_ `include/umbra/render/frontend/delegate/material.h`

**Fallback material**:
The fallback material is an 18% gray diffuse. A prim gets it when its material
does not translate. A prim also gets it when it has no material and no
`displayColor` (docs/adr/0008-materials-cross-as-neutral-networks.md).
_Picture:_ The gray card that photographers hold up, which stands for an
average surface.
_Owner:_ `include/umbra/render/frontend/delegate/own_materials.h`

**Triangle mesh**:
A mesh is a list of points, and of the flat faces that join them. A device
renders each face as triangles.
_Picture:_ A paper lantern: flat pieces glued along their edges make a shape
that looks round.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Facing**:
The facing of a triangle is its front side, from which its points run
counterclockwise.
_Picture:_ A clock painted on a window. Seen from inside, its hands run the
wrong way, so the viewer knows which side they are on.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Primvar**:
A primvar is a named value on a surface, given per mesh, face, point or
corner.
_Picture:_ Labels pinned to a dress: one for the whole dress, one per panel,
or one at each stitch.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Barycentric interpolation**:
Barycentric interpolation mixes the values at a triangle's three corners by
how near the point lies to each.
_Picture:_ A tray held by three waiters. The nearer the glass stands to one of
them, the more of its weight that one carries.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Smooth normals**:
Smooth normals average the normals of the triangles that meet at each point.
_Picture:_ A disco ball polished with light and shade alone: the tiles stay
flat, but the eye sees a ball.
_Owner:_ `include/umbra/render/frontend/delegate/mesh.h`

**Subdivision**:
Subdivision splits the faces of a coarse cage and averages its points, again
and again, toward the limit surface.
_Picture:_ A carver who takes the corners off a block of wood, then the
smaller corners that this leaves, and so on.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Crease**:
A crease is an edge of the cage that resists rounding for as many steps as its
sharpness says.
_Picture:_ Tape along an edge of the wooden block. The carver leaves the edge
sharp until the tape wears off.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Limit stencil**:
A limit stencil holds how much each nearby cage point counts in one point of
the limit surface.
_Picture:_ A tent roof held by poles. Each spot of the cloth sits where the
nearest poles pull it, each by its own share.
_Owner:_ `include/umbra/render/frontend/subdivision/subdivision.h`

**Dicing**:
Dicing cuts a limit surface into triangles by how large they look from the
camera.
_Picture:_ A mosaic with small stones where the viewer stands close, and large
ones high on the ceiling.
_Owner:_ `include/umbra/render/frontend/subdivision/dicing.h`

**Watertight tessellation**:
A watertight tessellation cuts the shared edge of two faces at the same
points, so no crack opens.
_Picture:_ Two tailors who mark a seam once, together, before each sews a
side.
_Owner:_ `src/render/frontend/subdivision/subdivision_tessellation.cc`

**Portal**:
A portal is a rectangle that marks an opening through which a dome light
shines.
_Picture:_ A window frame. It gives no light, but shows where in the wall the
daylight comes in.
_Owner:_ `include/umbra/contract/prim/light.h`

**IES profile**:
An IES profile is a measured table of how bright a lamp is in each direction.
_Picture:_ A map of a lawn sprinkler's pattern: how far the water goes on
every side.
_Owner:_ `src/render/frontend/delegate/ies_profile.h`

**Light shaping cone**:
A light shaping cone limits a light to the directions near its aim.
_Picture:_ The paper cone around a flashlight.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Normalized light**:
A normalized light keeps its total light when its size changes.
_Picture:_ A spoon of butter: on a larger slice of bread it spreads thinner,
and it stays one spoon.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Exposure**:
Exposure scales light in stops. Each stop more doubles it.
_Picture:_ Folding a sheet of paper. Each fold doubles the layers, so a few
folds go a long way.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

## Rendering

**Render settings**:
The render settings are the `UsdRender` prim that a render uses. They give the
render's camera, resolution and render products
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ The order form of a photo shop: which camera, what size, which
prints.
_Owner:_ `include/umbra/render/frontend/delegate/render_settings_prim.h`

**Render product**:
A render product is an image file that a render writes. It holds render vars
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ One envelope of prints that the photo shop hands back.
_Owner:_ `include/umbra/contract/product/render_vars.h`

**Render var**:
A render var is one quantity per pixel that a render product holds, such as
the color (`color`) (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ One transparent sheet of a map: roads on one sheet, heights on
another, all of the same place.
_Owner:_ `include/umbra/contract/product/render_vars.h`
_Avoid:_ AOV

**Denoised color**:
The denoised color is the render var `denoised`: a render product's color,
denoised. Open Image Denoise computes it from the color, albedo and normal. It
denoises the whole image, once the devices have rendered it. The denoised
color keeps the color's alpha (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ The restored copy of a scratched photograph, filed beside the
original.
_Owner:_ `include/umbra/coordinator/image/denoiser.h`

**Variance**:
The variance is the render var `variance`. It says how uncertain each pixel's
color still is. It is the variance of the pixel's mean, which falls toward 0
as the pixel's samples accumulate. `relativeVariance` is the variance over the
square of the mean. It gives the noise as a share of the pixel's brightness.
A pixel of mean 0.5 and variance 0.0025 has a relative variance of 0.01
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Picture:_ How much the average rainfall of the field may still be off. The
more cups on the field, the less.
_Owner:_ `docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md`
_Avoid:_ sample variance (the spread of single samples, which does not fall)

**Cryptomatte**:
Cryptomatte is the render vars `cryptoObject` and `cryptoMaterial`. For each
pixel, they hold the K objects or materials that the pixel's samples meet
first. Each has an ID hashed from its USD path. Each has its coverage too: the
share of the pixel's samples that met it. A manifest names every ID, so a
compositor picks a matte by name
(docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
_Picture:_ A color-by-numbers sheet of the image, with a list that says which
object each number is.
_Owner:_ `docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md`
_Avoid:_ ID matte, object ID pass

**Projection**:
A projection is how a camera maps the directions it sees to points of its
image. A thin lens projects in perspective or orthographically. A panoramic
projection is latlong or fisheye. Its rays leave one point in every direction
it covers
(docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md).
_Picture:_ The ways to draw a round globe on flat paper. Each keeps something
and bends something else.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Omni-directional stereo**:
Omni-directional stereo is a stereo pair of panoramic images from one camera,
one product per eye. Its rays leave a circle around the eye, each across its
own direction. So every direction is seen with the eyes apart
(docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md).
_Picture:_ Someone who turns around on the spot. The two eyes travel a small
circle, and stay apart whichever way they look.
_Owner:_ `docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md`
_Avoid:_ ODS (in prose), stereo camera

**Shutter**:
The shutter is the interval of time that a frame integrates. It runs from the
camera's `shutter:open` to its `shutter:close`, relative to the frame. A frame
has no shutter when the render settings disable motion blur
(docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ A window blind that opens for a moment. The photograph gathers
everything seen while it is up.
_Owner:_ `include/umbra/contract/product/frame_parameters.h`

**Frame offset**:
A frame offset is a time relative to a frame, in frames. The frame itself is
at 0, and the next frame at 1. The shutter's open and close are frame
offsets, and so is the time of a motion sample
(docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ "A quarter step before the beat": a time told from the beat, not
from the start of the song.
_Owner:_ `include/umbra/base/quantity/shutter_time.h`

**Shutter fraction**:
A shutter fraction is a time within the shutter, from 0 at its open to 1 at
its close. A ray carries the shutter fraction at which it is cast. The
devices move the scene to it (docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ How far a swinging door is through its swing: 0 as it starts, 1 as
it ends.
_Owner:_ `include/umbra/base/quantity/shutter_time.h`

**Time code**:
A time code is a position on a stage's timeline, as USD counts it. Each
frame of a run renders the stage at one time code. The stage's time codes
per second say how long a time code lasts. A time code is not a frame's
number in the run (docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ A bar number in a score. It says where in the music, and the tempo
says how long a bar lasts.
_Owner:_ `include/umbra/base/quantity/time_code.h`

**Motion sample**:
A motion sample is the value of a transform or of a mesh's points at one time.
For a prim that moves, the times are equally spaced within the shutter. For
motion vectors when motion blur is disabled, the times are equally spaced
within the frame and the next (docs/adr/0012-umbra-is-a-hydra-renderer.md).
_Picture:_ A drawing in a flip book. What happens between two drawings is
guessed from both.
_Owner:_ `include/umbra/render/frontend/delegate/motion_samples.h`

**Motion vector**:
The motion vector is the render var `motionVector`. It says where on screen
the thing a pixel shows is moving, in pixels per frame toward the next frame.
Its X axis points right, and its Y axis points up. It comes from the first
hit's velocity at the sample's time, the camera's motion included.
_Picture:_ The small arrows on a weather map, that show where each cloud is
heading.
_Owner:_ `docs/adr/0052-render-vars-are-named-as-hydra-names-them.md`

**Run**:
A run is one `umbra render` over its frames, from its first frame to its last.
It spans every process that resumes it. A run is pending, running, suspended,
completed, cancelled or failed
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Picture:_ Reading one book from the first page to the last, however many
evenings it takes.
_Owner:_ `include/umbra/coordinator/checkpoint/checkpoint.h`
_Avoid:_ job, render for the whole run

**Run directory**:
The run directory holds every file that a run writes: its render products,
its checkpoint and its report. It is at `<root>/<scene>/<settings>/<frames>/`.
So the tasks of a render farm that share a root each have their own. What the
run directory holds decides whether a run starts, resumes or is refused
(docs/adr/0030-a-run-writes-into-its-own-directory.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Picture:_ The one box in which a jigsaw puzzle is kept. Its contents show
whether the puzzle is new, half done or someone else's.
_Owner:_ `include/umbra/coordinator/directory/run_directory.h`
_Avoid:_ output directory, render folder

**Frame in progress**:
A frame in progress is a frame of a run that is started and not finished. On
the coordinator node, it is the frame whose passes the coordinator node hands
out and folds. A checkpoint holds that frame. On a render node, it is the
frame that the devices render. The next frame is in progress too, synced on
the host ahead of the devices. So a render node has two frames in progress at
most (docs/adr/0036-frames-render-one-after-another.md).
_Picture:_ The page of the book that is open. A render node also holds the
next page between two fingers.
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`
_Avoid:_ frame in flight

**Checkpoint**:
A checkpoint is the one file from which a suspended or failed run resumes. It
holds the run's frame in progress, its product films and the passes they
hold, with the run's identity. The coordinator node writes it every 15 minutes
while the run renders, and as the run suspends
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Picture:_ A bookmark that also holds the notes taken on the half-read page.
_Owner:_ `include/umbra/coordinator/checkpoint/checkpoint.h`
_Avoid:_ snapshot

**Resume**:
To resume is to continue a suspended or failed run from the checkpoint in its
run directory. `umbra render` resumes whenever it finds a checkpoint there,
once it knows the checkpoint is of the same run. It skips the frames written
before the checkpoint. The frame in progress renders only the passes the
checkpoint lacks (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
_Picture:_ Opening the book at the bookmark, after checking that it is the
same book.
_Owner:_ `include/umbra/coordinator/checkpoint/resume.h`
_Avoid:_ restart (a run that starts over from its first frame)

**Suspend**:
To suspend is to stop a running run so that it can be resumed. The
coordinator node asks every render node to stop. The devices of each render
node finish the batch each renders, and the render node sends its partial
films. Then the coordinator node writes the checkpoint from its product films
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Picture:_ Finishing the sentence, putting the bookmark in, and closing the
book.
_Owner:_ `include/umbra/coordinator/run/coordinator_node.h`
_Avoid:_ pause, for a run that ends its process

**Cancel**:
To cancel is to stop a running run for good. Its devices finish the batch each
renders. The coordinator node writes nothing of the frame in progress, and
deletes the checkpoint (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
_Picture:_ Giving the book back unfinished and throwing the bookmark away. The
librarian asks "Are you sure?" first.
_Owner:_ `include/umbra/coordinator/run/cancel_confirmation.h`
_Avoid:_ abort, kill

**Phase**:
A phase is one part of umbra's work that umbra times and reports
(docs/adr/0023-phases-are-timed-and-reported.md). Loading the stage is a
phase, once per run. The sync and the commit are phases, once per frame. Each
render product has three phases each frame: its render, denoise and write.
The write of each checkpoint is a phase too. In `umbra encode`, measuring a
product's frames and encoding them are phases.
_Picture:_ One lap of a race, with its own time on the stopwatch.
_Owner:_ `include/umbra/base/diagnostic/progress.h`
_Avoid:_ stage or step for a phase

**Hint**:
A hint is advice that umbra gives at the end of a run. umbra gives one when
the run's figures show that the render waited on the system. A hint says what
was measured, and the state of the system that explains it. It gives the
setting that would lift the wait, as a value or as the commands that measure
one (docs/adr/0025-a-run-ends-with-measured-hints.md).
_Picture:_ A doctor who names the fever, what causes it and the cure, and who
stays silent when the signs disagree.
_Owner:_ `include/umbra/contract/metric/hints.h`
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
_Picture:_ A guard who looks into every office each minute and notes who is
waiting. Enough looks tell how long each one waited.
_Owner:_ `include/umbra/base/machine/wait_sampler.h`
_Avoid:_ profiler, tracer

**Movie**:
A movie is one HDR10 AV1 file in MP4, for people to play. `umbra encode`
makes it from a sequence of render products
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
_Picture:_ A flip book, bound and ready to give away.
_Owner:_ `include/umbra/movie/encode.h`
_Avoid:_ video, clip, sequence (the frames it is made from)

**Encode**:
To encode is to turn the frames of a render product of a completed run into a
movie. `umbra encode` finds the frames in the run directory through the
stage's render settings
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md,
docs/adr/0030-a-run-writes-into-its-own-directory.md).
_Picture:_ Binding the drawings of a flip book into one. The binder leafs
through them all once first, to find the brightest.
_Owner:_ `include/umbra/movie/encode.h`
_Avoid:_ export, transcode, render (which makes the frames)

**Reference image**:
A reference image is an image that the repository keeps of a reference scene,
in `tests/references/`. The release build renders it on the CPU device, and
review accepts it. The reference tests render the scene again and compare it
with the image, pixel by pixel, within a tolerance (CONTRIBUTING.md, Testing
policy).
_Picture:_ The approved color sample at a paint shop, against which each new
tin is compared.
_Owner:_ `tests/references/reference_image.h`
_Avoid:_ golden image, baseline (which is a benchmark's); reference alone,
beside the reference color space

**Measure**:
A measure is what a density is per unit of. It is solid angle for a
direction, area for a point on a surface, or wavelength. A density of one
measure becomes one of another only through the geometry between them. For
example, `ToSolidAngle` takes an `AreaDensity` to a `SolidAngleDensity`
(include/umbra/render/backend/density/density.h).
_Picture:_ What the ground is measured in before cups go on it: square meters
of field, slices of sky, or a stretch of a keyboard.
_Owner:_ `include/umbra/render/backend/density/density.h`

**Density**:
A density says how likely a sampling strategy is to draw a sample. It is per
unit of the strategy's measure, in a coordinate space. A sample's
contribution is divided by its density. Two strategies compare densities only
of one measure and one space. `SolidAngleDensity`, `AreaDensity` and
`WavelengthDensity` are the three types of density. A `SpectralDensity` holds
the four densities that a path's wavelengths give one sample
(docs/adr/0068-densities-are-typed-by-their-measure.md).
_Picture:_ How closely the cups stand on a rainy field. Where they stand
close, each cup speaks for less ground, so its rain is divided by the
crowding.
_Owner:_ `include/umbra/render/backend/density/density.h`
_Avoid:_ PDF, for this, outside citations; pdf; probability, which is a
discrete choice's

**Probability**: A probability says how likely a discrete choice is, such as
the choice of a light or of a lobe. It is a number in [0, 1], per unit of
nothing. A probability times the density of what is drawn after the choice
gives the sample's density (include/umbra/render/backend/density/density.h).
Choosing one of 4 lights with probability 0.25, then a direction of density
2 per steradian, gives a density of 0.5 per steradian.
_Picture:_ A wheel of fortune with slices of unequal width. A wide slice comes
up more often.
_Owner:_ `include/umbra/render/backend/density/discrete_choice.h`
_Avoid:_ density, for this

**Delta**:
A delta is what a strategy has instead of a density when it draws a single
sample. A point light, a distant light of angle 0 and a perfectly specular
lobe each have one. Only that strategy can draw the sample, so its MIS weight
is 1. A `SampledDensity` is a density or a `Delta`
(include/umbra/render/backend/density/sampled_density.h).
_Picture:_ A single drainpipe that carries all the rain. The cup goes under
it, and there is no ground to share out.
_Owner:_ `include/umbra/render/backend/density/sampled_density.h`

**Ray**:
A ray is a straight line from a point, in one direction. The renderer follows
it to the first surface it meets.
_Picture:_ A thread pulled tight from a pin until it touches something.
_Owner:_ `include/umbra/base/math/ray.h`

**Path**:
A path is the chain of rays that one sample follows, from the camera, from
surface to surface, toward a light.
_Picture:_ One long thread from the camera that turns around nail after nail,
until it reaches a lamp.
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Bounce**:
A bounce is the point where a path meets a surface and goes on in another
direction.
_Picture:_ The thread caught on a nail, and led off another way.
_Owner:_ `include/umbra/render/backend/integrator/indirect_light.h`

**Rendering equation**:
The rendering equation says that the light leaving a point is what the point
gives off, plus the light it receives and sends on.
_Picture:_ A wall in the spray of many hoses. The water that leaves a tile is
its own leak, plus the splash of every jet that hits it.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Radiance**:
Radiance is the light that one ray carries. It is what a pixel averages.
_Picture:_ The brightness of a wall seen through a drinking straw. Step back,
and the spot of wall in the straw looks as bright as before.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Flux, intensity and irradiance**:
Flux is all the light that a source gives. Intensity is what it sends one way.
Irradiance is what lands on a patch of surface.
_Picture:_ A lawn sprinkler: all its water per second, the water it throws one
way, and the water that lands on one paving stone.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Photometry**:
Photometry measures light as an eye sees it, in lumens, candelas, lux and
nits.
_Picture:_ A concert measured by how loud it sounds. A dog whistle has power,
but counts for nothing.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Cosine factor**:
The cosine factor makes slanted light count less, since it spreads over more
surface.
_Picture:_ A flashlight on a table. Tilt it, and its round spot becomes a
long, dimmer oval.
_Owner:_ `include/umbra/render/backend/integrator/direct_light.h`

**Albedo**:
The albedo is the share of the arriving light that a surface sends back.
_Picture:_ The part of the hose's water that the wall splashes back. The rest
soaks in.
_Owner:_ `include/umbra/render/frontend/delegate/material.h`

**Matte surface**:
A matte surface, or Lambert's surface, sends light back evenly, so it looks
equally bright from every side.
_Picture:_ A piece of chalk: walk around it, and it never gleams.
_Owner:_ `include/umbra/render/backend/material/lambert.h`

**BSDF sampling**:
BSDF sampling draws the next direction of a path more often where the surface
sends more light.
_Picture:_ A ball bounced off the wall that the hose hits. It flies most often
where most of the water goes.
_Owner:_ `include/umbra/render/backend/material/bsdf_sample.h`

**Light sampling**:
Light sampling draws a point on a light, and joins the surface to it by a
shadow ray.
_Picture:_ Someone in a dark hall who points straight at a lamp, rather than
waves an arm about and hopes to find it.
_Owner:_ `include/umbra/render/backend/light/light_sampling.h`

**Infinite emitter**:
An infinite emitter is a distant light or a dome, so far away that every point
of the scene sees it alike.
_Picture:_ The sun and the sky. Walk across the street, and they stay where
they were.
_Owner:_ `include/umbra/render/backend/light/infinite_lights.h`

**Solid angle**:
A solid angle is how much of all directions a thing covers, seen from a point.
Its unit is the steradian.
_Picture:_ How much of the sky a hand hides. The same hand hides less when the
arm is stretched.
_Owner:_ `include/umbra/render/backend/density/density.h`

**Monte Carlo estimation**:
Monte Carlo estimation finds a total too complex to compute from the mean of
random samples.
_Picture:_ Cups set out at random on a field in the rain. Their mean tells how
much rain fell on the whole field.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Noise**:
Noise is what is left of the error of random samples. Four times the samples
halve it.
_Picture:_ Two people with five cups each on the same field get two answers.
With a thousand cups each, they nearly agree.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Firefly**:
A firefly is a pixel far too bright, from one rare sample that counts for too
much.
_Picture:_ A lone cup that speaks for half the field, and that stood under a
cloudburst.
_Owner:_ `include/umbra/render/backend/density/mis_weight.h`

**Importance sampling**:
Importance sampling draws more samples where more light is, and lets each
count for less.
_Picture:_ More cups where the clouds are dark, and fewer where the sky is
blue.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Stratification**:
Stratification draws one sample in each cell of a grid, so samples neither
clump nor leave gaps.
_Picture:_ The field divided into squares, with one cup dropped somewhere in
each square.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**PMJ02 sequence**:
A PMJ02 sequence orders the samples so that every prefix of it is well spread.
_Picture:_ Guests who sit down in a cinema one by one, each as far from the
others as can be. Stop at any moment, and the hall is evenly filled.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Blue noise**:
Blue noise makes the errors of neighboring pixels differ, so the image's noise
looks fine.
_Picture:_ Salt and pepper mixed well rather than left in heaps. There is as
much pepper, and the eye sees an even gray.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Sampling domain**:
A sampling domain is the set of random numbers that one choice of a sample
draws from, apart from the others.
_Picture:_ A pair of dice per question. The dice for the lens never decide the
lamp.
_Owner:_ `include/umbra/render/backend/sampler/sampler.h`

**Multiple importance sampling**:
Multiple importance sampling joins the samples of two strategies, each
weighted by how well its strategy suits it.
_Picture:_ Two people set out cups, each by their own map of the clouds. Where
both set many cups, each one's cups count for their share.
_Owner:_ `include/umbra/render/backend/density/mis_weight.h`

**Inversion**:
Inversion turns an even random number into an uneven choice, by laying the
choices end to end and seeing where the number falls.
_Picture:_ A pin dropped on a ruler cut into pieces of unequal length. The
long pieces are hit more often.
_Owner:_ `include/umbra/render/backend/density/discrete_choice.h`

**Uniform sampling of a shape**:
Uniform sampling makes every square centimeter of a shape as likely as any
other.
_Picture:_ Butter spread evenly to the rim. A round slice has more bread near
its rim, so more of the butter goes there.
_Owner:_ `include/umbra/render/backend/light/shape_sampling.h`

**Pinhole camera**:
A pinhole camera sees every point through one tiny hole, so everything is
sharp.
_Picture:_ A dark room with a pinprick in the blind. The street appears upside
down on the far wall.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Thin lens**:
A thin lens gathers light over an opening, and brings one distance into focus.
_Picture:_ A crowd at the edge of a pond, all pointing at one duck. What
stands before or behind the duck, each of them sees against something else.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Depth of field**:
Depth of field is the range of distances that looks sharp. It narrows as the
lens opens.
_Picture:_ A finger held close to the eyes. Look at the finger and the room
blurs, look at the room and the finger blurs.
_Owner:_ `include/umbra/render/backend/camera/camera_rays.h`

**Motion blur**:
Motion blur is the smear of what moves while the shutter is open.
_Picture:_ Car lights at night in a long photograph: they draw lines, and the
houses stay sharp.
_Owner:_ `include/umbra/render/frontend/delegate/motion.h`

**Pixel filter**:
The pixel filter says where around its center a pixel takes its samples, and
how often.
_Picture:_ A soft brush that paints a little past the line, and most of all in
the middle of its stroke.
_Owner:_ `include/umbra/render/backend/pixel/pixel_filter.h`

**Running mean**:
A running mean is kept up to date as samples arrive, with only the mean and
their count.
_Picture:_ A pupil's average mark. A new test moves it a little, and less so
the more tests came before.
_Owner:_ `include/umbra/contract/film/film_layout.h`

**Alpha**:
Alpha is the share of a pixel that is covered by what the camera sees.
_Picture:_ A stained window pane: how much of it is painted, and how much is
clear glass.
_Owner:_ `include/umbra/contract/product/render_vars.h`

**Light path expression**:
A light path expression picks the light of the paths whose events match a
pattern.
_Picture:_ A postal clerk who sorts only the letters that came by way of
Lisbon.
_Owner:_ `include/umbra/contract/product/render_vars.h`

**Data window**:
The data window is the rectangle of pixels that is rendered, inside the image
or beyond its edges.
_Picture:_ The part of a canvas that is painted, before the frame goes around
it.
_Owner:_ `include/umbra/contract/product/image.h`

**Aspect ratio conform**:
Conforming fits the camera's aperture to an image of another shape.
_Picture:_ A wide movie on a square television: cut the sides off, add black
bands, or squeeze everyone thin.
_Owner:_ `include/umbra/contract/product/image.h`

**Denoising**:
Denoising replaces each pixel by a blend of similar pixels near it.
_Picture:_ A smudge on a photograph, guessed from what surrounds it.
_Owner:_ `include/umbra/coordinator/image/denoiser.h`

**Denoise features**:
The denoise features are clean images of the albedo and the normals, which
show where the real edges are.
_Picture:_ The clean line drawing beside a grainy photograph. It tells the
restorer which marks are edges and which are dirt.
_Owner:_ `include/umbra/coordinator/image/denoiser.h`

**Display view**:
A display view fits the wide range of a scene's light into what a screen can
show.
_Picture:_ A painter who paints the sun with white paint. Nothing on the
canvas shines, yet the sunset looks right.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Render plan**:
A render plan lists the files and frames that a stage will give, before
anything slow starts.
_Picture:_ The table of contents, read before the book.
_Owner:_ `include/umbra/render/frontend/session/session.h`

## Geometry

**Coordinate space**:
A coordinate space is a frame: an origin and three right-handed axes in
meters. A point, a vector or a normal is given by its coordinates in one.
umbra has six: world, object, camera, light, dome and shading
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Picture:_ A way to give directions. "Two doors left of the bakery" and "12
Main Street" name one house, each from its own starting point.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ coordinate system, frame of reference, basis

**World space**:
World space is the stage's frame once its units are meters. Every prim is
placed in it, and every ray of a render travels in it.
_Picture:_ The city map that everyone shares.
_Owner:_ `include/umbra/base/math/spaces.h`

**Object space**:
Object space is a prototype's own frame, in which its points are authored.
Each instance places it in world space.
_Picture:_ The floor plan of one house, drawn without saying where in the city
the house stands.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ local space, model space

**Camera space**:
Camera space is the camera's frame. Its origin is at the center of the lens,
and the camera looks down its −Z axis. Its X axis points to the right of the
image, and its Y axis points up.
_Picture:_ Directions as the photographer gives them: "to my right, above me,
in front of me".
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ view space, eye space

**Light space**:
Light space is a light's own frame, in which the light's shape is centered at
the origin.
_Picture:_ The drawing on a lamp's box, with the lamp in the middle of the
page.
_Owner:_ `include/umbra/base/math/spaces.h`

**Dome space**:
Dome space is the frame of a dome light's texture, with its top pole along
+Y. The directions that look up the texture are given in it. The dome's
orientation carries dome space into the dome's light space. When the stage
asks for it, the orientation aligns the pole with the stage's up axis.
_Picture:_ A globe seen from its center, with the north pole overhead.
_Owner:_ `include/umbra/base/math/spaces.h`

**Shading space**:
Shading space is the frame of a surface at a point, with the surface's normal
along an axis. A BSDF is written in it.
_Picture:_ Directions as an ant on a surface gives them: "up" is away from the
surface, even on a ceiling.
_Owner:_ `include/umbra/base/math/spaces.h`
_Avoid:_ tangent space, for this

**Point**:
A point is a position in a coordinate space. Two points do not add. Their
difference is a vector.
_Picture:_ A place on a map. Adding two places means nothing.
_Owner:_ `include/umbra/base/math/values.h`

**Vector**:
A vector is a displacement in a coordinate space, of any length. The
difference of two points is a vector, and so is a ray's direction before it
is normalized. A transform carries a vector without the translation.
_Picture:_ A walk: "three blocks east and one north". It is the same walk
wherever it starts.
_Owner:_ `include/umbra/base/math/values.h`

**Direction**:
A direction is a vector of unit length. Normalizing a vector makes one, and
gives the vector's length too. A construction that checks the length makes
one as well. A cosine is taken only between directions and normals. A
transform carries a direction as a vector. The image is a vector, since the
transform may scale it.
_Picture:_ The needle of a compass. It says which way, and nothing of how far.
_Owner:_ `include/umbra/base/math/direction.h`

**Ray parameter**:
The ray parameter t says how far along a ray a point lies, in o + t·d. It
counts lengths of the ray's direction d. It is a distance in meters only when
d is a direction, of unit length. With d of length 2, t = 3 lies 6 m from o.
_Picture:_ A count of steps along a road. It gives meters only when a step is
one meter long.
_Owner:_ `include/umbra/base/math/ray.h`
_Avoid:_ distance, for a ray whose direction may have any length

**Normal**:
A normal is the unit vector perpendicular to a surface at a point. A
transform carries a normal by the inverse transpose of its linear part, not as
it carries a vector. That keeps the normal perpendicular to the surface.
_Picture:_ A flagpole planted straight out of a hillside, not straight up.
_Owner:_ `include/umbra/base/math/values.h`

**Transform**:
A transform is an affine map from one coordinate space to another, for row
vectors. It carries the points, vectors and normals of the one space into the
other. Two transforms compose left to right
(docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
_Picture:_ The rule that moves a house's floor plan onto the city map: turn
it, scale it, slide it into place.
_Owner:_ `include/umbra/base/math/transform.h`
_Avoid:_ matrix, for this

**Quantity**:
A quantity is a number with its unit. An angle in radians, a length in
meters, a luminance in nits, a duration and a size in bytes are quantities.
Quantities of one unit add and compare. They change unit only through a named
conversion (docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ A jar with a label. Nobody pours salt into the sugar by mistake
when both jars say what they hold.
_Owner:_ `include/umbra/base/quantity/quantity.h`

**Index**:
An index is a position in an ordered sequence of one kind: a frame, a pass or
a render product. Indices step and order. The difference of two indices is a
count (docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ A house number. House 7 plus house 5 is no house, but they are two
houses apart.
_Owner:_ `include/umbra/base/quantity/index.h`

**Count**:
A count is how many of one kind there are, such as samples per pixel or
passes. Counts of different kinds do not mix
(docs/adr/0069-quantities-carry-their-unit.md).
_Picture:_ The number of houses on the street, not the number on one of them.
_Owner:_ `include/umbra/base/quantity/index.h`

**Screen space**:
Screen space is the flat window that the camera looks through, with y up.
_Picture:_ A pane of glass held before the eye, on which the view is traced.
_Owner:_ `include/umbra/base/math/spaces.h`

**Raster space**:
Raster space is the image's grid of pixels, counted from the top left.
_Picture:_ Graph paper laid over the pane of glass.
_Owner:_ `include/umbra/base/math/spaces.h`

**Unit square**:
The unit square is where a pair of even random numbers lies, before it is
mapped onto a lens or a light.
_Picture:_ A sheet of dough with raisins spread evenly, before it is pressed
into a mold.
_Owner:_ `include/umbra/base/math/spaces.h`

**Interpolation**:
Interpolation finds a value part of the way between two known ones.
_Picture:_ Water at 20° and at 40°, mixed half and half, gives 30°.
_Owner:_ `include/umbra/base/math/values.h`

**Dot product**:
The dot product of two directions says how closely they agree: 1 when alike, 0
at a right angle.
_Picture:_ The shadow of a stick on the ground at noon. Lying flat it is as
long as the stick, and upright it has no length.
_Owner:_ `include/umbra/base/math/direction.h`

**Self-intersection**:
Self-intersection is a ray that hits the surface it leaves, since rounding put
its start a little below it.
_Picture:_ A swimmer who pushes off from a hair behind the pool's wall, and
bumps into that wall at once.
_Owner:_ `include/umbra/base/math/reach.h`

**Reach**:
A point's reach is the size of the numbers that placed it. It says how far
rounding may have moved the point.
_Picture:_ A place paced out from far away. The longer the walk, the larger
the miss.
_Owner:_ `include/umbra/base/math/reach.h`

**Scale of a transform**:
The scale of a transform is how much it grows a small patch of surface or of
directions.
_Picture:_ A drawing on a balloon. Blow it up, and the ink spreads thinner
over more rubber.
_Owner:_ `include/umbra/base/math/transform.h`

**Perspective divide**:
The perspective divide shrinks each thing by its distance.
_Picture:_ Railway tracks that seem to meet at the horizon.
_Owner:_ `include/umbra/base/math/projection.h`

**Rotation**:
A rotation is a turn about an axis, held as four numbers.
_Picture:_ A key in a lock: which way it points, and how far it turns.
_Owner:_ `include/umbra/base/math/rotation.h`

**Slerp**:
Slerp blends two rotations at an even speed along the shorter way round.
_Picture:_ The second hand of a clock, swept smoothly along the rim. A
straight line between two marks cuts through the dial.
_Owner:_ `include/umbra/base/math/rotation.h`

**Polar decomposition**:
The polar decomposition splits a transform into a stretch, a turn and a slide.
_Picture:_ A dance step taken apart: first bend, then turn, then move across
the floor. Each part is slowed down on its own.
_Owner:_ `include/umbra/base/math/decomposition.h`

**Box**:
A box is the space between two corners, with its sides along the axes.
_Picture:_ A parcel in a corner of the room, its sides against the walls. A
tilted lamp needs a larger parcel.
_Owner:_ `include/umbra/base/math/box.h`

**Acceleration structure**:
An acceleration structure is a tree of boxes around the geometry, or BVH. A
ray that misses a box skips all it holds.
_Picture:_ Moving boxes with smaller boxes inside. Who looks for a spoon opens
the one marked "kitchen", and none marked "books".
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Surface area heuristic**:
The surface area heuristic says how costly a tree of boxes is to search, from
the boxes' surface areas.
_Picture:_ A large balloon is hit by more darts than a small one. So the good
way to pack is in small, tight balloons.
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Refit and rebuild**:
A refit resizes the boxes of a tree whose geometry moved. A rebuild sorts the
geometry into boxes afresh.
_Picture:_ After a small spill, the moving boxes are stretched to hold what
slid. After a big one, everything is packed again.
_Owner:_ `include/umbra/device/memory/accel_update.h`

**Watertight tracing**:
Watertight tracing never lets a ray slip between two triangles that share an
edge.
_Picture:_ Floorboards laid tongue in groove, so no coin falls through.
_Owner:_ `src/device/cpu/bvh.cc`

## Color

**Reference color space**:
The reference color space is ACEScg. It is the color space of every color
value in render data, and of every texel once the renderer reads it
(docs/adr/0007-spectral-rendering-from-acescg.md).
_Picture:_ The one currency that a bank keeps its books in. Every other
currency is changed at the door.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Spectral uplift**:
Spectral uplift converts an ACEScg color into a spectrum that the renderer
samples per wavelength. It scales the spectrum by its spectral kind:
reflectance, unbounded or illuminant
(docs/adr/0007-spectral-rendering-from-acescg.md,
include/umbra/render/backend/spectrum/uplift.h).
_Picture:_ A musician hears how low, middle and high a chord sounds, and
writes down one gentle set of notes that sounds the same.
_Owner:_ `include/umbra/render/backend/spectrum/uplift.h`

**Hero wavelength**:
The hero wavelength is the wavelength that a path draws. It leads the three
others that the path carries. Each of them lies a quarter of the visible range
after the one before
(docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md,
include/umbra/render/backend/spectrum/wavelengths.h).
_Picture:_ Four friends who take one walk, each listening for their own note.
One of them, drawn by lot, picks every turn.
_Owner:_ `include/umbra/render/backend/spectrum/wavelengths.h`

**Observer**:
The observer is the CIE 1931 2° standard observer: an eye's response to each
wavelength. umbra reduces the light of a path to CIE XYZ through it
(include/umbra/render/backend/spectrum/observer.h).
_Picture:_ Three listeners at a piano. Each hears some keys well and others
hardly at all, and each reports one loudness.
_Owner:_ `include/umbra/render/backend/spectrum/observer.h`

**White**:
White is the spectrum whose color is ACEScg's (1, 1, 1), that of daylight near
6000 K. An authored reflectance color is the color the reflectance has under
white. An illuminant's uplift is scaled by white
(include/umbra/render/backend/spectrum/observer.h).
_Picture:_ Daylight at a window, where a shopper takes a shirt to see its true
color.
_Owner:_ `include/umbra/render/backend/spectrum/observer.h`

**Spectrum**:
A spectrum is how much light there is at each wavelength.
_Picture:_ How hard each key of a piano is struck, from the low red end to the
high blue end.
_Owner:_ `include/umbra/render/backend/spectrum/sampled_spectrum.h`

**Spectral density**:
A spectral density holds how likely each of a path's four wavelengths was to
draw a sample.
_Picture:_ At each turn of the walk, all four friends say how likely they were
to pick it. The walk's weight is the mean of the four answers.
_Owner:_ `include/umbra/render/backend/density/spectral_density.h`

**CIE XYZ**:
CIE XYZ describes a color by three numbers, one per response of the eye.
_Picture:_ The reports of the three listeners at the piano. Two different
chords with the same three reports are one color to the eye.
_Owner:_ `include/umbra/base/colorimetry/colorimetry.h`

**Chromaticity**:
Chromaticity is a color without its brightness.
_Picture:_ The recipe of a drink, one part syrup to four parts water, whatever
the size of the glass.
_Owner:_ `include/umbra/base/colorimetry/colorimetry.h`

**Color space**:
A color space says what red, green, blue and white a triple of numbers means.
_Picture:_ A price with no currency. "Three" says nothing until someone adds
euros or yen.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Linear and encoded values**:
Linear values grow as the light does. Encoded values are bent to suit the eye
and the screen.
_Picture:_ A row of lit candles, and how bright the room seems. The tenth
candle is as much light as the second, but it seems to add less.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Chromatic adaptation**:
Chromatic adaptation converts colors from one white to another, so that white
stays white.
_Picture:_ Someone who puts on yellow sunglasses. After a minute, paper looks
white again.
_Owner:_ `include/umbra/base/bridge/ocio/ocio.h`

**Blackbody**:
A blackbody glows only from its heat, and its temperature alone sets its
color.
_Picture:_ An iron bar in a forge: red, then orange, then nearly white.
_Owner:_ `include/umbra/render/frontend/delegate/light.h`

**Tone mapping**:
Tone mapping squeezes light with no upper limit into the range of a screen.
_Picture:_ A crowd photographed under a low ceiling. The tall ones duck, and
the short ones stand as they are.
_Owner:_ `include/umbra/movie/encode.h`

**Perceptual quantizer**:
The perceptual quantizer, PQ, spaces the steps of brightness as the eye tells
them apart.
_Picture:_ A ruler with fine marks where the eye is sharp, and wide marks
where it is not.
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

**HDR10 metadata**:
HDR10 metadata tells a player how bright a movie was mastered, and how bright
it gets.
_Picture:_ A note to the pianist on the first page: "the loudest passage is on
page 40".
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

**Chroma subsampling**:
Chroma subsampling keeps a brightness for every pixel, and a color for each
block of four.
_Picture:_ A drawing in fine ink, colored in with a thick crayon. The eye
follows the ink.
_Owner:_ `include/umbra/movie/hdr10.h`

**Video coding**:
Video coding predicts each picture from others, and stores only what the
prediction missed.
_Picture:_ A letter that says "as yesterday, but the cat moved to the chair".
_Owner:_ `include/umbra/base/bridge/ffmpeg/movie.h`

## The machine

**NUMA node**:
A NUMA node is a group of CPU cores with memory of its own. The memory of
another node is slower to reach.
_Picture:_ An office floor with its own filing room. The files of another
floor are one elevator ride away.
_Owner:_ `include/umbra/base/machine/cpu_topology.h`

**First touch**:
Linux places a page of memory on the node of the first thread that touches it,
not of the one that asked for it.
_Picture:_ A reserved seat in a cinema that is put in place only when someone
sits, in the row where that person stands.
_Owner:_ `include/umbra/base/machine/memory_policy.h`

**Shared caches**:
A cache is a small, fast memory close to a core. Some cores and threads share
one.
_Picture:_ The desk beside a worker, as against the storeroom down the hall.
Two workers at one desk have half of it each.
_Owner:_ `include/umbra/base/machine/cpu_topology.h`

**Page cache**:
The page cache keeps file pages that were read in free memory, in case they
are read again.
_Picture:_ A cook who leaves the spices on the counter while there is room.
_Owner:_ `include/umbra/base/machine/io_wait.h`

**Control group**:
A control group, or cgroup, is a set of processes whose memory and CPU time
Linux limits together.
_Picture:_ A family on one phone plan, whose members share the minutes.
_Owner:_ `src/base/machine/cgroup.h`

**CPU throttling**:
CPU throttling stops a cgroup that has spent its CPU time, until its next
period starts.
_Picture:_ A child with ten minutes of games per hour. Once they are spent,
the game stops until the clock strikes.
_Owner:_ `include/umbra/base/machine/system_figures.h`

**Memory reclaim**:
Memory reclaim takes pages back from a cgroup at its memory limit.
_Picture:_ A full bookshelf: each new book pushes an old one to the cellar,
and fetching that one again takes a walk.
_Owner:_ `include/umbra/base/machine/system_figures.h`

**Thermal throttling**:
Thermal throttling slows a processor that gets too hot.
_Picture:_ A runner who drops to a walk on a hot day.
_Owner:_ `include/umbra/base/machine/node_figures.h`

**Pressure stall information**:
Pressure stall information, PSI, is the share of time that some task stood
still, for want of CPU, memory or IO.
_Picture:_ A supermarket that notes for how many minutes somebody stood in
line, rather than how many customers came.
_Owner:_ `include/umbra/base/machine/io_wait.h`

**FUSE wait**:
A FUSE wait is a thread asleep until a server outside the kernel answers its
read.
_Picture:_ A call put on hold by a small shop. The phone company's own record
of queues shows nothing.
_Owner:_ `include/umbra/base/machine/thread_wait.h`

**Counter growth**:
A counter only rises, so two readings of it tell what happened between them.
_Picture:_ The kilometer count of a car, read before and after a trip.
_Owner:_ `include/umbra/base/machine/machine_sample.h`

**Kind of file system**:
The kind of file system says whether a file is on a local disk or across a
network.
_Picture:_ A book on the shelf at home, or one that the library must send.
Both have a title, and only one keeps the reader waiting.
_Owner:_ `include/umbra/base/machine/file_system.h`

**Floating-point number**:
A floating-point number keeps a fixed count of digits, so large numbers have
large gaps between them.
_Picture:_ A ruler whose marks grow farther apart the farther they are from
zero.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Subnormal number**:
A subnormal number is so close to zero that it has fewer digits. Many
processors handle it slowly.
_Picture:_ A cashier who must stop the line to count out dust-sized coins.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Flush to zero**:
Flush to zero is a mode of a thread that turns subnormal numbers into zero.
_Picture:_ A shop that rounds dust-sized coins away. No customer misses them,
and the line moves.
_Owner:_ `include/umbra/base/thread/floating_point.h`

**Thread setup**:
Each thread sets its floating-point mode, its signal stack and its name before
it works.
_Picture:_ A worker who puts on the badge and the helmet at the gate, since
nobody is born with them.
_Owner:_ `include/umbra/base/thread/thread_setup.h`

**Signal stack**:
A signal stack is spare memory for the crash handler, for a thread that has
used up its own.
_Picture:_ A fire exit that is kept clear, for when the main stairs are
blocked.
_Owner:_ `include/umbra/base/thread/signal_stack.h`

**Signal-safe code**:
Signal-safe code runs inside a signal handler. It neither allocates nor locks,
since the thread may hold that lock.
_Picture:_ A first-aid kit packed beforehand. After the crash is no time to go
shopping, or to ask the injured for the keys.
_Owner:_ `apps/umbra/stack_trace.h`

**Thread stacks**:
The thread stacks are the report, on demand, of the calls that each thread is
in.
_Picture:_ A whistle at which every worker shouts what they are doing, then
goes on.
_Owner:_ `apps/umbra/thread_stacks.h`

**Multicast DNS**:
Multicast DNS, mDNS, asks every machine of the local network for a name, with
no server.
_Picture:_ A teacher who asks the whole class "Who is Ana?". Ana answers, and
everyone learns who she is.
_Owner:_ `include/umbra/base/bridge/mdns/records.h`

**Service records**:
Service records, or DNS-SD, say which services a network has, and at which
address and port.
_Picture:_ A notice board: who offers guitar lessons, at which door, on which
days.
_Owner:_ `include/umbra/base/bridge/mdns/records.h`

**Message authentication code**:
A message authentication code, such as HMAC, is a tag that only a holder of
the secret key can make.
_Picture:_ A wax seal. Everybody sees it, and only the owner of the ring can
press it.
_Owner:_ `include/umbra/base/bridge/sodium/sodium.h`

**Constant-time comparison**:
A constant-time comparison checks every byte, even after one differs, so its
duration tells nothing.
_Picture:_ An examiner who reads a whole answer sheet before saying "failed".
One who stops at the first mistake shows where it is.
_Owner:_ `include/umbra/base/bridge/sodium/sodium.h`

**Crash-safe write**:
A crash-safe write puts a file beside the old one, then renames it over the
old one.
_Picture:_ A new street sign that is painted in the workshop, and swapped for
the old one in one move. The street always has a whole sign.
_Owner:_ `include/umbra/base/bridge/oiio/oiio.h`

## How the code is built

**Single-source code**:
Single-source code is written once, and compiled for CPUs and GPUs alike.
_Picture:_ One recipe, cooked on a gas stove in one kitchen and on an electric
one in the next.
_Owner:_ `include/umbra/base/core/single_source.h`

**Nonblocking function**:
A nonblocking function never allocates memory and never waits for a lock.
_Picture:_ A relay runner who never stops to tie a shoe, since the whole team
stands still meanwhile.
_Owner:_ `include/umbra/base/core/single_source.h`

**Invariant**:
An invariant is a condition that always holds. An assertion checks it, and
stops the program when it is broken.
_Picture:_ A fuse in a house. When something is wrong it cuts the power,
before the wires burn.
_Owner:_ `include/umbra/base/core/safety.h`

**Contract**:
A contract is what a function asks of its caller, and what it promises in
return.
_Picture:_ A cloakroom: hand in the ticket, and the right coat comes back.
Without the ticket, nothing is promised.
_Owner:_ `include/umbra/base/core/safety.h`

**Error as a value**:
A function that may fail returns either its result or an error, which the
caller must look at.
_Picture:_ A parcel with either the goods or a note that says why not. Nobody
gets the goods without opening it.
_Owner:_ `include/umbra/base/core/error.h`

**Handle owner**:
A handle owner holds a resource of a library, and releases it when it goes.
_Picture:_ A hotel room key on a guest's ring. When the guest leaves, the room
is free, whatever the reason.
_Owner:_ `include/umbra/base/core/handle_owner.h`

**Bridge**:
A bridge makes one dependency easy to use from umbra: its errors, its handles
and its log.
_Picture:_ A travel plug adapter. The current is the same, and the plug fits.
_Owner:_ `src/base/bridge/README.md`

**Scene index chain**:
A scene index chain is a row of filters that the stage's prims pass on their
way to the renderer.
_Picture:_ Water that runs through one filter after another before it reaches
the tap.
_Owner:_ `src/render/frontend/delegate/scene_index.h`

**Composed stage**:
A stage is one tree of prims, composed from layers of files.
_Picture:_ Sheets of tracing paper laid over each other. Seen from above they
are one drawing, and the upper sheets win.
_Owner:_ `include/umbra/base/bridge/usd/stage.h`

**Value clips**:
Value clips are files that each hold a span of an animation.
_Picture:_ The volumes of an encyclopedia, of which only the one needed is on
the desk.
_Owner:_ `include/umbra/base/bridge/usd/stage.h`

**Log filter and sink**:
The log filter drops the messages that nobody asked for. The sink shows the
others.
_Picture:_ A secretary who opens the mail, throws the leaflets away, and puts
the letters on the desk.
_Owner:_ `include/umbra/base/diagnostic/log.h`

**Fraction**:
A fraction is a share of a whole, from 0 to 1.
_Picture:_ How full a glass is, whatever its size.
_Owner:_ `include/umbra/base/quantity/fraction.h`

**Largest remainders**:
The method of largest remainders rounds shares so that they still add up to
the whole.
_Picture:_ Seven sweets for three children. Each gets the whole sweets of
their share, and the last ones go to whoever is owed the most.
_Owner:_ `include/umbra/base/quantity/apportion.h`

**Rational**:
A rational is an exact ratio of two whole numbers, such as a frame rate of
24000/1001.
_Picture:_ A third of a cake. Written as 0.33, three of them leave a crumb
over.
_Owner:_ `include/umbra/base/quantity/rational.h`

**Module graph**:
The module graph says which modules may use which. It has no cycles.
_Picture:_ A building in which each floor rests only on the floors below it.
_Owner:_ `forge/modules.py`

**Affected checks**:
The affected checks are those that a change needs, by the files it touches.
_Picture:_ A plumber who fixes one tap and tests that bathroom. When unsure
which pipe it was, the plumber tests the whole house.
_Owner:_ `forge/changes.py`

**Content digest**:
A content digest is a short code computed from bytes. It changes when any of
them does.
_Picture:_ A fingerprint: small, and enough to tell whether it is the same
person.
_Owner:_ `forge/layer_image.py`

**Fuzzing corpus**:
A fuzzing corpus is the kept inputs that led a program down new ways.
_Picture:_ A locksmith's ring of odd keys, each of which once turned
something.
_Owner:_ `forge/fuzz_code_change.py`

**Median and spread**:
The median is the middle value of many timings. The spread is the width of
their middle half.
_Picture:_ A bus ride timed every day. One day of snow does not change what an
ordinary ride takes.
_Owner:_ `benchmarks/micro.h`

**Noise band**:
The noise band is the range within which two timings do not differ for
certain.
_Picture:_ Two runners who finish so close together that the photograph cannot
tell them apart.
_Owner:_ `benchmarks/micro.h`

**Mark with hysteresis**:
A mark with hysteresis appears at a high threshold, and goes only below a
lower one.
_Picture:_ A thermostat that starts the heating at 18° and stops it at 21°. At
one single threshold it would click on and off all day.
_Owner:_ `apps/umbra/figure_marks.h`

**Stats comparison**:
The stats comparison sets each frame of a run beside the same frame of
another.
_Picture:_ Two school reports laid side by side, subject by subject.
_Owner:_ `apps/umbra/stats_compare.h`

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
_Picture:_ How a wall splashes the jet of a hose. A rough wall splashes it all
round, and a smooth one sends it on in one jet.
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
(include/umbra/contract/product/render_vars.h).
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
_Picture:_ A spot on a photograph told as "halfway across, a quarter down". It
holds for a stamp and for a poster.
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
Intel Open Image Denoise: the library that denoises a render product's color
into its denoised color.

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
stage identity (include/umbra/contract/provenance/stage_identity.h).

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
U dimension: a texture split into tiles of 1 × 1 in UV space. The tile at
(u, v) is numbered 1001 + u + 10 v. A `<UDIM>` token in the texture's path
names the tiles' files.

**USD**:
Universal Scene Description: Pixar's scene format and its library, OpenUSD.
umbra renders USD stages through Hydra.

**VFX**:
Visual effects: imagery made or added in computer graphics for film and
television.
