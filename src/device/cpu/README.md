# device/cpu

The CPU device, `umbra::device::cpu`: one per NUMA node, which renders from
Embree's BVHs, built in the node's own memory
(`docs/adr/0004-render-devices.md`,
`docs/adr/0013-devices-render-from-their-own-memory.md`). It implements the
`Device` interface of `umbra::device`, which never depends on it.

It calls Embree's API directly, with the handles, errors and conversions of
the Embree bridge, `umbra::ext::embree`, and calls on its hot path only the
functions the bridge redeclares nonblocking
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

Public headers (`include/umbra/device/cpu/`):

- `cpu_device.h`: `CpuDevice`, the device of a NUMA node, and the rays it
  intersects with its BVHs.

Sources (`src/device/cpu/`):

- `cpu_device.cc`: the device, which runs its commit and its renders on
  its arena, and drops all it holds when its commit runs out of memory
  (Embree's `RTC_ERROR_OUT_OF_MEMORY`, `kResourceExhausted`).
- `arena.h`: its oneTBB arena, bound to the node, whose threads bind their
  memory to the node.
- `embree_memory.h`: the bytes Embree holds for it, charged by Embree's
  memory monitor to the device whose arena allocates them.
- `held.h`: what it holds of the commits, in the id tables of
  `umbra/device/id_table.h`: its copies, its BVHs, its TLAS and the table of
  the lights it samples.
- `commit.h`: its commit: the ids of the change set applied with
  `ApplyIds`, the copies and the BVHs built, refitted or rebuilt, and the
  TLAS rebuilt, with the figures it counts of them.
  `commit_log.h` logs, at trace, what it built of each prim.
- `copies.h`: its own copies of the prims a change set gives, in the node's
  memory, each group of members an update replaces together in a
  monotonic arena of its own.
- `bvh.h`: its BVHs: one per prototype, one per light with a shape, and the
  TLAS that instances them. Each placement says which light it is, and how far
  a point on it may round off its surface.
- `trace.h`: the rays, on the hot path: what a ray meets first, whether
  anything blocks a shadow ray, and the base color of a hit.
- `paths.h`: the paths a thread has under way, and the rays they wait for. It
  owns the list of the stages, and the size of a thread's buffer.
- `stages.h`: the render of one tile, through those stages, on the hot path:
  each wave of paths bounces through them until no path goes on.
- `render.h`: its render state, everything its batches read, made on its
  arena: its copies and BVHs, its film, sampler's cache and spectral tables,
  the buffers of its threads' paths, and the inputs of the batch it renders;
  and the render of the sample
  passes it takes, in batches of about `kBatchTarget`, each cut into square
  tiles of the data window, `kTileSize` pixels a side, and
  `[[clang::nonblocking]]` within a tile, and the copy of its film
  into the host's after a batch when a `CopyRequest` asks, and once at the
  end.
