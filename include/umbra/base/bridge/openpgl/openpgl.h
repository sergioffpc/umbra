// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Open PGL, Intel's Open Path Guiding Library. It learns from
// which directions light reaches each part of a scene, and so tells a path
// tracer where to send its bounces. What it learns is a guiding field, which
// include/umbra/render/backend/guiding/guiding_field.h explains.
// include/umbra/base/bridge/openpgl/field.h trains it, and
// include/umbra/base/bridge/openpgl/distribution.h reads it with Open PGL's
// own code.
//
// What the bridge adds. Open PGL is a C library. It hands out objects that
// someone has to release, and prints its errors to the standard output, where
// umbra writes its own results. The bridge owns the objects, and checks every
// case that Open PGL would print about before it calls Open PGL. It returns
// those cases as umbra's errors. This file sets the library up.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::openpgl {

// Initializes Open PGL for the process: it logs Open PGL's version at debug.
// Call it once at startup, after diagnostic::SetLogSink. Open PGL needs no
// setup of its own, so it cannot fail. The result keeps the signature that
// every bridge's Initialize shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::openpgl

UMBRA_ASSUME_NONNULL_END
