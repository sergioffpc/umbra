// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra render` is asked to render, read from its command line.
// apps/umbra/commands/render.h explains the command and its options.

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "devices.h"
#include "tev.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// What `umbra render` renders: the scene, how to load it, the frames, the
// devices of its own render node, and the display that shows the frames.
struct RenderRequest {
  // The path of the USD file to render, as given. It views argv.
  std::string_view scene;
  // The name of the RenderSettings prim from --render-settings. Empty means
  // the stage's.
  std::string settings;
  // The frames from --frames. None means the stage's.
  std::optional<coordinator::directory::FrameRange> frames;
  // The time codes between two frames, from --step, above 0.
  base::quantity::TimeCodeInterval step{1.0};
  // How many passes to render of each frame, from --to-pass, at least 1. None
  // renders every pass.
  std::optional<base::quantity::PassCount> to_pass;
  // The rectangle of the image to render, from --crop. None renders the whole
  // image (include/umbra/contract/product/crop.h).
  std::optional<contract::product::Crop> crop;
  // The devices of the own render node, from --devices, and the kind of device
  // of the whole run. DevicePick::kNone means no render node of its own.
  devices::DeviceChoice devices;
  // The tev of --display, if any.
  std::optional<umbra::TevAddress> display;
  // The root of the run directories, from --root, or kDefaultRoot. It views
  // argv or static storage.
  std::string_view root = coordinator::directory::kDefaultRoot;
  // The cluster that the coordinator node orchestrates, if any.
  ClusterOptions cluster;
};

// Whether `request` forks a render node of its own. It does, unless
// --devices=none,cpu or none,gpu.
[[nodiscard]] bool HasOwnRenderNode(const RenderRequest& request);

// Reads the scene and options of `umbra render`. Fails with
// kInvalidArgument when the command line has no scene or more than one,
// or an option is malformed.
[[nodiscard]] std::expected<RenderRequest, base::core::Error> ParseRender(
    const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
