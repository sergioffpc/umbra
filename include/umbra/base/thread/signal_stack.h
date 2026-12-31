// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The second stack that each umbra thread has, so that a crash can be reported
// even when the thread has used up its first. This file owns what an alternate
// signal stack is.
//
// Stacks. Each thread has a stack: a block of memory that holds the local
// variables of every function the thread is in. Each call takes some more of
// it, and each return gives it back. The block has a fixed size. If functions
// call each other too deeply, the stack runs out. That is a stack overflow.
//
// Signals. When a thread touches memory that it may not, as at the end of its
// stack, the kernel stops it and sends it a signal. umbra has a function for
// the signals of a crash, a signal handler. It writes the crash report, which
// says where the thread was (apps/umbra/crash_report.h).
//
// The problem. A handler is a function, so it needs stack too, and the kernel
// normally runs it on the stack of the thread that crashed. After a stack
// overflow that stack has no room left. The handler cannot start, and the
// process ends with no report.
//
// The solution. Each thread has a second stack, which nothing uses until a
// signal arrives: the alternate signal stack. The kernel runs the crash
// report's handler there:
//
//    the thread's own stack        the alternate signal stack
//   ┌───────────────────────┐      ┌───────────────────────┐
//   │ main                  │      │ crash report          │
//   │ a function            │      │   │                   │
//   │ a function it calls   │      │   ▼ grows down        │
//   │ ...                   │      │                       │
//   │ no room left          │      │                       │
//   ├───────────────────────┤      ├───────────────────────┤
//   │ guard: may not be     │      │ guard: may not be     │
//   │ touched               │      │ touched               │
//   └───────────────────────┘      └───────────────────────┘
//
// A stack grows down, toward lower addresses. Below each lies a guard page, a
// piece of memory that no code may touch. It turns an overflow into a signal at
// once, instead of letting the thread write over whatever lies below.
//
// Two conditions. The kernel has to know the stack, and the handler has to ask
// for it. sigaltstack(2) tells the kernel of one thread's stack, so every
// thread calls it for itself. The handler asks with the flag SA_ONSTACK, when
// the crash report installs it.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Gives the calling thread its alternate signal stack: 64 KiB with a guard
// page below it. The stack is freed when the thread ends.
//
// - A thread that already has such a stack keeps it. A sanitizer, for one,
//   gives each thread its own.
// - A thread goes without when the system has no memory for the stack. If its
//   own stack then overflows, the process ends without a crash report.
//
// ConfigureThread (thread_setup.h) calls it on every umbra thread. Only the
// first call on a thread does anything. The later ones are cheap, so a thread
// may call it each time it takes up work.
void ConfigureThreadSignalStack();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
