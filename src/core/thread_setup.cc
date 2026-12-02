// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Configures the calling thread, as include/umbra/core/thread_setup.h
// describes: its floating point first, then its alternate signal stack.

#include "umbra/core/thread_setup.h"

#include "umbra/core/floating_point.h"
#include "umbra/core/signal_stack.h"

namespace umbra::core {

void ConfigureThread() {
  ConfigureThreadFloatingPoint();
  ConfigureThreadSignalStack();
}

}  // namespace umbra::core
