# Devices render from their own memory, fed a change set at each commit

This decision revises three ADRs:

- docs/adr/0012-umbra-is-a-hydra-renderer.md, on where the geometry lives;
- docs/adr/0004-render-devices.md, on what a CPU device shares;
- docs/adr/0008-materials-cross-as-neutral-networks.md, on where shaders
  compile.

Later ADRs revise it:

- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, on what
  devices share after the commit.
- docs/adr/0027-devices-run-one-frame-ahead.md. Under it, each device takes
  the commit of a frame when it moves to that frame.
- docs/adr/0035-only-the-render-node-renders.md. The coordinator of a
  distributed render has no devices.
- docs/adr/0036-frames-render-one-after-another.md, which supersedes
  ADR 0027. Every device commits a frame once the coordinator announces it.
- docs/adr/0086-nothing-on-the-hot-path-waits.md. A CPU device reads the texture
  tiles its texture caches miss off the hot path, and sets aside the paths that
  need them.
- docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md, on what the
  devices take from their counter, and on when a thread writes what the threads
  share. The devices take zones of image tiles, and no longer batches of sample
  passes. A thread of a CPU device writes what the threads share after each
  step of an image tile.
- docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md, which holds
  the zones and the step of an image tile since ADR 0088 is superseded.

Under ADR 0036, a device can run out of memory at its commit. It then says
so (`kResourceExhausted`) and sits out the rest of the run, which is no
error. The render stops only when a commit fails otherwise. The device
cannot sit out one frame alone. Its commit stopped halfway. The host copies
are gone too, since this decision frees them once every device has
committed. So nothing could give the device the prims whole again (#657).

The option this decision rejects is a device dropped from the render when
its commit fails. That option is thus taken for a device that runs out of
memory.

Every device renders as if it were a machine of its own. A device's hot path
reads only its own memory. That memory holds its acceleration structures, its
geometry, its compiled shaders, its textures, its queues and its film. On a CPU
device, that memory is its NUMA node's. On a GPU, it is the GPU's. No device
touches shared data in its hot path. Outside the hot path, devices share data at
two moments:

- at the commit, when they receive what changed;
- when a render product is rendered, when their films are merged into the
  render buffers.

One thing that a device's hot path reads is not the device's own: the program's
constants. They are the tables that the compiler computes and builds into the
program, and that nothing writes. The pixel filter's start table is one, of 1
KiB (`include/umbra/render/backend/pixel/pixel_filter.h`). The CPU devices of
every NUMA node read the program's one copy of a constant, wherever the
operating system placed it. A GPU reads the copy in its module's global memory.
A constant is never written, so no device waits for another to read it. This is
the one exception to a hot path that reads only its device's memory.

While a product renders, the devices also share the counter they take zones of
image tiles from
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). ADR 0021 first
gave them one counter, of sample passes. ADR 0088 made it a counter of image
tiles, and ADR 0094, which supersedes both, holds it.

## Sync, then commit

Hydra runs three phases. It syncs the prims in parallel. It then calls the
render delegate's `CommitResources` on one thread. It then runs the render
pass. umbra splits its work along those phases:

1. In `Sync`, a prim converts what it receives into its host copy, in
   umbra's types, and is recorded as added or updated. `Destroy*` records
   it as removed. No device reads anything during the sync.
2. In `CommitResources`, the delegate hands every device the frame's change
   set: the prims added, updated and removed. Each device copies what the
   change set gives it into its own memory. A CPU device copies it onto its
   node, and a GPU uploads it. Each device then builds or updates its
   render data from it. Each device processes the change set as it
   chooses. A CPU device works in parallel on its arena. A GPU batches its
   uploads. When the commit returns, every upload has completed.
3. The render pass reads only the devices' own memory.

The host copy is a staging buffer. The prim is its only owner, from the sync
until every device has committed the frame. Under
docs/adr/0027-devices-run-one-frame-ahead.md, each device commits as it moves to
the frame. The host copy is freed then, and at the latest before the next frame
syncs. Devices read it only while they commit. They never read the memory of a
removed prim. They drop what they built from it. Only the devices' copies
persist, one in each device's memory. A desktop with one NUMA node and no GPU
holds the geometry once.

