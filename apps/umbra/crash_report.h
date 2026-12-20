// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The crash report: what umbra writes on stderr when a fatal signal ends
// it. The fatal signals are SIGSEGV, SIGILL, SIGBUS, SIGFPE and SIGABRT.
// Without the report, the shell prints only "Illegal instruction (core
// dumped)". In a container, the core dump is usually out of reach. The
// report names the signal, where it struck, and the stack that led there:
//
//   umbra crashed: SIGILL: illegal opcode
//     fault address 0xffff8a024444, pc 0xffff8a024444
//   umbra version 0.1.0 (Debug, armv8.2-a+fp16+dotprod+rcpc)
//   stack, innermost first:
//     #0 0xffff8a024444 (/opt/umbra/lib/libkernels.so+0x24444) Run+0x24
//     #1 0xffff8a0219ab (/opt/umbra/lib/libkernels.so+0x219ab)
//     #2 0xaaaab8c312e7 (/opt/umbra/bin/umbra+0x3c12e7)
//     ...
//   objects:
//     /opt/umbra/lib/libkernels.so
//     /opt/umbra/bin/umbra build ID 9e04...
//
// The lines of the report:
// - The first line gives the signal, and why it was sent (si_code,
//   signal(7)).
// - The second line gives the fault address and the program counter where
//   the thread stopped. A signal that a process sent has no fault address,
//   such as one from kill, raise or abort. The sender's process ID takes
//   its place.
// - The frames and the objects follow. stack_trace.h describes them and how
//   to read them. The thread stacks of thread_stacks.h share that format.
//
// Then the signal's default action runs, as if no report were installed.
// The core dump and the exit status stay what they would be. In a shell,
// the exit status is 128 plus the signal's number.
//
// The report uses only calls that are safe in a signal handler, except
// those that stack_trace.h lists. A watchdog bounds their wait. See
// crash_report.cc for how and why.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Installs the report on every fatal signal, for the whole process. Gives
// the calling thread its alternate signal stack
// (include/umbra/base/thread/signal_stack.h). main calls it once, before any
// command runs.
//
// A process writes one report at most:
// - A fault while reporting dies at once with the signal's default action.
// - A fault in another thread at the same time gives the first report two
//   seconds to finish. Then it dies with its own signal's default action.
//
// Fails when a handler cannot be installed. A thread without an alternate
// stack still reports every fault except a stack overflow.
std::expected<void, base::core::Error> InstallCrashReport();

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
