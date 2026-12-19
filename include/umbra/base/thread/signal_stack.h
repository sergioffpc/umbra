// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file gives each thread its alternate signal stack (sigaltstack(2)).
// The kernel runs a signal handler installed with SA_ONSTACK on this second
// stack. A thread whose stack overflows has no stack left to run a handler
// on. On the alternate stack, the crash report of apps/umbra
// (apps/umbra/crash_report.h) still runs and reports the overflow.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Gives the calling thread its alternate signal stack: 64 KiB with a guard
// page below it. The stack is freed when the thread ends. A thread that
// already has one keeps it, as from a sanitizer's runtime. A thread whose
// stack cannot be mapped goes without. An overflow on that thread then dies
// unreported. After the first call on a thread, a call is cheap. So it can
// run every time a thread enters a oneTBB arena. ConfigureThread
// (thread_setup.h) calls it first on every umbra thread.
void ConfigureThreadSignalStack();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
