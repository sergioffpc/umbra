// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra render` is asked to render, as its command line says it.
// See apps/umbra/commands/render.h for the command and its options.

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "frames.h"
#include "tev.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/resume/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// What `umbra render` renders: its scene, how to load it, its frames, the
// devices of its render node, and the display it shows them on.
struct RenderRequest {
  // The path of the USD file to render, as given; viewing argv.
  std::string_view scene;
  // The RenderSettings prim of --settings, or empty for the stage's.
  std::string settings;
  // The frames of --frames, or none for the stage's.
  std::optional<umbra::FrameRange> frames;
  // The time codes between two frames, of --step: above 0.
  double step = 1.0;
  // The devices of --devices, for its render node, "all" or empty for all
  // of them; "none" for no render node of its own.
  std::string_view devices;
  // The tev of --display, if any.
  std::optional<umbra::TevAddress> display;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = resume::kDefaultRoot;
  // The cluster it coordinates, if any.
  ClusterOptions cluster;
};

// Whether `request` forks a render node of its own: unless --devices=none.
[[nodiscard]] bool HasOwnRenderNode(const RenderRequest& request);

// The scene and options of `umbra render`: exactly one scene.
[[nodiscard]] std::expected<RenderRequest, core::Error> ParseRender(
    const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
