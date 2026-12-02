// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report umbra writes on stderr when a fatal signal ends it: SIGSEGV,
// SIGILL, SIGBUS, SIGFPE or SIGABRT. Without it the process dies with
// nothing but the shell's "Illegal instruction (core dumped)", and in a
// container the core dump is usually out of reach. With it, the report
// names the signal, where it struck and the stack that led there:
//
//   umbra crashed: SIGILL: illegal opcode
//     fault address 0xffff8a024444, pc 0xffff8a024444
//   umbra version 0.1.0 (Debug, apple-m2)
//   stack, innermost first:
//     #0 0xffff8a024444 (/opt/umbra/lib/libkernels.so+0x24444) Run+0x24
//     #1 0xffff8a0219ab (/opt/umbra/lib/libkernels.so+0x219ab)
//     #2 0xaaaab8c312e7 (/opt/umbra/bin/umbra+0x3c12e7)
//     ...
//   objects:
//     /opt/umbra/lib/libkernels.so
//     /opt/umbra/bin/umbra build ID 9e04...
//
// The first line gives the signal and why the kernel sent it (si_code,
// signal(7)); the next, the address it reports and the program counter
// where the thread stopped; for a signal another process or the thread
// itself sent (kill, raise, abort), there is no fault address, and the
// sender's process ID takes its place. Each frame gives its address, the object
// it lies in with the offset in that object's own addresses, and the symbol and
// offset when the object exports one (umbra's own symbols are hidden). The
// offsets are what llvm-symbolizer reads, with each object's build ID to find
// the matching debug info: CONTRIBUTING.md shows the command. umbra's binaries
// carry a build ID (cmake/UmbraCompiler.cmake); an object built without one, as
// the dependencies are, is listed without. Every frame but the first is the
// call that is still running, one byte before its return address, so that it
// names the line of the call. The first frame is always the instruction the
// signal stopped at; when that code has no call frame information, as
// kernels compiled by ISPC lack, the unwinder cannot step out of it, and the
// report lists that frame alone and says its callers are unknown.
//
// Then the signal's default action runs, as if no report were installed:
// the core dump and the exit status (128 + the signal, in a shell) stay
// what they would be.
//
// The report is written only with calls that are safe in a signal handler,
// but one, dladdr, whose wait is bounded; how, and why, is in
// crash_report.cc.

#ifndef UMBRA_APPS_UMBRA_CRASH_REPORT_H_
#define UMBRA_APPS_UMBRA_CRASH_REPORT_H_

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Installs the report on every fatal signal, for the whole process, and
// gives the calling thread its alternate signal stack
// (include/umbra/core/signal_stack.h). Called once, from main, before any
// command runs. One report per process: a fault while reporting, or in
// another thread at the same time, dies with the signal's default action,
// the latter after giving the first report two seconds to finish.
//
// Fails when a handler cannot be installed; a thread without an alternate
// stack still reports every fault but a stack overflow.
std::expected<void, core::Error> InstallCrashReport();

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_CRASH_REPORT_H_
