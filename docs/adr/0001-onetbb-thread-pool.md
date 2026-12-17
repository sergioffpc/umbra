# oneTBB is the thread pool of the process

Revised by docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md: libaom
encodes a movie on threads of its own, one per hardware thread, outside the
oneTBB pool.

All parallel work in the umbra process runs on one oneTBB thread pool. Every
umbra target links `TBB::tbb`. The dependencies that can run on oneTBB are
built to do so: Embree's tasking system, for example, is TBB. No library
then oversubscribes the CPU with a pool of its own.

oneTBB supports building without exceptions and RTTI. Modules therefore
include its headers directly, without a bridge in `src/ext/`.

libtbb is built with NUMA support (libtbbbind on hwloc), since umbra runs on
NUMA machines.

## Consequences

- libtbb reports out-of-memory and API misuse by throwing. Examples of misuse
  are a non-positive step, or a `task_group` destroyed without `wait()`.
  umbra's code is built without exceptions, so such a throw ends in
  `std::terminate`. An allocation failure in libc++ already ends the same
  way.
- ThreadSanitizer cannot see libtbb's synchronization unless libtbb is
  instrumented too. The tsan preset therefore links a ThreadSanitizer build
  of libtbb (see `cmake/UmbraSanitizers.cmake`).
