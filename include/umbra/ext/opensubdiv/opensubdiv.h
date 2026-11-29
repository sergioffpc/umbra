// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenSubdiv, which refines umbra's subdivision surfaces: its
// errors and warnings go to umbra's log as the osd component.
//
// OpenSubdiv refines a mesh's cage towards its limit surface and evaluates
// that surface; the render delegate drives it in a mesh's sync. See
// src/delegate/subdivision.h. This bridge only connects OpenSubdiv's
// process-wide diagnostics to umbra's log
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#ifndef UMBRA_EXT_OPENSUBDIV_OPENSUBDIV_H_
#define UMBRA_EXT_OPENSUBDIV_OPENSUBDIV_H_

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::opensubdiv {

// Initializes OpenSubdiv for the process: routes its errors and warnings into
// umbra's log and logs its version at debug. Call it once at startup, after
// core::ConfigureLogging and before any mesh syncs, since the callbacks it
// installs are global to OpenSubdiv. It cannot fail; the result
// keeps the bridges' common signature.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::ext::opensubdiv

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_OPENSUBDIV_OPENSUBDIV_H_
