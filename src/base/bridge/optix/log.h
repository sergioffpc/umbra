// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OptiX bridge's log, private to the bridge. It logs through the
// function SetLog was handed, if any. The bridge logs here what it cannot
// return: a context's messages and what the compiler writes.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log_hook.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// The bridge's one log hook, which SetLog sets. The whole process has one
// hook, shared by every device.
[[nodiscard]] diagnostic::LogHook& Logging();

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
