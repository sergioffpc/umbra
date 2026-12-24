// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The crash report: what umbra writes on stderr when a mistake in the program
// ends it.
//
// The problem. When a thread does something that it may not, such as reading
// memory that is not there, the kernel stops it and sends it a signal
// (include/umbra/base/thread/signal_stack.h). Such a signal is fatal: it ends
// the process. The shell then says little, such as "Illegal instruction (core
// dumped)". The core dump is a file with the memory of the process, for a
// debugger to read. A developer rarely gets it: when umbra runs in a
// container, it is usually out of reach.
//
// The solution. umbra has a function of its own for the fatal signals, a
// signal handler. Before the process ends, the handler writes which signal it
// was, where it struck, and which calls led there:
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
// The fatal signals. There are five:
//
//   SIGSEGV  an access to memory that the thread may not touch
//   SIGBUS   an access to memory that the hardware cannot serve
//   SIGILL   an instruction that the CPU does not know, or may not run
//   SIGFPE   an error of arithmetic, such as an integer divided by zero
//   SIGABRT  the program ended itself with abort(), as a broken invariant does
//            (include/umbra/base/core/safety.h)
//
// The lines of the report:
//
// - The first line gives the signal and the reason for it, from the signal's
//   si_code (sigaction(2)).
// - The second line gives the fault address, the address that the thread could
//   not use, and the program counter, pc, the address of the instruction where
//   the thread stopped. A signal that a process sent has no fault address, such
//   as one from kill, raise or abort. The process ID of the sender takes its
//   place.
// - The third line gives umbra's version, its build type and its CPU.
// - The frames and the objects follow. A frame is one call that was still
//   running, and an object is a file of code. stack_trace.h says how to read
//   both. The thread stacks of thread_stacks.h share that format.
//
// The end. After the report, the signal does what it does to a program with no
// handler. So the core dump and the exit status stay what they would be. In a
// shell, the exit status is 128 plus the signal's number.
//
// A report that hangs. A handler may only use calls that never wait for the
// thread it stopped. The report keeps to them, except for the few that
// stack_trace.h lists. Those may wait for another thread. So a watchdog, a
// timer of ten seconds, ends a process whose report hangs. It cannot when the
// timer's signal lands on the reporting thread itself. crash_report.cc says
// why.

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
// - If the reporting thread itself crashes, the process ends at once, with the
//   default action of the new signal.
// - If another thread crashes meanwhile, it gives the first report two seconds
//   to finish. Then it ends the process with the default action of its own
//   signal.
//
// Fails when a handler cannot be installed. A thread without an alternate
// stack still reports every fault except a stack overflow.
std::expected<void, base::core::Error> InstallCrashReport();

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