The delegate names each prim by an id. The id is a dense integer per kind
(prototypes, lights, materials, cameras, textures), reused once freed. An
instancer has no id. It is flattened into the instances of the prototypes
it places, as the acceleration structures below say. The ids are the same on
every device. The change set uses them, and so do the cross-references of
render data, such as an instance's prototype and material. Each device keeps
its structures in tables indexed by id, and gives nothing back.

An updated prim carries umbra's change flags. The delegate maps them from
Hydra's dirty bits, so dirty bits stay in `src/delegate`. A mesh has six:

- `kPlacement`: its instances, or their transforms, changed;
- `kPoints`: its points changed, and its topology did not;
- `kTopology`: its triangles changed;
- `kPrimvars`: its normals or another primvar changed;
- `kMaterials`: its material, or a material of one of its subsets, changed;
- `kEmission`: its emission changed, or it gained or lost `MeshLightAPI`.

A light, a material or a camera is only changed. A device applies a partial
update to its own copy, which keeps the rest of the prim.

The shutter, the active camera and the render buffers to fill are not in the
change set. The render pass gives them to the devices as frame parameters.
The render settings stay on the host, where the CLI and the render pass
read them to create the render buffers and write the render products.

A commit can fail on any device: memory runs out, OptiX rejects a module,
or a build fails. The render then stops with an error that names the
device and the cause.

## Acceleration structures

Each device builds one acceleration structure per prototype. It also
builds one TLAS (top-level acceleration structure) that holds the
instances. On a CPU device, these are Embree's geometry BVHs and instance
scene. On a GPU, they are the GASes and the IAS. Devices never share them.
Instancing has one level. Nested instancers are flattened into instances of
the prototypes they place, with their transforms composed. The prototypes'
geometry stays shared.

What a device rebuilds follows the change flags:

- `kTopology` rebuilds the prototype's structure.
- `kPoints` refits it. It rebuilds it after a fixed number of consecutive
  refits, since every refit loosens its bounds. That number is a constant
  of umbra's, not an option.
- `kPrimvars` and `kMaterials` rebuild no structure, only the buffers that
  shading reads, and a GPU's shader binding table.
- `kEmission` rebuilds no structure and no material, only the device's
  sampling of its emitters.
- The TLAS is rebuilt at every commit that changes an instance.

A GPU builds a GAS without `OPTIX_BUILD_FLAG_ALLOW_UPDATE`, which slows
tracing. It adds the flag at the first rebuild of a prototype that received
`kPoints`. Static geometry never pays for it.

## Layout

Each attribute of a prim is one array. Points are `float3` elements at a
16-byte stride, and indices three `uint32` per triangle. Each motion sample
has its own array of points. Every buffer is aligned to 16 bytes. Embree
takes these arrays as shared buffers and OptiX as vertex and index buffers,
with no conversion.

## Materials and textures

A material's host copy is its material network. At the commit, the host compiles
each material that changed, once for each kind of device the render uses.
MaterialX's GenOsl runs first, then OSL. For CPU devices the result is a batched
shader group. For GPUs it is PTX. Either comes with the layout of its
parameters. The change set carries the compiled shader. Two GPUs share one PTX.

This section is decided and not built (README, "Status"). The host compiles
no material, and no device reads a texture. The change set carries each
material's network as the render delegate translated it
(docs/adr/0008-materials-cross-as-neutral-networks.md). It carries each
texture's file and color space, with no texel.

Each CPU device reads textures through its own OpenImageIO `TextureSystem`,
whose texture tile cache is in its node's memory. For GPUs, the host reads, at
the commit, each texture that a compiled material references for the first time.
It reads the texture's mip pyramid, in the file's format and color space. The
change set carries those texels, under the texture's id. Each GPU uploads them
into its own memory. A texture that several materials share is read once. The
conversion of texels to ACEScg happens as they are sampled
(docs/adr/0007-spectral-rendering-from-acescg.md), on either kind of device.

