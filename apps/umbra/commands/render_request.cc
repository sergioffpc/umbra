// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra render` reads and checks its options, before anything starts. This
// code runs before the fork. So nothing here may start a thread or initialize a
// library. apps/umbra/commands/render.cc explains why.

#include "commands/render_request.h"

#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "command_line.h"
#include "commands/command.h"
#include "devices.h"
#include "tev.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/crop.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using coordinator::directory::kDefaultRoot;

// The tev of `render`'s --display, if it has one.
std::expected<std::optional<umbra::TevAddress>, Error> DisplayOf(
    const cli::ParsedCommand& render) {
  if (render.Count("display") == 0) {
    return std::nullopt;
  }
  return umbra::ParseDisplay(render.Value("display"));
}

// Reads the --frames and --step of `render` into `request`. Fails when
// either is malformed, or they give more frames than one process renders.
std::expected<void, Error> ParseFrameOptions(const cli::ParsedCommand& render,
                                             RenderRequest& request) {
  if (render.Count("frames") > 0) {
    const auto frames =
        coordinator::directory::ParseFrames(render.Value("frames"));
    if (!frames.has_value()) {
      return std::unexpected(frames.error());
    }
    request.frames = *frames;
  }
  if (render.Count("step") > 0) {
    const auto step = coordinator::directory::ParseStep(render.Value("step"));
    if (!step.has_value()) {
      return std::unexpected(step.error());
    }
    request.step = *step;
  }
  // A requested range is checked now, so too many frames is a usage error.
  // The stage's range is known only once the scene is open.
  if (!request.frames.has_value()) {
    return {};
  }
  return coordinator::directory::Frames::Of(*request.frames, request.step)
      .transform([](const coordinator::directory::Frames&) {});
}

// Reads the --to-pass of `render` into `request`, if it has one. Fails unless
// it is a whole number from 1 on.
std::expected<void, Error> ParseToPass(const cli::ParsedCommand& render,
                                       RenderRequest& request) {
  if (render.Count("to-pass") == 0) {
    return {};
  }
  const std::string_view text = render.Value("to-pass");
  std::uint32_t passes = 0;
  const char* const end = std::to_address(text.end());
  const auto read = std::from_chars(std::to_address(text.begin()), end, passes);
  if (read.ec != std::errc() || read.ptr != end || passes == 0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("invalid pass '{}': --to-pass needs a whole number, "
                          "1 or more",
                          text)));
  }
  request.to_pass = base::quantity::PassCount(passes);
  return {};
}

// Reads the --crop of `render` into `request`, if it has one. Fails as
// contract::product::ParseCrop does, with the option named.
std::expected<void, Error> ParseCropOption(const cli::ParsedCommand& render,
                                           RenderRequest& request) {
  if (render.Count("crop") == 0) {
    return {};
  }
  auto crop = contract::product::ParseCrop(render.Value("crop"));
  if (!crop.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("render: --crop: {}", crop.error().message())));
  }
  request.crop = *crop;
  return {};
}

// Checks the root of the run directories of `request`. Fails when the
// root is empty.
std::expected<void, Error> CheckRoot(const RenderRequest& request) {
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "render: --root needs a directory"));
  }
  return {};
}

// Checks the --devices of `request` against its --cluster. Without
// devices of its own, the coordinator node renders only with the render nodes
// that join it. Those render nodes need a cluster to find the coordinator node.
// Fails when --devices=none,<kind> comes without --cluster.
std::expected<void, Error> ParseRenderNodeOptions(
    const RenderRequest& request) {
  if (!HasOwnRenderNode(request) && !request.cluster.cluster.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("render: --devices=none,{} needs --cluster: without "
                    "devices of its own, the coordinator node renders only "
                    "with render nodes that join it",
                    contract::metric::DeviceKindName(request.devices.kind))));
  }
  return {};
}

}  // namespace

bool HasOwnRenderNode(const RenderRequest& request) {
  return request.devices.pick != devices::DevicePick::kNone;
}

std::expected<RenderRequest, Error> ParseRender(
    const cli::ParsedCommand& render) {
  const auto scene = SceneOf(render);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  auto display = DisplayOf(render);
  if (!display.has_value()) {
    return std::unexpected(display.error());
  }
  const auto cluster = ParseClusterOptions(render);
  if (!cluster.has_value()) {
    return std::unexpected(cluster.error());
  }
  auto devices = devices::ParseDevices(render.Value("devices"));
  if (!devices.has_value()) {
    return std::unexpected(devices.error());
  }
  RenderRequest request{
      .scene = *scene,
      .settings = std::string(render.Value("render-settings")),
      .frames = std::nullopt,
      .step = base::quantity::TimeCodeInterval(1.0),
      .to_pass = std::nullopt,
      .crop = std::nullopt,
      .devices = *std::move(devices),
      .display = std::move(*display),
      .root = render.Count("root") > 0 ? render.Value("root") : kDefaultRoot,
      .cluster = *cluster,
  };
  const auto parsed =
      CheckRoot(request)
          .and_then([&] { return ParseFrameOptions(render, request); })
          .and_then([&] { return ParseToPass(render, request); })
          .and_then([&] { return ParseCropOption(render, request); })
          .and_then([&] { return ParseRenderNodeOptions(request); });
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return request;
}

}  // namespace umbra::commands
