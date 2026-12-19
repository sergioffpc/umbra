// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The driver's OptiX runtime, which the bridge loads. OptiX's host API
// lives in the display driver (libnvoptix.so.1), not in the SDK. The SDK's
// headers only declare a function table, which loading fills. Part of the
// OptiX bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// Loads the driver's OptiX runtime, once per process. Every later call
// returns what the first call returned. Fails, saying why, when the driver
// has no OptiX runtime, or one too old for the headers umbra is built with.
[[nodiscard]] Result<void> Initialize();

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
