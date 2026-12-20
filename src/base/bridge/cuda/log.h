// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CUDA bridge's log, private to the bridge. It logs through the
// function SetLog was handed, if any. The bridge logs here what it cannot
// return, such as a release that fails in a destructor.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log_hook.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// The bridge's one log hook, which SetLog sets. The whole process has one
// hook, shared by every device.
[[nodiscard]] diagnostic::LogHook& Logging();

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
