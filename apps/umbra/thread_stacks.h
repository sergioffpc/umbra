// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The thread stacks: a report of where each thread of a running umbra is.
// umbra writes it on stderr when it receives SIGUSR1 or SIGQUIT. It serves
// a render that seems stuck or slow, without attaching a debugger
// (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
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
// - The first line gives the version, build type and CPU, as the crash
//   report does. Then it gives the number of threads, the signal, the
//   process ID and the time, in UTC.
// - Each thread follows, by its ID and its name
//   (include/umbra/base/thread/thread_setup.h), with its frames, innermost
//   first.
// - The objects the frames lie in close the report, with their build IDs.
//
// Frames and objects take the crash report's format (stack_trace.h). So
// CONTRIBUTING.md's symbolizing command reads both reports. The report
// starts with a newline, which ends a progress line drawn in place.
//
// A report lists 256 threads at most, and counts the rest.
//
// Each thread walks its own stack, asked by a signal of its own. A thread
// may not answer within three seconds in all. It may block SIGUSR1, for
// example, or be stopped. The report lists such a thread as "no answer",
// and still ends.
//
// After the report, the signal decides what umbra does:
// - On SIGUSR1, umbra carries on as if nothing had happened.
// - On SIGQUIT (Ctrl-\ in the terminal), umbra dies of SIGQUIT as it would
//   without the report. It dumps core, with the exit status 128 + 3. As
//   with a Go program, Ctrl-\ ends an umbra that does not answer Ctrl-C.
//   The report tells where it hung.
//
// While umbra writes a report, other signals act as follows:
// - Another SIGUSR1 is ignored.
// - A SIGQUIT ends the process once the report is done.
// - A crash ends the process at once, with its own report
//   (crash_report.h).
//
// The render node that `umbra render` forks may write through its
// coordinator node, over a pipe (apps/umbra/commands/join.h). Its reports
// then go two ways:
// - SIGUSR1's report goes to stderr, the pipe. The coordinator node writes
//   it above its progress lines.
// - SIGQUIT's report goes to the terminal itself. Ctrl-\ ends the
//   coordinator node too, which then relays nothing. The render node first
//   waits for its coordinator node to end, five seconds at most. So the two
//   reports follow each other, and do not mix. The shell's line on how the
//   coordinator node died comes between them. A coordinator node still
//   alive after the wait relays the report, as it does SIGUSR1's.
//
// The report uses only calls that are safe in a signal handler, except
// those the crash report makes too (stack_trace.h). See thread_stacks.cc
// for how.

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
