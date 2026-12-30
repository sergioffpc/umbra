// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run's plan is read from the scene's layers and its run directory, and
// how --dry-run prints it instead. apps/umbra/commands/run_plan.h says what a
// plan is for.

#include "commands/run_plan.h"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "commands/command.h"
#include "commands/render_request.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/crop.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/products.h"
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
  // The run directory, in the settings' directory, named after the frames and
  // the crop.
  std::filesystem::path directory;
  // The name of the run's render settings prim, such as "final".
  std::string settings;
  // The path of the run's render settings prim, such as "/Render/final".
  std::string settings_path;
  // The frames the run renders.
  coordinator::directory::Frames frames;
};

// The stage's range of time codes `codes`, as the frames of a run take a range.
std::optional<coordinator::directory::FrameRange> StageRange(
    const std::optional<render::frontend::session::TimeCodes>& codes) {
  if (!codes.has_value()) {
    return std::nullopt;
  }
  return coordinator::directory::FrameRange{
      .start = codes->start,
      .end = codes->end,
  };
}

// The run directory of the run of `request` with the settings named
// `settings`, over `frames`, with its crop.
std::filesystem::path RunDirectoryOf(
    const RenderRequest& request, std::string_view settings,
    const coordinator::directory::Frames& frames) {
  const std::optional<coordinator::directory::FrameRange> range =
      frames.range();
  return coordinator::directory::RunDirectory(
      request.root, request.scene, settings,
      range.has_value() ? std::optional(coordinator::directory::RunFrames{
                              .first = range->start,
                              .last = range->end,
                              .step = frames.step(),
                          })
                        : std::nullopt,
      request.crop);
}

// Checks the --crop of `request`, if it has one, against the settings at
// `settings_path` at each of `frames`: the crop has to leave a pixel to some
// product of each frame. The settings are read as a plan is, without the
// payloads. On failure, reports the error and returns the exit status: a usage
// error when the crop leaves no product a pixel, a failure when the scene
// cannot be read.
std::expected<void, int> CheckCropOption(
    const RenderRequest& request, std::string_view settings_path,
    const coordinator::directory::Frames& frames) {
  if (!request.crop.has_value()) {
    return {};
  }
  const std::vector<std::optional<base::quantity::TimeCode>> time_codes =
      TimeCodesOf(frames);
  const auto read = render::frontend::session::ReadPlannedSettings(
      request.scene, settings_path, time_codes);
  if (!read.has_value()) {
    return std::unexpected(Failure(read.error()));
  }
  for (std::size_t frame = 0; frame < read->size(); ++frame) {
    if (auto checked =
            coordinator::run::CheckCrop(read->at(frame), request.scene,
                                        time_codes.at(frame), *request.crop);
        !checked.has_value()) {
      return std::unexpected(UsageError(checked.error()));
    }
  }
  return {};
}

