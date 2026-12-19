// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenSubdiv, the library that refines a mesh toward its
// limit surface. The bridge sends OpenSubdiv's errors and warnings to
// umbra's log as the osd component.
//
// OpenSubdiv refines a mesh's cage toward its limit surface, and evaluates
// that surface. The render delegate drives OpenSubdiv in a mesh's sync. See
// include/umbra/render/frontend/subdivision/subdivision.h. This bridge only
// connects OpenSubdiv's process-wide diagnostics to umbra's log
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::opensubdiv {

// Initializes OpenSubdiv for the process. It routes OpenSubdiv's errors and
// warnings into umbra's log, and logs its version at debug. The callbacks it
// installs are global to OpenSubdiv. So call it once at startup, after
// diagnostic::SetLogSink and before any mesh syncs. It cannot fail. The result
// keeps the signature that every bridge's Initialize shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::opensubdiv

UMBRA_ASSUME_NONNULL_END
