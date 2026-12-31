# Nothing on the hot path waits

This decision revises three ADRs:

- docs/adr/0003-no-allocations-on-the-hot-path.md. Its rule covers every
  wait, and not only allocations. Its exception for the CPU's texture caches
  is gone.
- docs/adr/0013-devices-render-from-their-own-memory.md, on how a CPU device
  reads its textures.
- docs/adr/0047-opacity-is-decided-in-traversal-by-a-presence-program.md, on
  a texture that a presence program misses.

The hot path is what ADR 0003 says it is: what a device repeats for every
sample, from a pixel's camera ray to its color in the film.

## Why

ADR 0003 forbids allocations because an allocation costs an unpredictable
time, and may take a lock that every thread shares. The same is true of a
lock itself, and of a read from a file. A thread that waits renders nothing.
The more threads a machine has, the more of them wait for the same thing.

ADR 0003 also allowed one exception: a texture cache that misses a texture tile
reads it from its file, under a lock, in the middle of shading. That exception
is the worst of these waits. A file on a network mount may take milliseconds to
answer, the time of thousands of rays.

No device reads a texture yet. So the rule costs no rewrite now, and the
shading stage can be designed for it.

## The decision

On the hot path, no thread waits for another thread or for the operating
system. That rules out:

1. **Allocations**, as ADR 0003 says.
2. **Locks**, and every other way to wait for a thread: a condition variable,
   a semaphore, a barrier, or a loop that spins until a value changes.
3. **IO**: files, sockets, pipes and logs. A file mapped into memory counts
   too. The first read of a page of it may wait for the disk, though the code
   shows a plain read of memory.
4. **On the CPU, a variable that several threads write**, atomic or not. An
   atomic takes no lock, but its cache line moves from core to core at each
   write, and the cores wait for it. Each thread counts in memory of its own,
   and the device adds the counts up between two batches.

There is no exception. A library call that may wait does not belong on the hot
path.

Three things are allowed:

- **The film's planes on the CPU.** The threads of a device write one film, each
  the pixels of its own image tiles. Two image tiles may share a cache line at
  their edge. A pixel is written once per batch, after all its samples, so the
  line rarely moves.
- **The output of a learning render on the CPU.** The threads of a device write
  one array of light samples, each the samples of its own image tiles, in the
  places of the array that belong to those image tiles
  (`src/device/cpu/learning.h`). The places of two image tiles may share a
  cache line where they meet. A place is written once, so the line rarely
  moves. Each thread keeps where its next sample goes, and how many it has
  kept, in memory of its own. An array for each thread is not taken: any thread
  may trace any image tile, so each array would need the room of the whole
  output.
- **`atomicAdd` on a GPU.** Thousands of threads append paths to one queue,
  and an atomic addition gives each its place. No thread waits for another to
  let go of anything. The counts of rays are added up in the same way.

## Textures

A texture cache reads a texture in small blocks of texels, its texture tiles.
It reads and holds each one whole. So a path that needs one texel, x, brings
its neighbors into memory too:

```
  ┌────┬────┬────┐
  │    │    │    │     a texture of 3 × 2 texture tiles
  ├────┼────┼────┤
  │    │ x  │    │     only the one that holds x is read
  └────┴────┴────┘
```

A CPU device still reads textures through caches of texture tiles in its node's
memory, so a scene's textures may be larger than that memory. What changes is
what a miss does:

1. The hot path looks a texture tile up only among those already in memory.
2. When the texture tile is missing, the path records which one it needs, in
   memory allocated beforehand. The path is set aside, and the thread goes on
   with the others.
3. Off the hot path, the missing texture tiles are read. There, a read may
   allocate, lock and wait.
4. The paths set aside then run the same step again, with their texture tiles in
   memory.

A path set aside gives the same sample as one that found its texture tile. It
never takes a coarser level of the texture in its place. So the image does not
depend on what the cache held.

A presence program (ADR 0047) reads its texture while a ray traverses the scene.
When its texture tile is missing, the ray is abandoned and its path set aside.
The ray is traced again from its start. ADR 0047's random choice is a hash of
the sample and of the surface, so the ray makes the same choices again.

#105 settles the rest, with the first texture read:

- how a lookup asks only for texture tiles in memory. OpenImageIO's
  `TextureSystem` reads a missing texture tile inside the call that samples the
  texture;
- who reads the texture tiles, and when: the device's own threads between two
  waves of paths, or other threads;
- how a texture tile stays in memory until the paths that wait for it have run,
  so that two paths do not evict each other's texture tiles forever.

#61 follows the same scheme for `PtexCache`. A GPU holds each texture whole
(ADR 0013), and has no miss.

## How the rule is checked

- Hot-path functions are `[[clang::nonblocking]]`. The weaker
  `[[clang::nonallocating]]`, which ADR 0003 also accepted, allows locks, so
  it is not enough.
- clang's function effect analysis reports a call that may allocate or lock,
  as the code compiles.
- The RealtimeSanitizer stops a test in which such a function allocates,
  locks or makes a system call that blocks, inside libraries too.
- No tool sees a page fault, or a variable that several threads write. Review
  looks for those.

`__rtsan::ScopedDisabler` never excuses a wait on the hot path. Its one use is
the failed assertion, which ends the process
(docs/adr/0059-invariants-no-type-expresses-are-asserted.md).

## Considered options

- **Keep the exception for the texture caches.** It is the simplest, since
  both libraries work so. But a slow file system would stop the threads one by
  one, and their cores with them.
- **Hold every texture whole, as a GPU does.** Nothing could miss. But a scene
  whose textures exceed a NUMA node's memory would not render, and production
  scenes do.
- **Read a coarser level when a texture tile is missing.** No path would wait.
  But the image would depend on what the cache held.

## Consequences

- The code meets the rule as it stands. No function of the hot path changes.
- The shading stage of a CPU device needs a queue for the paths set aside, and
  the memory for it is allocated before the hot path starts.
- A miss no longer stops a thread, but it still costs a read, and the step
  that runs again. The figures of the texture caches (#1004) measure the reads
  off the hot path.