// The run of `request`. ResolveRun reads the scene's render settings, the
// products' names and the time codes from the scene's layers, without
// their payloads. It works out the frames, and names the run directory,
// which it does not look at. On failure, ResolveRun reports the error and
// returns the exit status:
// - a usage error when the name or the stage chooses no single
//   RenderSettings prim;
// - a usage error when the file of a product leads out of the run directory;
// - a usage error when two frames of the run give a product the same file
//   name, as when the name has no frame token;
// - a usage error when the crop leaves no product a pixel (CheckCropOption);
// - a failure when the scene cannot be read, or the frames are invalid.
std::expected<ResolvedRun, int> ResolveRun(const RenderRequest& request) {
  auto read = ReadScenePlan(request.scene, request.settings);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto frames = coordinator::directory::FramesOf(
      request.frames, StageRange(read->time_codes), request.step);
  if (!frames.has_value()) {
    return std::unexpected(Failure(frames.error()));
  }
  if (auto checked = coordinator::directory::CheckProductFiles(read->products)
                         .and_then([&] {
                           return coordinator::directory::CheckFrameTokens(
                               read->products, request.scene,
                               TimeCodesOf(*frames));
                         });
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  if (auto cropped = CheckCropOption(request, read->settings_path, *frames);
      !cropped.has_value()) {
    return std::unexpected(cropped.error());
  }
  return ResolvedRun{
      .settings_directory = coordinator::directory::SettingsDirectory(
          request.root, request.scene, read->settings),
      .directory = RunDirectoryOf(request, read->settings, *frames),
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

// The kind of device of the first of `checkpoints`, those of one run, that can
// be read and says it. Every checkpoint of a run has the same kind. None when
// no checkpoint gives it.
std::optional<contract::metric::DeviceKind> KindOf(
    const std::vector<std::filesystem::path>& checkpoints) {
  for (const std::filesystem::path& file : checkpoints) {
    const auto kind = coordinator::checkpoint::ReadCheckpointKind(file.string())
                          .value_or(std::nullopt);
    if (kind.has_value()) {
      return kind;
    }
  }
  return std::nullopt;
}

// The kind of device of each run directory in `settings`, a settings'
// directory, that holds a checkpoint: "cpu" or "gpu" by the run directory's
// name, such as "1-24". The kind is null when no checkpoint there can be read
// or says it. Then the run that resumes there says why. Empty when `settings`
// does not exist. Fails when `settings` cannot be read.
std::expected<base::bridge::json::Object, Error> CheckpointKinds(
    const std::filesystem::path& settings) {
  const auto runs = coordinator::directory::RunsIn(settings);
  if (!runs.has_value()) {
    return std::unexpected(runs.error());
  }
  base::bridge::json::Object kinds;
  for (const coordinator::directory::FoundRun& run : *runs) {
    if (run.checkpoints.empty()) {
      continue;
    }
    const auto kind = KindOf(run.checkpoints);
    kinds.push_back({
        .name = run.directory.filename().string(),
        .value = kind.has_value()
                     ? base::bridge::json::Value(
                           std::string(contract::metric::DeviceKindName(*kind)))
                     : base::bridge::json::Value(nullptr),
    });
  }
  return kinds;
}

// `directory` as an absolute, normal path, or as it is when the working
// directory cannot be read.
std::string AbsoluteOrAsIs(const std::filesystem::path& directory) {
  std::error_code error;
  const std::filesystem::path absolute =
      std::filesystem::absolute(directory, error);
  return (error ? directory : absolute).lexically_normal().string();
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
// - the run directory, as an absolute path, which ends in the crop's suffix
//   when the run has one;
// - the crop, as --crop gives it, or null;
// - the time codes the run would render, with null for the default time;
// - `checkpoints`, as CheckpointKinds gives them.
base::bridge::json::Value DryRunLine(const RenderRequest& request,
                                     const ResolvedRun& run,
                                     base::bridge::json::Object checkpoints) {
  base::bridge::json::Array frames;
  for (const std::optional<base::quantity::TimeCode> time_code :
       TimeCodesOf(run.frames)) {
    // The line holds each time code as its number.
    frames.push_back(time_code.has_value()
                         ? base::bridge::json::Value(time_code->Value())
                         : base::bridge::json::Value(nullptr));
  }
  std::string scene = std::filesystem::path(request.scene).stem().string();
  base::core::Build build = base::core::ThisBuild();
  return base::bridge::json::Object{
      {.name = "version", .value = std::move(build.version)},
      {.name = "commit", .value = std::move(build.commit)},
      {.name = "scene", .value = std::move(scene)},
      {.name = "settings", .value = run.settings},
      {.name = "directory", .value = AbsoluteOrAsIs(run.settings_directory)},
      {.name = "run_directory", .value = AbsoluteOrAsIs(run.directory)},
      {
          .name = "crop",
          .value = request.crop.has_value()
                       ? base::bridge::json::Value(
                             contract::product::CropText(*request.crop))
                       : base::bridge::json::Value(nullptr),
      },
      {.name = "frames", .value = std::move(frames)},
      {.name = "checkpoints", .value = std::move(checkpoints)},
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
    const coordinator::directory::Frames& frames) {
  std::vector<std::optional<base::quantity::TimeCode>> time_codes;
  time_codes.reserve(frames.count().Value());
  for (base::quantity::FrameIndex index; index.Value() < frames.count().Value();
       ++index) {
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
  auto checkpoints = CheckpointKinds(run->settings_directory);
  if (!checkpoints.has_value()) {
    return Failure(checkpoints.error());
  }
  const auto line = base::bridge::json::Serialize(
      DryRunLine(request, *run, *std::move(checkpoints)));
  if (!line.has_value()) {
    return Failure(line.error());
  }
  std::print(stdout, "{}\n", *line);
  return kExitSuccess;
}

}  // namespace umbra::commands
