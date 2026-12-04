// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every umbra thread does before anything else: the state that is the
// thread's own, which a thread does not inherit from the one that starts
// it, and which a library's thread (a oneTBB pool thread, say) starts without;
// and its name.
//
// A thread's name is what `top -H`, `ps -L`, a debugger and umbra's thread
// stacks (apps/umbra/thread_stacks.h) show for it; Linux keeps it in
// /proc/<pid>/task/<tid>/comm, at most 15 bytes. A thread starts with the
// name of the thread that created it, so without names every thread of
// umbra is "umbra". umbra names each thread it starts after what it does
// ("progress", "accept"), and oneTBB's pool threads "tbb-worker-<n>"; the main
// thread keeps the program's name, which is also the process's, the one
// `pkill -x umbra` matches.

#ifndef UMBRA_CORE_THREAD_SETUP_H_
#define UMBRA_CORE_THREAD_SETUP_H_

#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Configures the calling thread: its floating-point state, subnormals
// flushed to zero (ConfigureThreadFloatingPoint, floating_point.h), and the
// alternate signal stack a crash report runs on (ConfigureThreadSignalStack,
// signal_stack.h).
//
// Call it first on the main thread, tests' and benchmarks' included, and on
// every oneTBB pool thread as it enters an arena of umbra's; a thread that
// umbra starts calls the overload that names it. Cheap after the first call on
// a thread; calling it again is harmless.
void ConfigureThread();

// Configures the calling thread as ConfigureThread() does, and names it
// `name`, cut to its first 15 bytes. Call it first on every thread that
// umbra starts.
void ConfigureThread(std::string_view name);

// Names the calling thread, a thread of oneTBB's pool, "tbb-worker-<n>",
// numbering them from 0 in the order they are first named. Only the
// first call on a thread names it, so a pool thread keeps its number as it
// moves between arenas.
void NameThreadPoolWorker();

// Names every oneTBB pool thread as it enters the arena of the calling thread
// (NameThreadPoolWorker), for the rest of the process: called once, from
// main, before any work, so that it observes the main thread's implicit
// arena, the one its tbb::parallel_for runs in. A CPU device's arena names
// the pool threads that enter it itself. oneTBB gives every other thread that
// starts work an implicit arena of its own, which nothing observes: a
// pool thread that only ever serves those, or a library's own arenas, keeps the
// name "umbra".
void NameThreadPoolWorkers();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_THREAD_SETUP_H_
