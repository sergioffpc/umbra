# Devices render from their own memory, fed a change set at each commit

This decision revises docs/adr/0012-umbra-is-a-hydra-renderer.md on where
the geometry lives, docs/adr/0004-render-devices.md on what a CPU device
shares, and docs/adr/0008-materials-cross-as-neutral-networks.md on where
shaders compile. It is revised by
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md on what
devices share after the commit, and by
docs/adr/0027-devices-run-one-frame-ahead.md, under which each device takes
the commit of a frame when it moves to that frame, and by
docs/adr/0035-only-the-render-node-renders.md: the coordinator of a
distributed render has no devices. Last, it is revised by
docs/adr/0036-frames-render-one-after-another.md, which supersedes
ADR 0027: every device commits a frame once the coordinator announces it,
and a device that runs out
of memory at its commit says so (`kResourceExhausted`) and sits out the
rest of the run, which is no error; the render stops only when a commit
fails otherwise. It cannot sit out one frame alone: its commit stopped
halfway, and the host copies this decision frees once every device has
committed are gone, so nothing could give it the prims whole again (#657).
The option this decision rejects, a device dropped from the render when
its commit fails, is thus taken for a device that runs out of memory.

Every device renders as if it were a machine of its own. A device's hot
path reads only its own memory: its acceleration structures, its geometry,
its compiled shaders, its textures, its queues and its film. On a CPU
device, that memory is its NUMA node's. On a GPU, it is the GPU's. No
device touches shared data in its hot path. Outside it, devices share data
at the commit, when they receive what changed, and when a render product is
rendered, when their films are merged into the render buffers. While a
product renders, they also share the counter they take sample passes
from (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

## Sync, then commit

Hydra syncs the prims in parallel, then calls the render delegate's
`CommitResources` on one thread, then runs the render pass. umbra splits its
work along those phases:

1. In `Sync`, a prim converts what it receives into its host copy, in
   umbra's types, and is recorded as added or updated. `Destroy*` records
   it as removed. No device reads anything during the sync.
2. In `CommitResources`, the delegate hands every device the frame's change
   set: the prims added, updated and removed. Each device copies what the
   change set gives it into its own memory, a CPU device on its node and a
   GPU by upload, and builds or updates its render data from it. Each
   device processes the change set as it chooses: a CPU device in parallel
   on its arena, a GPU with its uploads batched. When the commit returns,
   every upload has completed.
3. The render pass reads only the devices' own memory.

The host copy is a staging buffer. The prim is its only owner, from the sync
until every device has committed the frame, which under
docs/adr/0027-devices-run-one-frame-ahead.md each does as it moves to the
frame. The host copy is freed then, and at the latest before the next frame
syncs.
Devices read it only while they commit, and never read the memory of a
removed prim: they drop what they built from it. Only the devices' copies
persist, one in each device's memory. A desktop with one NUMA node and no
GPU holds the geometry once.

A prim is named by an id that the delegate assigns: a dense integer per kind
(prototypes, lights, materials, cameras, textures), reused once freed. An
instancer has none: it is flattened into the instances of the prototypes it
places, as the acceleration structures below say. The ids are the same on
every device. The change set uses them, and so do the cross-references of
render data, such as an instance's prototype and material. Each device keeps
its structures in tables indexed by id, and gives nothing back.

An updated prim carries umbra's change flags, which the delegate maps from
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

When a commit fails on any device (memory runs out, OptiX rejects a module,
a build fails), the render stops with an error that names the device and
the cause.

## Acceleration structures

Each device builds one acceleration structure per prototype, and one TLAS
(top-level acceleration structure) that holds the instances: Embree's
geometry BVHs and instance scene on a CPU device, the GASes and the IAS on
a GPU. Devices never share them.
Instancing has one level: nested instancers are flattened into instances of
the prototypes they place, with their transforms composed, and the
prototypes' geometry stays shared.

What a device rebuilds follows the change flags:

- `kTopology` rebuilds the prototype's structure.
- `kPoints` refits it, and rebuilds it after a fixed number of consecutive
  refits, since every refit loosens its bounds. That number is a constant
  of umbra's, not an option.
- `kPrimvars` and `kMaterials` rebuild no structure, only the buffers that
  shading reads, and a GPU's shader binding table.
- `kEmission` rebuilds no structure and no material, only the device's
  sampling of its emitters.
- The TLAS is rebuilt at every commit that changes an instance.

A GPU builds a GAS without `OPTIX_BUILD_FLAG_ALLOW_UPDATE`, which slows
tracing, and adds it at the first rebuild of a prototype that received
`kPoints`. Static geometry never pays for it.

## Layout

Each attribute of a prim is one array. Points are `float3` elements at a
16-byte stride, and indices three `uint32` per triangle. Each motion sample
has its own array of points. Every buffer is aligned to 16 bytes. Embree
takes these arrays as shared buffers and OptiX as vertex and index buffers,
with no conversion.

## Materials and textures

A material's host copy is its material network. At the commit, the host
compiles each material that changed once for each kind of device the render
uses: MaterialX's GenOsl, then OSL, into a batched shader group for CPU
devices and into PTX for GPUs, with the layout of its parameters. The change
set carries the compiled shader. Two GPUs share one PTX.

This section is decided and not built, since the integrator is a
placeholder that shades no light (README, "Status"): the host compiles no
material, and no device reads a texture. The change set carries each
material's network as the render delegate translated it
(docs/adr/0008-materials-cross-as-neutral-networks.md), and each texture's
file and color space, with no texel.

Each CPU device reads textures through its own OpenImageIO `TextureSystem`,
whose tile cache is in its node's memory. For GPUs, the host reads, at the
commit, each texture that a compiled material references for the first time:
its mip pyramid, in the file's format and color space. The change set
carries those texels, under the texture's id, and each GPU uploads them into
its own memory. A texture that several materials share is read once. The
conversion of texels to ACEScg happens as they are sampled
(docs/adr/0007-spectral-rendering-from-acescg.md), on either kind of device.

Ptex textures (#61), which hold a texture per face of a mesh, follow the
same split. Each CPU device reads them through its own `PtexCache`, in its
node's memory, as it reads other textures through its own `TextureSystem`.
The Ptex library runs on the CPU only, so for GPUs the host reads, at the
commit, each Ptex texture whole into a layout a GPU can sample, the faces'
data with the borders their filtering needs, and the change set carries it
as it carries other texels. A stage whose textures do not fit in a GPU's
memory fails at the commit with an error that says so; GPUs stream no
tiles, of Ptex or of other textures.

## The GPU module

The change set crosses into the GPU module as a view of plain data: spans
that point into the host copies, ids and flags, with no ownership. CPU
devices receive the same view. `ModuleApi` gains functions to create a
device on a GPU, to destroy it, and to commit a change set to it.
`kModuleAbiVersion` changes whenever a type of the view changes: it is a
hash, computed by the build, of the headers that define the module's ABI,
so it changes with any of them and is never raised by hand. The module
holds CUDA and OptiX only: neither OpenUSD, MaterialX, OSL nor
OpenImageIO.

## Considered options

- **One host copy that every device reads**, as ADR 0012 had it. A CPU
  device on another NUMA node would read the geometry remotely while
  shading, and a host copy would persist beside each GPU's upload.
- **A persistent host copy beside the devices' copies.** Nothing reads it
  after the commit, and a desktop would hold its geometry twice.
- **One `TextureSystem` shared by every CPU device.** Its tile cache would
  live on one node, and the others would read it remotely in every texture
  lookup.
- **Prims calling the devices from `Sync`.** Every device would have to be
  thread-safe against Hydra's parallel sync, and a GPU would receive many
  small uploads, interleaved with the sync.
- **Ownership shared with reference counts.** The order of Hydra's phases
  already tells when memory may be freed.
- **Handles that each device returns.** Every cross-reference in render data
  would need translating per device, and handles would cross the GPU
  module's ABI in both directions.
- **Hydra's dirty bits, or "the whole prim changed", in the change set.**
  The first would bring OpenUSD to the devices. The second would leave
  every device to diff buffers or to rebuild everything.
- **One array per component** (`x…`, `y…`, `z…`). Neither Embree nor OptiX
  reads it, so every device would convert it.
- **Nested instancing kept as nested structures.** A forest of instanced
  trees would hold fewer instances, but every level slows every trace.
- **Each device compiling materials from their networks.** The GPU module
  would hold MaterialX and OSL, and two GPUs would compile each material
  twice.
- **Owning C++ containers across the GPU module's ABI.** The module could
  keep or free umbra's memory by mistake.
- **A device dropped from the render when its commit fails.** Its ids would
  fall out of step for the rest of a sequence, and the render would ignore
  the devices `--devices` named.

## Consequences

- With N CPU devices and some GPUs, host memory holds the geometry N times,
  and each GPU holds it once. On a machine with several sockets, that is
  the price of a hot path with no remote reads.
- With P prototypes, a render on `cpu0` and `gpu0` builds P + 1
  acceleration structures on each. Instances are entries of the TLAS,
  not structures of their own.
- On a GPU, an instance that moves within the shutter needs an
  `OptixMatrixMotionTransform` between the IAS and its GAS. That adds a
  level to the traversable graph (depth 3) for those instances. Embree
  takes the motion of instances directly.
- Each CPU device's texture cache holds the tiles it reads, so a tile that
  several nodes sample is in memory once per node, and its file is read
  once per node.
- GPUs load whole textures, with no streaming of tiles.
- Splitting work between devices cannot rely on per-sample synchronization
  across them, such as a shared atomic counter that every sample touches.
  Devices take work in large blocks, outside the hot path. ADR 0021 has them
  take batches of sample passes from one counter, touched once per batch.
- Every commit copies what changed once per device, whatever its kind.
