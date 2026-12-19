// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenUSD. It initializes OpenUSD for the process and routes
// OpenUSD's diagnostics into umbra's log, as the usd component. It opens
// stages for the render delegate (include/umbra/base/bridge/usd/stage.h) and
// for the coordinator node (include/umbra/base/bridge/usd/scene.h).

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// Initializes OpenUSD for the process. It does four things:
//
// - routes OpenUSD's errors, warnings and status messages into umbra's log;
// - sends OpenUSD's TF_DEBUG output to stderr;
// - loads the plugin registry;
// - logs the plugin count, the thread count and OpenUSD's version at debug.
//
// Call it once at startup, after diagnostic::SetLogSink. Fails with
// kUnavailable when loading the plugins throws, or when no plugin reads .usda
// files. The second means that OpenUSD's plugins are not next to its libraries.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
