// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The thread stacks: a report of where each thread of a running umbra is.
//
// The problem. A render that seems stuck or slow gives no sign of what it is
// doing. A crash writes a report (crash_report.h), but nothing has crashed. A
// debugger could look into the process, but it is rarely there where umbra
// runs, such as in a container.
//
// The solution. umbra writes the report on demand, on stderr, when it receives
// the signal SIGUSR1 or SIGQUIT
// (docs/adr/0033-diagnostic-signals-are-handled-in-process.md):
//
//   kill -USR1 <pid>          # or pkill -USR1 -x umbra
//
//   umbra 0.1.0 (Release, armv8.2-a+fp16+dotprod+rcpc): stacks of 14 ...
//   thread 4242 (umbra):
//     #0 0xffff8a1b2c3c (/usr/lib/libc.so.6+0x8c3c) __futex_wait+0x1c
//     #1 0xaaaab1c2d3e3 (/opt/umbra/bin/umbra+0x1d3e3)
//     ...
//   thread 4250 (tbb-worker-3):
//     #0 0xffff7e123456 (/opt/umbra/lib/libOpenImageDenoise_device_cpu...)
//   thread 4261 (accept): no answer
//   objects:
//     /usr/lib/libc.so.6
//     /opt/umbra/bin/umbra build ID 3f9a...
//
// The parts of the report:
//
// - The first line gives the version, the build type and the CPU, as the crash
//   report does. Then it gives the number of threads, the signal, the process
//   ID and the time, in UTC.
// - Each thread follows, by its ID and its name
//   (include/umbra/base/thread/thread_setup.h), with its frames, innermost
//   first. A frame is one call that the thread is in.
// - The objects, the files of code that the frames lie in, close the report,
//   with their build IDs.
//
// Frames and objects take the crash report's format, which stack_trace.h
// explains. The report starts with a newline, which ends a progress line drawn
// in place. It lists 256 threads at most, and counts the rest.
//
// How the stacks are gathered. A thread can read only its own stack. The kernel
// gives the signal to one thread, and that one asks the others:
//
//   the thread that     │ list │ ask │ own stack │ wait  …  │ write │
//   got the signal
//   another thread               │ stack │ goes on
//   a thread that blocks           no answer
//   the request
//
// The wait lasts at most three seconds in all. A thread may not answer in that
// time, because it blocks SIGUSR1 or is stopped. The report lists it as "no
// answer", and still ends.
//
// After the report. The signal decides what umbra does:
//
// - On SIGUSR1, umbra goes on with its work.
// - On SIGQUIT, which Ctrl-\ sends in a terminal, umbra dies of the signal, as
//   it would without the report. It dumps core, and its exit status is 128 + 3.
//   So Ctrl-\ ends an umbra that does not answer Ctrl-C, and the report tells
//   where it hung.
//
// While umbra writes a report, other signals act as follows:
//
// - Another SIGUSR1 is ignored.
// - A SIGQUIT ends the process once the report is done, or after ten seconds.
// - A crash ends the process at once, with its own report.
//
// Two processes, one terminal. `umbra render` is two processes: the coordinator
// node, and the render node that it forks. On a terminal, the render node's
// stderr is a pipe that the coordinator node reads and writes out
// (apps/umbra/stderr_relay.h). Its reports then go two ways:
//
// - SIGUSR1's report goes to stderr, the pipe. The coordinator node writes it
//   above its progress lines.
// - SIGQUIT's report goes to the terminal itself. Ctrl-\ ends the coordinator
//   node too, which then relays nothing. The render node first waits for its
//   coordinator node to end, five seconds at most. So the two reports follow
//   each other, and do not mix. The shell's line on how the coordinator node
//   died comes between them. A coordinator node still alive after the wait
//   relays the report, as it does SIGUSR1's.
//
// The report uses only signal-safe calls, except those that stack_trace.h
// lists. See thread_stacks.cc for how.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Installs the report on SIGUSR1 and SIGQUIT, for the whole process. main
// calls it once, beside the crash report, before any command runs and any
// thread starts. Fails when a handler cannot be installed.
std::expected<void, base::core::Error> InstallThreadStacks();

// Sends the report of SIGQUIT to the file descriptor `output` from this
// call on, not to stderr. A process calls it when its stderr is a pipe that
// another process relays, and that process ends on the same SIGQUIT. The
// report then waits for the reader of stderr to end, five seconds at most,
// and 200 ms more for the shell's line on that end, before it is written.
// A reader still there after the wait gets the report on stderr.
// `output` stays open for the rest of the process.
// SIGUSR1's report still goes to stderr.
void WriteQuitStacksTo(int output);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
