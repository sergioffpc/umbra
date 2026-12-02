// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every umbra thread does before anything else: the state that is the
// thread's own, which a thread does not inherit from the one that starts
// it, and which a library's thread (a oneTBB worker, say) starts without.

#ifndef UMBRA_CORE_THREAD_SETUP_H_
#define UMBRA_CORE_THREAD_SETUP_H_

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Configures the calling thread: its floating-point state, subnormals
// flushed to zero (ConfigureThreadFloatingPoint, floating_point.h), and the
// alternate signal stack a crash report runs on (ConfigureThreadSignalStack,
// signal_stack.h).
//
// Call it first on every thread that umbra starts, tests and benchmarks
// included, and on every oneTBB worker as it enters an arena of umbra's.
// Cheap after the first call on a thread; calling it again is harmless.
void ConfigureThread();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_THREAD_SETUP_H_