Ptex textures (#61), which hold a texture per face of a mesh, follow the same
split. Each CPU device reads them through its own `PtexCache`, in its node's
memory, as it reads other textures through its own `TextureSystem`. The Ptex
library runs on the CPU only. So for GPUs, the host reads each Ptex texture
whole at the commit, into a layout a GPU can sample. That layout holds the
faces' data with the borders their filtering needs. The change set carries it as
it carries other texels. A stage whose textures do not fit in a GPU's memory
fails at the commit, with an error that says so. GPUs stream no texture tiles,
of Ptex or of other textures.

## The GPU module

The change set crosses into the GPU module as a view of plain data. The
view holds spans that point into the host copies, ids and flags. It owns
nothing. CPU
devices receive the same view. `ModuleApi` gains functions to create a
device on a GPU, to destroy it, and to commit a change set to it.
`kModuleAbiVersion` changes whenever a type of the view changes. It is a
hash of the headers that define the module's ABI, computed by the build.
So it changes with any of those headers, and is never raised by hand. The
module holds CUDA and OptiX only. It holds neither OpenUSD, MaterialX, OSL
nor OpenImageIO.

## Considered options

- **One host copy that every device reads**, as ADR 0012 had it. A CPU
  device on another NUMA node would read the geometry remotely while
  shading. A host copy would persist beside each GPU's upload.
- **A persistent host copy beside the devices' copies.** Nothing reads it
  after the commit, and a desktop would hold its geometry twice.
- **One `TextureSystem` shared by every CPU device.** Its texture tile cache
  would live on one node. The others would read it remotely in every texture
  lookup.
- **Prims calling the devices from `Sync`.** Every device would have to be
  thread-safe against Hydra's parallel sync. A GPU would receive many small
  uploads, interleaved with the sync.
- **Ownership shared with reference counts.** The order of Hydra's phases
  already tells when memory may be freed.
- **Handles that each device returns.** Every cross-reference in render data
  would need translating per device. Handles would cross the GPU module's
  ABI in both directions.
- **Hydra's dirty bits, or "the whole prim changed", in the change set.**
  The first would bring OpenUSD to the devices. The second would leave
  every device to diff buffers or to rebuild everything.
- **One array per component** (`x…`, `y…`, `z…`). Neither Embree nor OptiX
  reads it, so every device would convert it.
- **Nested instancing kept as nested structures.** A forest of instanced
  trees would hold fewer instances, but every level slows every trace.
- **Each device compiling materials from their networks.** The GPU module
  would hold MaterialX and OSL. Two GPUs would compile each material
  twice.
- **Owning C++ containers across the GPU module's ABI.** The module could
  keep or free umbra's memory by mistake.
- **A device dropped from the render when its commit fails.** Its ids would
  fall out of step for the rest of a sequence. The render would ignore the
  devices `--devices` named.

## Consequences

- With N CPU devices and some GPUs, host memory holds the geometry N times.
  Each GPU holds it once. On a machine with several sockets, that is
  the price of a hot path with no remote reads.
- With P prototypes, a render on `cpu0` and `gpu0` builds P + 1
  acceleration structures on each. Instances are entries of the TLAS,
  not structures of their own.
- On a GPU, an instance that moves within the shutter needs an
  `OptixMatrixMotionTransform` between the IAS and its GAS. That adds a
  level to the traversable graph (depth 3) for those instances. Embree
  takes the motion of instances directly.
- Each CPU device's texture cache holds the texture tiles it reads. A texture
  tile that several nodes sample is in memory once per node. Its file is read
  once per node.
- GPUs load whole textures, with no streaming of texture tiles.
- Splitting work between devices cannot rely on per-sample synchronization
  across them, such as a shared atomic counter that every sample touches.
  Devices take work in large blocks, outside the hot path. They take zones of
  image tiles from one counter, touched once per zone. A thread of a CPU device
  also writes what the threads share once after each step of an image tile,
  outside the hot path: the passes that it rendered, for the progress, and the
  samples and the time of the step, for its device's rate. A step is 16 passes
  of an image tile, about 4096 samples. ADR 0088 revises this: ADR 0021 had the
  devices take batches of sample passes from one counter, touched once per
  batch. docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md
  supersedes both, and holds the zones and the step.
- Every commit copies what changed once per device, whatever its kind.
