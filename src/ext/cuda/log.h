// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CUDA bridge's log, private to the bridge. It logs through the
// function SetLog was handed, if any. The bridge logs here what it cannot
// return, such as a release that fails in a destructor.

#pragma once

#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::cuda {

// The bridge's one log hook, which SetLog sets. The whole process has one
// hook, shared by every device.
[[nodiscard]] core::LogHook& Logging();

}  // namespace umbra::ext::cuda

UMBRA_ASSUME_NONNULL_END
