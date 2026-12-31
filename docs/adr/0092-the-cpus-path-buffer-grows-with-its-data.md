# The CPU's path buffer grows with its data

Revises docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md.
A CPU thread's buffer of paths is no longer sized to stay in the core's L2.

## Why

Each thread of a CPU device carries its paths in one buffer, a structure of
arrays (src/device/cpu/paths.h). ADR 0071 sized it to stay in the core's L2,
and a static_assert held it to 288 KiB: a little over half of the 512 KiB L2
of the smallest processors that umbra is built for. The number was a margin
chosen when the buffer was first written, and no benchmark measured it.

The buffer grows with every quantity that a path carries to its pixel. The
guiding render var adds a direction to each path's first surface, and takes the
buffer to 295 KiB. Each new quantity would meet the limit again, sooner or
later. Packing a quantity into fewer bits, or keeping it elsewhere, only to
stay under a size that no measurement set, makes the code harder to read and
to change.

## The decision

- **The buffer holds what its paths need, at full precision.** Nothing in its
  layout is bent to fit a cache.
- **No assertion holds the buffer to a size.** Its size is what its arrays
  take: 1024 paths, and the sums of 256 pixels.
- **A cost shows in the CPU's benchmark** (`BM_Render`). A buffer that has
  grown too large for the caches shows there as a slower render, and is
  answered then, with the measurement.

## Considered options

- **Keep the limit, and pack the new quantities.** A direction fits in 4 bytes
  rather than 12. Each new quantity would need its own trick, and the limit
  would still be met.
- **Raise the limit.** It moves the problem, and keeps a number that no
  measurement set.

## Consequences

- src/device/cpu/paths.h loses kMostPathBytes and its static_assert. Its
  description says what the buffer holds, and no longer a size.
- docs/architecture.md no longer says that the buffer fits in the L2.
- The rest of ADR 0071 stands: a thread keeps its paths in a buffer of its
  own, as a structure of arrays, allocated on its NUMA node as the product
  starts.
