// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenSubdiv, the library that computes smooth surfaces. The
// bridge sends OpenSubdiv's errors and warnings to umbra's log, as the osd
// component.
//
// What OpenSubdiv does. An artist can model a smooth shape as a coarse mesh,
// the cage. Splitting its faces again and again, by fixed rules, leads to one
// smooth surface, the limit surface. OpenSubdiv splits the cage, and computes
// points of the limit surface. See
// include/umbra/render/frontend/subdivision/subdivision.h for how, and for the
// part of umbra that calls OpenSubdiv.
//
// What the bridge adds. OpenSubdiv reports its errors through two callbacks
// that the whole process shares. The bridge installs umbra's own there. The
// render delegate calls the rest of OpenSubdiv directly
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
