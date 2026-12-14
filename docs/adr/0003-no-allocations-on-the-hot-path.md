# No allocations on the render hot path

The hot path is the integrator: the work a render repeats for every sample,
from generating a pixel's camera ray, through traversing the scene, shading
and sampling lights, to returning the pixel's color into the film, on the CPU
and on the GPU. A device runs it for every sample of a batch of sample
passes. How a device divides a batch among its threads, and what it does
between two batches, is not on it. Nothing on the hot path allocates memory:
no `malloc`, no `new`, no container that grows, no `std::string` or
`std::format`, and on the GPU no device-side `malloc` and no `cudaMalloc`
between frames.

Memory is allocated before the hot path starts: when a scene is loaded or
changes (geometry, BVHs, materials, lights), and when a render starts
(the image, the GPU buffers, and each thread's scratch memory, sized from the
render settings such as the maximum path depth). The hot path reuses it.

An allocation costs an unpredictable time, may take a lock shared by every
thread, and fragments memory over a long render; a renderer that allocates
per sample runs as fast as its allocator lets it. Without allocations on the
hot path, the allocator only matters while loading, so umbra keeps the C
library's. How umbra allocates off the hot path, with no allocator passed
around, is refined by
docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md.

## Consequences

- Hot-path functions are declared `[[clang::nonallocating]]` (or
  `[[clang::nonblocking]]`, which also excludes locks), so that clang's
  function effect analysis reports at compile time a call that may allocate.
  The RealtimeSanitizer (`-fsanitize=realtime`) checks the same at run time,
  inside third-party libraries too. clang 23 and its runtime are in the
  toolchain.
- A library call on the hot path that allocates and cannot be avoided is an
  exception: it is marked where it is called (`__rtsan::ScopedDisabler`) and
  says why. The known ones are the CPU's texture caches: OpenImageIO's,
  which allocates a tile, under a lock, on each miss, and Ptex's
  (`PtexCache`, #61), which does the same for a face's data. A larger cache
  makes misses rarer but not absent. The GPU path uploads its textures
  before rendering and has no such exception.
- A device renders a render product in batches of sample passes
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md): the
  hot path is what the device does for each sample of a batch. On the CPU
  that is the render of a row of pixels, the function the effect is
  declared on. oneTBB's hand-out of a batch's rows to the device's threads
  is the scheduler's work, not repeated per sample: it is outside the hot
  path, and may allocate or wait. Taking a batch from the counter the
  devices share, recording the passes a film holds and copying a film to
  the host, under a lock a display's thread may hold, happen between
  batches, outside it too, and may allocate.
- Memory whose size follows a value that can be huge, such as the samples
  per pixel a product asks for, is not reserved for its worst case before
  the render starts: that would exhaust the machine's memory for passes
  that may never be rendered. It grows between batches, as the render
  needs it, as the ranges of passes a film holds do.
- Diagnostics on the hot path are trace messages, which exist only in debug
  builds (docs/adr/0002-cli-diagnostics-on-stderr.md); a message that formats
  a string allocates.
- Errors on the hot path cannot be reported by building an `Error` with a
  message; they are recorded as values in preallocated memory and reported
  after the hot path ends.
