// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a thread of umbra does before anything else: it sets up what belongs to
// the thread alone, and takes a name. This file owns why.
//
// The setup. Most of a program's state is shared by all its threads. Some is
// not: each thread has its own copy, and has to set it for itself. umbra sets
// two such things:
//
// - how the thread computes with numbers very close to zero
//   (include/umbra/base/thread/floating_point.h). If threads differed, the same
//   arithmetic could be slow, or give another result, on some of them;
// - the stack on which a crash is reported
//   (include/umbra/base/thread/signal_stack.h). Without it, a thread whose own
//   stack overflows ends the process with no report.
//
// What a new thread starts with. Linux gives it a copy of the first, from the
// thread that creates it, and none of the second. umbra does not rely on the
// copy. Some threads are created by a library, such as those of oneTBB's pool,
// the threads that share out umbra's parallel work
// (docs/adr/0001-onetbb-thread-pool.md). Nothing says that the thread that
// creates them is set up. So each thread sets both.
//
// Names. A render has many threads, and tools that look into a running program
// list them: `top -H`, `ps -L`, a debugger, and umbra's own thread stacks
// (apps/umbra/thread_stacks.h). They show each thread by its name. A thread
// starts with the name of the thread that creates it, so without names of
// their own they would all be "umbra". So umbra names them:
//
// - A thread that umbra starts has the name of what it does, such as "progress"
//   or "accept".
// - A thread of oneTBB's pool is "tbb-worker-<n>".
// - The main thread keeps the program's name. That is also the name of the
//   process, the one that `pkill -x umbra` looks for.
//
// Linux keeps at most 15 bytes of a name, in /proc/<pid>/task/<tid>/comm.

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Sets up the calling thread, without naming it:
// - it treats numbers very close to zero as zero
//   (ConfigureThreadFloatingPoint, floating_point.h);
// - it has the alternate signal stack that a crash report runs on
//   (ConfigureThreadSignalStack, signal_stack.h).
//
// It is for two kinds of thread:
// - the main thread, before anything else, in tests and benchmarks too;
// - each thread that enters an arena that umbra watches, as it enters. An arena
//   is a group of threads in which oneTBB runs one body of work
//   (src/device/cpu/arena.h). ConfigureThreadPoolWorkers says which arenas
//   umbra watches.
//
// A thread that umbra starts calls the overload that names it. After the
// first call on a thread, a call is cheap and harmless.
void ConfigureThread();

// Sets up the calling thread as ConfigureThread() does, and names it `name`,
// cut to its first 15 bytes. Call it first on every thread that umbra starts.
void ConfigureThread(std::string_view name);

// Names the calling thread, a thread of oneTBB's pool, "tbb-worker-<n>".
// The numbers start at 0, in the order the threads are first named. Only
// the first call on a thread names it. So a pool thread keeps its number
// as it moves between arenas.
void NameThreadPoolWorker();

// From now until the process ends, sets up every oneTBB pool thread that comes
// to help the calling thread (ConfigureThread), and names it
// (NameThreadPoolWorker). It does both as the thread enters, before the thread
// runs any of the work. The main thread calls it once, before it starts any
// parallel work. Later calls do nothing.
//
// A pool thread is set up and named in one of two arenas:
// - The main thread's own. oneTBB gives each thread that starts parallel work
//   an arena, its implicit arena. This function watches the caller's.
// - A CPU device's. The device sets up and names the pool threads that enter it
//   (src/device/cpu/arena.h).
//
// Nothing watches the implicit arenas of the other threads, or the arenas that
// a library makes. A pool thread that has only been in those is still called
// "umbra", and has no alternate signal stack.
void ConfigureThreadPoolWorkers();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
