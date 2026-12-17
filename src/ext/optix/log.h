// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OptiX bridge's log, private to the bridge. It logs through the
// function SetLog was handed, if any. The bridge logs here what it cannot
// return: a context's messages and what the compiler writes.

#pragma once

#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::optix {

// The bridge's one log hook, which SetLog sets. The whole process has one
// hook, shared by every device.
[[nodiscard]] core::LogHook& Logging();

}  // namespace umbra::ext::optix

UMBRA_ASSUME_NONNULL_END
