// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file holds what every umbra thread does before anything else. It
// sets the state that is the thread's own, and the thread's name. A thread
// does not inherit that state from the thread that starts it. A library's
// thread, such as a oneTBB pool thread, starts without it.
//
// `top -H`, `ps -L`, a debugger and umbra's thread stacks
// (apps/umbra/thread_stacks.h) show a thread by its name. Linux keeps the
// name in /proc/<pid>/task/<tid>/comm, at most 15 bytes. A thread starts
// with the name of the thread that created it. Without names, every thread
// of umbra is "umbra". So umbra names each thread it starts after what the
// thread does: "progress", "accept". It names oneTBB's pool threads
// "tbb-worker-<n>". The main thread keeps the program's name. That is also
// the process's name, the one `pkill -x umbra` matches.

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Configures the calling thread. It sets two things:
// - the floating-point state, with subnormals flushed to zero
//   (ConfigureThreadFloatingPoint, floating_point.h);
// - the alternate signal stack a crash report runs on
//   (ConfigureThreadSignalStack, signal_stack.h).
//
// Call it first on the main thread, in tests and benchmarks too. Call it on
// every oneTBB pool thread as the thread enters an arena of umbra's. A
// thread that umbra starts calls the overload that names it. After the
// first call on a thread, a call is cheap and harmless.
void ConfigureThread();

// Configures the calling thread as ConfigureThread() does. It also names
// the thread `name`, cut to its first 15 bytes. Call it first on every
// thread that umbra starts.
void ConfigureThread(std::string_view name);

// Names the calling thread, a thread of oneTBB's pool, "tbb-worker-<n>".
// The numbers start at 0, in the order the threads are first named. Only
// the first call on a thread names it. So a pool thread keeps its number
// as it moves between arenas.
void NameThreadPoolWorker();

// Names every oneTBB pool thread as it enters the calling thread's arena,
// for the rest of the process (NameThreadPoolWorker). main calls it once,
// before any work. It then observes the main thread's implicit arena, the
// one the main thread's tbb::parallel_for runs in. A CPU device's arena
// names the pool threads that enter it on its own. oneTBB gives every other
// thread that starts work an implicit arena of its own. Nothing observes
// those arenas. A pool thread keeps the name "umbra" if it only serves
// those, or a library's own arenas.
void NameThreadPoolWorkers();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
