# cpu

The CPU device, `umbra::device::cpu`, renders on one NUMA node. Each NUMA
node has one CPU device. It renders from Embree's BVHs, built in the node's
own memory (`docs/adr/0004-render-devices.md`,
`docs/adr/0013-devices-render-from-their-own-memory.md`). It implements the
`Device` interface of `umbra::device::pipeline`, which never depends on it.

The CPU device calls Embree's API directly. It uses the handles, errors and
conversions of the Embree bridge, `umbra::base::bridge::embree`. On its hot
path it calls only the functions that the bridge redeclares nonblocking
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

Public headers (`include/umbra/device/cpu/`):

- `cpu_device.h`: `CpuDevice`, the device of a NUMA node, and the rays it
  intersects with its BVHs.

Sources (`src/device/cpu/`):

- `cpu_device.cc`: the device. It runs its commit and its renders on its
  arena. When its commit runs out of memory, it drops all it holds
  (Embree's `RTC_ERROR_OUT_OF_MEMORY`, `kResourceExhausted`). After each
  commit, it counts the bytes it holds by kind: its copies, its film, its
  paths, and Embree's bytes as its structures.
- `arena.h`: the device's oneTBB arena, bound to the node. The arena's
  threads bind their memory to the node.
- `embree_memory.h`: the bytes Embree holds for the device. Embree's memory
  monitor charges them to the device whose arena allocates them.
- `held.h`: what the device holds of the commits, in the id tables of
  `umbra/device/memory/id_table.h`: its copies, its BVHs, its TLAS and the
  table of the lights it samples.
- `commit.h`: the device's commit, which counts its figures as it goes:
  1. It applies the ids of the change set with `ApplyIds`.
  2. It makes the copies, and builds, refits or rebuilds the BVHs.
  3. It rebuilds the TLAS.

  `commit_log.h` logs, at trace level, what the commit built of each prim.
- `copies.h`: the device's own copies of the prims that a change set gives,
  in the node's memory. An update replaces some groups of members together.
  Each such group lives in a monotonic arena of its own.
- `bvh.h`: the device's BVHs. Each prototype has one, and so does each light
  with a shape. The TLAS instances them. Each placement says which light it
  is. It also says how far a point on it may round off its surface. `bvh.cc`
  converts Embree's ray into a light shape's (`ShapeRayOf`), and the shape's
  hit into Embree's (`HitOf`).
- `trace.h`: the rays, on the hot path. It finds what a ray meets first, and
  what each ray of a coherent packet meets first. It finds whether anything
  blocks a shadow ray, and the base color of a hit.
- `paths.h`: the paths a thread has under way, and the rays they wait for.
  It owns the list of the wavefront stages, and the size of a thread's
  buffer.
- `stages.h`: the render of one tile through the wavefront stages, on the
  hot path. Each wave of paths bounces through them until no path goes on.
- `render.h`: the device's render state and its render.
  - The render state is everything its batches read, made on its arena: its
    copies and BVHs, its film, the sampler's cache and the spectral tables.
    It holds the buffers of its threads' paths, the inputs of the batch it
    renders, and the device's `BatchSize`, which keeps its time per sample
    for the whole run.
  - The render takes sample passes in batches of about `kBatchTarget`. It
    cuts each batch into square tiles of the data window, `kTileSize` pixels
    a side. The code within a tile is `[[clang::nonblocking]]`.
  - The render copies its film into the host's once at the end. It also
    copies it after a batch when a `CopyRequest` asks.
