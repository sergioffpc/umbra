# Allocation is placed by the thread and counted by the device

This decision refines docs/adr/0003-no-allocations-on-the-hot-path.md. ADR
0003 keeps allocations off the hot path and keeps the C library's allocator.
This decision answers what ADR 0003 left open. Does umbra pass allocators
around, as a type parameter or as an argument? And where does it use an
allocator of its own?

umbra's allocations are already governed by where and when they happen, not
by which allocator makes them:

- Nothing on the hot path allocates (ADR 0003).
- A CPU device binds the memory policy of its arena's threads to its NUMA
  node. Linux places a page on the node of the thread that first touches it.
  So any `new` made on the arena lands on the node
  (`src/device/cpu/arena.h`, `include/umbra/core/memory_policy.h`).
- Each device counts what it holds without an allocator. The CPU device's
  copies count their own bytes. Embree's memory monitor charges Embree's
  allocations to the device whose arena makes them
  (`src/device/cpu/embree_memory.h`). A GPU counts its device buffers. All
  of them feed `CommitFigures::held_bytes`
  (`include/umbra/device/commit_figures.h`).
- Nothing crosses a boundary as an owning container. The change set is spans
  and string views (docs/adr/0013-devices-render-from-their-own-memory.md).

An allocator would decide nothing that these do not.

## The decision

- **The C library's allocator**, as ADR 0003 keeps it. No replacement
  `malloc` (mimalloc, jemalloc, tbbmalloc).
- **Placement comes from the thread's memory policy**, not from an
  allocator. What a CPU device's arena allocates is on its node.
- **Accounting comes from per-device counters**, not from an allocator that
  counts.
- **No allocator type parameters.** No `std::vector<T, Alloc>` and no
  template over an allocator in umbra's types.
- **No allocator argument threaded through the code.** The functions that
  allocate take neither an allocator object nor a
  `std::pmr::memory_resource*`.
- **No per-sample scratch arena.** The wavefront integrator keeps a path's
  state in queues allocated before the hot path
  (docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md). A
  stage's temporaries live on the stack or in registers. ADR 0003 speaks of
  "each thread's scratch memory, sized from the render settings". That
  memory is those queues and the per-thread buffers sized at the start of a
  render, with plain allocations made before the hot path.
- **GPU memory is `ext::cuda::DeviceBuffer` RAII**
  (`include/umbra/ext/cuda/owners.h`), allocated outside the hot path.
- **A CPU device's copies are the one arena.** `Storage`
  (`src/device/cpu/copies.h`) holds a CPU device's copy of each group of
  members that an update replaces together. `Storage` is a monotonic arena:
  1. it allocates chunks of bytes;
  2. it hands out arrays from them;
  3. it frees them all at once when the group is replaced or dropped.

  An array larger than a chunk gets a chunk of its own. The arena stays
  inside `src/device/cpu`. What it hands out are the spans render data
  already holds. Its chunks are counted into `held_bytes`. They land on the
  device's node by first touch on the arena's threads, as any other
  allocation there does. The arena was measured before it was adopted, as
  below.

## The measurement

A CPU device's copies were first one `std::vector` per array. The vectors
were kept in a pool per element type and freed all at once per group of
members. That is the lifetime of a monotonic arena, with one heap allocation
per array.

The commit benchmarks gained a case of many small prototypes,
`BM_CpuCopy/prototypes` (`benchmarks/device/commit_cases.h`). It is the first
commit of 10 000 prototypes of 12 triangles each, timed by the commit's
`copy_time`. The setup was:

- Both versions ran with `python3 -m forge bench --tier micro`, the quick
  suite of 5 repetitions of 20 commits each.
- They ran in four rounds, alternating which ran first.
- `python3 -m forge bench --compare` compared each round's pair.
- The machine was a 32-core Threadripper PRO 3975WX, shared with other
  builds.
- The load is the one-minute load average before and after each run.

Each cell is the median in milliseconds, with the interquartile range in
parentheses.

