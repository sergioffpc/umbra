// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run's plan is read from the scene's layers and its run directory, and
// how --dry-run prints it instead. apps/umbra/commands/run_plan.h says what a
// plan is for.

#include "commands/run_plan.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "commands/command.h"
#include "commands/render_request.h"
#include "frames.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// What a run of a request renders, as its plan resolves it from the
// scene's layers before anything is created: its frames and where they go.
struct ResolvedRun {
  // The settings' directory, <root>/<scene>/<settings>. It is the parent
  // of the run directories of the scene's render settings.
  std::filesystem::path settings_directory;
  // The run directory, in the settings' directory, named after the frames.
  std::filesystem::path directory;
  // The name of the run's render settings prim, such as "final".
  std::string settings;
  // The path of the run's render settings prim, such as "/Render/final".
  std::string settings_path;
  // The frames the run renders.
  umbra::Frames frames;
};

// The run of `request`. ResolveRun reads the scene's render settings, the
// products' names and the time codes from the scene's layers, without
// their payloads. It works out the frames, and names the run directory,
// which it does not look at. On failure, ResolveRun reports the error and
// returns the exit status:
// - a usage error when the name or the stage chooses no single
//   RenderSettings prim;
// - a usage error when the run renders several frames, and a product's
//   name has no frame token;
// - a failure when the scene cannot be read, or the frames are invalid.
std::expected<ResolvedRun, int> ResolveRun(const RenderRequest& request) {
  auto read = ReadScenePlan(request.scene, request.settings);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto frames = umbra::FramesOf(request.frames, read->time_codes, request.step);
  if (!frames.has_value()) {
    return std::unexpected(Failure(frames.error()));
  }
  // The check asks only whether the run has several frames, so a count
  // beyond 32 bits is clamped.
  const base::quantity::FrameCount count(
      static_cast<std::uint32_t>(std::min<std::uint64_t>(
          frames->count(), std::numeric_limits<std::uint32_t>::max())));
  if (auto checked =
          coordinator::directory::CheckFrameTokens(read->products, count);
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  const std::optional<umbra::FrameRange> range = frames->range();
  return ResolvedRun{
      .settings_directory = coordinator::directory::SettingsDirectory(
          request.root, request.scene, read->settings),
      .directory = coordinator::directory::RunDirectory(
          request.root, request.scene, read->settings,
          range.has_value() ? std::optional(coordinator::directory::RunFrames{
                                  .first = range->start,
                                  .last = range->end,
                                  .step = frames->step(),
                              })
                            : std::nullopt),
      .settings = std::move(read->settings),
      .settings_path = std::move(read->settings_path),
      .frames = *frames,
  };
}

// The file `scene`, as an absolute, normal path. Fails with kUnavailable
// when the working directory cannot be read, such as when it is removed.
std::expected<std::string, Error> AbsoluteScene(std::string_view scene) {
  std::error_code error;
  const std::filesystem::path absolute =
      std::filesystem::absolute(scene, error);
  if (error) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot resolve the scene '{}': {}", scene,
                          error.message())));
  }
  return absolute.lexically_normal().string();
}

// The line that `umbra render --dry-run` prints for `run` of `request`.
// The README documents it. penumbra reads it, from its own release alone,
// and refuses a line of another build than its own. So the line carries no
// schema (docs/adr/0057-the-protocol-has-no-version-of-its-own.md). It
// holds:
// - umbra's version, and the commit it is built from, in full;
// - the scene's name;
// - the settings' name;
// - the settings' directory, as an absolute path;
// - the time codes the run would render, with null for the default time.
base::bridge::json::Value DryRunLine(const RenderRequest& request,
                                     const ResolvedRun& run) {
  base::bridge::json::Array frames;
  for (const std::optional<base::quantity::TimeCode> time_code :
       TimeCodesOf(run.frames)) {
    // The line holds each time code as its number.
    frames.push_back(time_code.has_value()
                         ? base::bridge::json::Value(time_code->Value())
                         : base::bridge::json::Value(nullptr));
  }
  std::error_code error;
  std::filesystem::path directory =
      std::filesystem::absolute(run.settings_directory, error);
  if (error) {
    directory = run.settings_directory;
  }
  std::string scene = std::filesystem::path(request.scene).stem().string();
  base::core::Build build = base::core::ThisBuild();
  return base::bridge::json::Object{
      {.name = "version", .value = std::move(build.version)},
      {.name = "commit", .value = std::move(build.commit)},
      {.name = "scene", .value = std::move(scene)},
      {.name = "settings", .value = run.settings},
      {.name = "directory", .value = directory.lexically_normal().string()},
      {.name = "frames", .value = std::move(frames)},
  };
}

}  // namespace

std::expected<RunPlan, int> PlanRun(const RenderRequest& request) {
  auto run = ResolveRun(request);
  if (!run.has_value()) {
    return std::unexpected(run.error());
  }
  auto scene = AbsoluteScene(request.scene);
  if (!scene.has_value()) {
    return std::unexpected(Failure(scene.error()));
  }
  const auto state =
      coordinator::directory::ClassifyRunDirectory(run->directory);
  if (!state.has_value()) {
    return std::unexpected(state.error().code() == ErrorCode::kInvalidArgument
                               ? UsageError(state.error())
                               : Failure(state.error()));
  }
  return RunPlan{
      .directory = run->directory.string(),
      .start = *state == coordinator::directory::RunDirectoryState::kResumable
                   ? coordinator::run::RunStart::kResume
                   : coordinator::run::RunStart::kNew,
      .frames = run->frames,
      .settings_path = std::move(run->settings_path),
      .scene = *std::move(scene),
  };
}

std::vector<std::optional<base::quantity::TimeCode>> TimeCodesOf(
    const umbra::Frames& frames) {
  std::vector<std::optional<base::quantity::TimeCode>> time_codes;
  time_codes.reserve(frames.count());
  for (std::uint64_t index = 0; index < frames.count(); ++index) {
    time_codes.push_back(frames.At(index));
  }
  return time_codes;
}

int DryRun(const RenderRequest& request) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto run = ResolveRun(request);
  if (!run.has_value()) {
    return kExitUsage;
  }
  const auto line = base::bridge::json::Serialize(DryRunLine(request, *run));
  if (!line.has_value()) {
    return Failure(line.error());
  }
  std::print(stdout, "{}\n", *line);
  return kExitSuccess;
}

}  // namespace umbra::commands
