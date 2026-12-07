// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge's log: through the function SetLog was handed, if any. Private
// to the OptiX bridge, for what it cannot return: a context's messages and
// what the compiler writes.

#ifndef UMBRA_EXT_OPTIX_LOG_H_
#define UMBRA_EXT_OPTIX_LOG_H_

#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::optix {

// The bridge's one log hook, which SetLog sets: one per process, shared by
// every device.
[[nodiscard]] core::LogHook& Logging();

}  // namespace umbra::ext::optix

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_OPTIX_LOG_H_
