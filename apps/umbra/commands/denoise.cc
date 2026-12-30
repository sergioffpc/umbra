// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra denoise` plans and denoises its frames. See
// apps/umbra/commands/denoise.h for the steps.

#include "commands/denoise.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/diagnostic/word_list.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/denoise/denoise.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/denoise/denoise_stats.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using base::quantity::FrameCount;

// What `umbra denoise` denoises: the runs of its scene, and how.
struct DenoiseRequest {
  // The path of the USD file the run rendered, as given. It views argv.
  std::string_view scene;
  // The name of the RenderSettings prim from --render-settings. Empty means
  // the stage's. It views argv.
  std::string_view settings;
  // The root of the run directories, from --root, or kDefaultRoot. It views
  // argv or static storage.
  std::string_view root = coordinator::directory::kDefaultRoot;
  // The time codes of --frames. None for every frame.
  std::optional<coordinator::directory::FrameRange> frames;
  // The productNames of --exclude-product. They view argv.
  std::vector<std::string_view> excluded;
  // What --overwrite says.
  denoise::Overwrite overwrite = denoise::Overwrite::kSkip;
};

// Reads the scene and options of `umbra denoise`. Fails with kInvalidArgument
// when there is not exactly one scene, --root or --exclude-product is empty, or
// --frames is malformed.
std::expected<DenoiseRequest, Error> ParseDenoise(
    const cli::ParsedCommand& command) {
  const auto scene = SceneOf(command);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  DenoiseRequest request{
      .scene = *scene,
      .settings = command.Value("render-settings"),
      .root = command.Count("root") > 0 ? command.Value("root")
                                        : coordinator::directory::kDefaultRoot,
      .frames = std::nullopt,
      .excluded = command.Values("exclude-product"),
      .overwrite = command.Count("overwrite") > 0
                       ? denoise::Overwrite::kDenoiseAgain
                       : denoise::Overwrite::kSkip,
  };
  if (request.root.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "denoise: --root needs a directory"));
  }
  if (std::ranges::contains(request.excluded, std::string_view())) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "denoise: --exclude-product needs a "
                                 "productName"));
  }
  if (command.Count("frames") > 0) {
    auto frames = coordinator::directory::ParseFrames(command.Value("frames"));
    if (!frames.has_value()) {
      return std::unexpected(frames.error());
    }
    request.frames = *frames;
  }
  return request;
}

// The plan of `request`. It reads the scene's render settings, finds the run
// directories, and plans the denoise of their frames. On failure, it reports
// the error and returns the exit status: a usage error for what the plan
// refuses, and a failure for a scene or a file that cannot be read.
std::expected<denoise::DenoisePlan, int> PlanOf(const DenoiseRequest& request) {
  const auto plan = ReadScenePlan(request.scene, request.settings);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  if (auto checked = coordinator::directory::CheckProductFiles(plan->products);
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  const std::filesystem::path settings =
      coordinator::directory::SettingsDirectory(request.root, request.scene,
                                                plan->settings);
  const auto runs = coordinator::directory::RunsIn(settings);
  if (!runs.has_value()) {
    return std::unexpected(Failure(runs.error()));
  }
  if (runs->empty()) {
    return std::unexpected(UsageError(Error(
        ErrorCode::kInvalidArgument,
        std::format("denoise: there is no run in '{}'; {}", settings.string(),
                    coordinator::directory::RenderFirst(
                        SceneCommand("render", request.scene, request.settings,
                                     request.root),
                        request.root)))));
  }
  auto planned = denoise::PlanDenoise({
      .products = plan->products,
      .scene = request.scene,
      .settings = settings,
      .runs = *runs,
      .frames = request.frames,
      .excluded = request.excluded,
      .overwrite = request.overwrite,
  });
  if (!planned.has_value()) {
    return std::unexpected(Refused(planned.error()));
  }
  return std::move(*planned);
}

// `count` frames, as the summary counts them: "1 frame", "12 frames".
std::string Frames(FrameCount count) {
  return std::format("{} {}", base::diagnostic::FormatCount(count),
                     count == FrameCount(1) ? "frame" : "frames");
}

// The products of `plan` left out, as the summary names them: "; left out
// /Render/depth (no color var) and /Render/beauty (--exclude-product)", or
// nothing.
std::string LeftOut(const denoise::DenoisePlan& plan) {
  if (plan.left_out.empty()) {
    return {};
  }
  std::vector<std::string> products;
  products.reserve(plan.left_out.size());
  for (const denoise::LeftOutProduct& product : plan.left_out) {
    products.push_back(
        std::format("{} ({})", product.product,
                    product.reason == denoise::LeftOutReason::kExcluded
                        ? "--exclude-product"
                        : "no color var"));
  }
  return "; left out " + base::diagnostic::WordList(products);
}

// Logs the line that ends the denoise of `plan`, which `summary` sums up:
// "Denoised 24 frames in 1 min 2 s, 2 of them not finished; skipped 3 with the
// layer umbraDenoise, 0 changed during their denoise, 1 not found".
void LogDenoised(const denoise::DenoisePlan& plan,
                 const denoise::DenoiseSummary& summary) {
  UMBRA_LOG_INFO(
      kCore,
      "Denoised {} in {}, {} of them not finished; skipped {} with "
      "the layer {}, {} changed during their denoise, {} not "
      "found{}",
      Frames(summary.denoised), base::diagnostic::FormatDuration(summary.time),
      base::diagnostic::FormatCount(summary.unfinished),
      base::diagnostic::FormatCount(plan.skipped), denoise::kDenoiseLayer,
      base::diagnostic::FormatCount(summary.changed),
      base::diagnostic::FormatCount(plan.not_found + summary.not_found),
      LeftOut(plan));
}

// Joins the frames of `summary` into the file of figures of `plan`'s settings'
// directory (include/umbra/denoise/denoise_stats.h). Returns the exit status: a
// file that cannot be written is a failure, after the frames are denoised.
int Recorded(const denoise::DenoisePlan& plan,
             const denoise::DenoiseSummary& summary) {
  if (auto updated = denoise::UpdateDenoiseStats({
          .settings = plan.settings,
          .results = summary.results,
          .before_check = {},
      });
      !updated.has_value()) {
    return Failure(Error(updated.error().code(),
                         std::format("denoise: the frames are denoised, but {}",
                                     updated.error().message())));
  }
  return kExitSuccess;
}

// Denoises the frames of `plan` on the CPU, with a denoiser made for them.
// Returns the exit status, and reports a failure.
int DenoiseOnCpu(const denoise::DenoisePlan& plan) {
  auto denoiser = coordinator::image::Denoiser::Create(
      coordinator::image::DenoiseDeviceOf({}));
  if (!denoiser.has_value()) {
    return Failure(Error(denoiser.error().code(),
                         std::format("denoise: cannot make the denoiser: {}",
                                     denoiser.error().message())));
  }
  coordinator::image::Denoiser& made = **denoiser;
  const auto summary = denoise::DenoiseFrames(
      plan.frames, [&made](const coordinator::image::DenoiseImages& images,
                           base::diagnostic::ProgressPhase& phase) {
        return made.Denoise(images, phase);
      });
  if (!summary.has_value()) {
    return Failure(summary.error());
  }
  LogDenoised(plan, *summary);
  return Recorded(plan, *summary);
}

}  // namespace

int Denoise(const cli::ParsedCommand& denoise) {
  const auto request = ParseDenoise(denoise);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto plan = PlanOf(*request);
  if (!plan.has_value()) {
    return plan.error();
  }
  return DenoiseOnCpu(*plan);
}

}  // namespace umbra::commands
