// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stacks of every thread of a running umbra, written on stderr when it
// receives SIGUSR1 or SIGQUIT: where each thread is at that moment, for a
// render that seems stuck or slower than it should be, without attaching a
// debugger (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
//
//   kill -USR1 <pid>          # or pkill -USR1 -x umbra
//
//   umbra 0.1.0 (Release, apple-m2): stacks of 14 threads on SIGUSR1, ...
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
// The first line gives the version, build type and CPU, as the crash
// report does, the number of threads, the signal, the process ID and the
// time, in UTC. Then each thread, by its ID and its name
// (include/umbra/core/thread_setup.h), with its frames, innermost first;
// and the objects the frames lie in, with their build IDs. Frames and
// objects are written as in the crash report (stack_trace.h), so that
// CONTRIBUTING.md's symbolizing command reads both. The report starts with
// a newline, which ends a progress line drawn in place.
//
// A report lists 256 threads at most, and counts the rest.
//
// Each thread walks its own stack, asked by a signal of its own. A thread
// that does not answer within three seconds in all, because it blocks
// SIGUSR1, say, or is stopped, is listed as "no answer"; the report still
// ends.
//
// On SIGUSR1, umbra then carries on as if nothing had happened. On SIGQUIT
// (Ctrl+\ in the terminal), it then dies of SIGQUIT as it would have
// without the report, with a core dump and the exit status 128 + 3, as a Go
// program does: Ctrl+\ ends a umbra that no longer answers Ctrl+C, and
// tells where it hung. While a report is being written, another SIGUSR1 is
// ignored, a SIGQUIT ends the process once the report is done, and a crash
// ends it at once with its own report (crash_report.h).
//
// The report uses only calls that are safe in a signal handler, but those
// the crash report makes too (stack_trace.h); thread_stacks.cc says how.

#ifndef UMBRA_APPS_UMBRA_THREAD_STACKS_H_
#define UMBRA_APPS_UMBRA_THREAD_STACKS_H_

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Installs the report on SIGUSR1 and SIGQUIT, for the whole process.
// Called once, from main, beside the crash report, before any command runs
// and any thread starts. Fails when a handler cannot be installed.
std::expected<void, core::Error> InstallThreadStacks();

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_THREAD_STACKS_H_
