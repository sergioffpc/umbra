// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenUSD, the library and the file format in which every scene
// comes to umbra. A scene in OpenUSD is a tree of prims. A prim is one thing of
// the scene, such as a mesh, a light, a camera, or a group of other prims.
//
// What the bridge adds. OpenUSD prints its messages itself, and may throw. The
// bridge sends the messages to umbra's log, as the usd component, and returns
// failures as errors. It has four parts:
// - this file sets OpenUSD up for the process;
// - include/umbra/base/bridge/usd/stage.h opens a scene for the render
//   delegate;
// - include/umbra/base/bridge/usd/render_settings.h reads what a scene asks a
//   render for: its images, their size and their camera;
// - include/umbra/base/bridge/usd/scene.h does both for the coordinator node,
//   which cannot include OpenUSD's headers.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// Initializes OpenUSD for the process. It does four things:
//
// - routes OpenUSD's errors, warnings and status messages into umbra's log;
// - sends the output of TF_DEBUG, OpenUSD's own switch for debugging, to
//   stderr;
// - loads the registry of OpenUSD's plugins, which read each kind of file;
// - logs the plugin count, the thread count and OpenUSD's version at debug.
//
// Call it once at startup, after diagnostic::SetLogSink. Fails with
// kUnavailable when loading the plugins throws, or when no plugin reads .usda
// files. The second means that OpenUSD's plugins are not next to its libraries.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
