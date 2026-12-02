// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Each thread's alternate signal stack (sigaltstack(2)): a second stack the
// kernel runs a signal handler installed with SA_ONSTACK on. A thread whose
// stack overflows has no stack left to run a handler on; on this one, the
// crash report of apps/umbra (apps/umbra/crash_report.h) still runs and
// reports the overflow.

#ifndef UMBRA_CORE_SIGNAL_STACK_H_
#define UMBRA_CORE_SIGNAL_STACK_H_

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Gives the calling thread its alternate signal stack, 64 KiB with a guard
// page below it, freed when the thread ends. A thread that already has one,
// from a sanitizer's runtime say, keeps it; one whose stack cannot be
// mapped goes without, and an overflow on it then dies unreported. Cheap
// after the first call on a thread, so it can run every time a thread
// enters a oneTBB arena; ConfigureThread (thread_setup.h) calls it first on
// every umbra thread.
void ConfigureThreadSignalStack();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_SIGNAL_STACK_H_