| Round | Copies | Load | Copy/prototypes | Build/cloud | Rebuild/cloud | Refit/cloud |
|---|---|---|---|---|---|---|
| 1 | per array | 8 → 34 | 6.52 (0.16) | 7.99 (0.25) | 7.90 (0.16) | 1.62 (0.03) |
| 1 | arena | 24 → 30 | 2.23 (0.06) | 6.56 (0.12) | 6.46 (0.14) | 1.27 (0.03) |
| 2 | arena | 30 → 55 | 2.18 (0.10) | 21.91 (1.43) | 23.72 (18.98) | 2.93 (0.41) |
| 2 | per array | 45 → 40 | 7.54 (0.09) | 6.70 (0.10) | 6.58 (0.12) | 1.29 (0.01) |
| 3 | per array | 40 → 32 | 7.46 (0.17) | 6.79 (0.05) | 6.62 (0.15) | 1.31 (0.04) |
| 3 | arena | 24 → 28 | 2.27 (0.08) | 6.62 (0.08) | 6.56 (0.08) | 1.32 (0.01) |
| 4 | arena | 28 → 28 | 2.16 (0.05) | 6.63 (0.15) | 6.46 (0.01) | 1.30 (0.02) |
| 4 | per array | 20 → 33 | 7.62 (0.32) | 6.72 (0.11) | 6.58 (0.05) | 1.31 (0.00) |

The arena is adopted. The copy of many small prototypes takes under a third
of the time: 2.16 to 2.27 ms against 6.52 to 7.62 ms. `--compare` calls the
arena faster in every round, with the interquartile ranges far apart.

For that case, the arena changed the whole commit:

- The commit went from 36.8–39.4 ms to 31.4–31.7 ms.
- The heap allocations of each iteration, the making of its device included,
  went from 554 k to 469 k.
- What the device holds went from 60.7 MiB to 47.2 MiB. The chunks hold more
  than the arrays did, the room left in a group's open chunk included.
  `held_bytes` and `copied_bytes` now count that room. But a storage no
  longer carries 16 empty pools.

The cases of one large mesh hold the same bytes. They are the build, rebuild
and refit of a cloud of 100 k triangles, and of 16 instances of 1 k. A large
array gets a chunk sized to it, and is copied with no value written first.
Their times follow the machine's load. The spikes of rounds 1 and 2 slowed
one version's run each. `--compare` calls them faster in some rounds and
slower in others. A set of four rounds of the same kind, under loads of 6 to
29, had every one of them within noise.

Earlier versions of the arena were measured the same way, under loads of 9
to 84. They gave 1.8 to 1.9 ms on the copy case. Two were dropped:

- One kept its chunks in a list of raw allocations, which the rule against
  raw `new` rules out.
- One zeroed each array before copying it in, which made the refit of the
  cloud 26 % slower.

## Considered options

- **`std::vector<T, Alloc>` everywhere.** The allocator becomes part of the
  type, so `vector<T, A>` and `vector<T, B>` do not mix. Templates spread
  through every signature, and compile times grow. umbra's interfaces are
  spans and views, so the parameter has nothing to buy.
- **An allocator argument on every function that allocates.** It pays where
  nothing allocates implicitly and the caller decides placement. In umbra,
  the memory policy decides placement and the counters decide accounting.
  ADR 0003 keeps allocations off the hot path. So the argument would add a
  parameter to every such function and decide nothing new.
- **`std::pmr` containers in device data or the change set.** They add a
  pointer per container and a virtual call per allocation. And an owning
  container must not cross the GPU module's ABI (ADR 0013).
- **A global replacement allocator (mimalloc, jemalloc, tbbmalloc).** It is
  not needed while allocations stay off the hot path. It is worth measuring
  only if a profile of the commit points at `malloc`.
- **One `std::vector` per copied array**, as the copies were. It makes a heap
  allocation per array. The measurement above shows that this costs three
  quarters of the copy of a scene of small prims.
- **`std::pmr::monotonic_buffer_resource` for the copies.** It cannot be
  moved, and a CPU device's copies live in id tables that move and replace
  them. It calls its upstream resource through a virtual call. Counting its
  bytes takes a counting upstream resource of umbra's own. A bump arena of a
  few dozen lines inside `src/device/cpu` does what the copies need.
- **A per-thread scratch arena reset per pixel or per sample.** It serves an
  integrator that builds a BSDF per intersection on the thread that traces
  the path. The wavefront integrator keeps that state in its queues.
- **A sub-allocator for a GPU's many small structures.** It is a separate
  concern, of CUDA memory rather than C++ allocators. It is to take up if
  many small GAS buffers ever show up as a cost.

## Consequences

- Code that allocates calls `new` or makes a standard container. It does so
  on the thread whose memory policy places it, before the hot path. An
  interface takes and returns spans and views, never an allocator.
- A device's `held_bytes` is the sum of its own counters. So a new owner of
  device memory counts its own bytes into it.
