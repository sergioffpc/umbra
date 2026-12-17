// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenSubdiv, the library that refines a mesh toward its
// limit surface. The bridge sends OpenSubdiv's errors and warnings to
// umbra's log as the osd component.
//
// OpenSubdiv refines a mesh's cage toward its limit surface, and evaluates
// that surface. The render delegate drives OpenSubdiv in a mesh's sync. See
// src/delegate/subdivision.h. This bridge only connects OpenSubdiv's
// process-wide diagnostics to umbra's log
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::opensubdiv {

// Initializes OpenSubdiv for the process. It routes OpenSubdiv's errors and
// warnings into umbra's log, and logs its version at debug. The callbacks it
// installs are global to OpenSubdiv. So call it once at startup, after
// core::SetLogSink and before any mesh syncs. It cannot fail. The result
// keeps the signature that every bridge's Initialize shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::ext::opensubdiv

UMBRA_ASSUME_NONNULL_END
