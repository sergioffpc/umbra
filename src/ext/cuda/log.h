// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge's log: through the function SetLog was handed, if any. Private
// to the CUDA bridge, for what it cannot return, such as a release that
// fails in a destructor.

#pragma once

#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::cuda {

// The bridge's one log hook, which SetLog sets: one per process, shared by
// every device.
[[nodiscard]] core::LogHook& Logging();

}  // namespace umbra::ext::cuda

UMBRA_ASSUME_NONNULL_END
