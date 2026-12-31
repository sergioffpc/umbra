# No allocations on the render hot path

Revised by docs/adr/0086-nothing-on-the-hot-path-waits.md. Nothing on the hot
path waits: it takes no lock and does no IO either, and on the CPU no two
threads write one variable. The exception below for the CPU's texture caches is
gone. A path whose texture tile is missing is set aside, and the texture tile is
read off the hot path.

The hot path is the integrator: the work a render repeats for every sample.
It runs on the CPU and on the GPU, and covers these steps:

1. generating a pixel's camera ray;
2. traversing the scene;
3. shading and sampling lights;
4. returning the pixel's color into the film.

A device runs the hot path for every sample of a batch of sample passes.
Two things are not on it: how a device divides a batch among its threads,
and what the device does between two batches.

Nothing on the hot path allocates memory. That rules out:

- `malloc` and `new`;
- a container that grows;
- `std::string` and `std::format`;
- on the GPU, device-side `malloc`, and `cudaMalloc` between frames.

Memory is allocated before the hot path starts, at two moments:

- when a scene is loaded or changes: geometry, BVHs, materials, lights;
- when a render starts: the image, the GPU buffers, and each thread's
  scratch memory. The render settings, such as the maximum path depth, size
  the scratch memory.

The hot path reuses that memory.

An allocation costs an unpredictable time. It may take a lock that every
thread shares. Over a long render, allocations fragment memory. A renderer
that allocates per sample runs only as fast as its allocator lets it.
Without allocations on the hot path, the allocator matters only while
loading. umbra therefore keeps the C library's allocator.
docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md
refines how umbra allocates off the hot path, with no allocator passed
around.

## Consequences

- Hot-path functions are declared `[[clang::nonallocating]]`, or
  `[[clang::nonblocking]]`, which also excludes locks. Clang's function
  effect analysis then reports, at compile time, a call that may allocate.
  The RealtimeSanitizer (`-fsanitize=realtime`) checks the same at run time.
  It checks inside third-party libraries too. clang 23 and its runtime are
  in the toolchain.
- A library call on the hot path that allocates, and cannot be avoided, is
  an exception. The call site marks it (`__rtsan::ScopedDisabler`) and says
  why. The known exceptions are the CPU's texture caches:
  - OpenImageIO's cache allocates a texture tile, under a lock, on each miss;
  - Ptex's cache (`PtexCache`, #61) does the same for a face's data.

  A larger cache makes misses rarer, but not absent. The GPU path uploads
  its textures before rendering, and has no such exception.
- A device renders a render product in batches of sample passes
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). The
  hot path is what the device does for each sample of a batch. On the CPU,
  that is the render of a row of pixels, the function that declares the
  effect. Some work is outside the hot path, and may allocate or wait:
  - oneTBB's hand-out of a batch's rows to the device's threads. It is the
    scheduler's work, and is not repeated per sample.
  - Taking a batch from the counter the devices share. It happens between
    batches.
  - Recording the passes a film holds. It happens between batches.
  - Copying a film to the host, under a lock a display's thread may hold.
    It happens between batches.
- Some memory has a size that follows a value that can be huge, such as the
  samples per pixel a product asks for. That memory is not reserved for its
  worst case before the render starts. Reserving it would exhaust the
  machine's memory for passes that may never be rendered. Instead it grows
  between batches, as the render needs it. The ranges of passes a film
  holds grow the same way.
- Diagnostics on the hot path are trace messages, which exist only in debug
  builds (docs/adr/0002-cli-diagnostics-on-stderr.md). A message that
  formats a string allocates.
- Errors on the hot path cannot be reported by building an `Error` with a
  message. They are recorded as values in preallocated memory. They are
  reported after the hot path ends.
