// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra denoise` plans and denoises its frames. See
// apps/umbra/commands/denoise.h for the steps.
//
// How a stop signal stops the denoise. SIGINT and SIGTERM request a stop
// (apps/umbra/stop_signals.h). A StopWatch, started before the plan, turns the
// request into the stop of a token. The command looks at the token once the
// plan is made, and the denoise before each frame. A signal after the first
// changes nothing but a line on stderr. Only Ctrl-\ (SIGQUIT) ends umbra at
// once.

#include "commands/denoise.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "devices.h"
#include "stop_signals.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/diagnostic/word_list.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_affinity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/denoise/denoise.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/denoise/denoise_stats.h"
#include "umbra/render/frontend/session/session.h"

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
  // What --devices asks for.
  devices::DeviceChoice devices;
};

// Reads --devices of `command`, with the code of `umbra render`. Fails with
// kInvalidArgument when it is malformed, or asks for none: the command has no
// render nodes to denoise in their place.
std::expected<devices::DeviceChoice, Error> ParseDenoiseDevices(
    const cli::ParsedCommand& command) {
  auto choice = devices::ParseDevices(command.Value("devices"));
  if (!choice.has_value()) {
    return std::unexpected(choice.error());
  }
  if (choice->pick == devices::DevicePick::kNone) {
    const std::string_view kind =
        contract::metric::DeviceKindName(choice->kind);
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("denoise: --devices=none,{} names no device, and umbra "
                    "denoise has no render nodes to denoise on; give "
                    "--devices=all,{}, or the names of the devices",
                    kind, kind)));
  }
  return choice;
}

// Reads the scene and options of `umbra denoise`. Fails with kInvalidArgument
// when there is not exactly one scene, --root or --exclude-product is empty, or
// --frames or --devices is malformed, or --devices names no device.
std::expected<DenoiseRequest, Error> ParseDenoise(
    const cli::ParsedCommand& command) {
  const auto scene = SceneOf(command);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  auto devices = ParseDenoiseDevices(command);
  if (!devices.has_value()) {
    return std::unexpected(devices.error());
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
      .devices = *std::move(devices),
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

// The render settings of `request`, read from the scene's layers, with the
// settings' directory.
struct SceneSettings {
  // The render plan of the settings.
  render::frontend::session::RenderPlan plan;
  // The settings' directory, the parent of the run directories.
  std::filesystem::path directory;
};

// Reads the render settings of `request`, and checks their products' files.
// On failure, it reports the error and returns the exit status, as
// ReadScenePlan does. A product whose file leads out of the run directory is a
// usage error.
std::expected<SceneSettings, int> ReadSettings(const DenoiseRequest& request) {
  auto plan = ReadScenePlan(request.scene, request.settings);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  if (auto checked = coordinator::directory::CheckProductFiles(plan->products);
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  std::filesystem::path directory = coordinator::directory::SettingsDirectory(
      request.root, request.scene, plan->settings);
  return SceneSettings{
      .plan = *std::move(plan),
      .directory = std::move(directory),
  };
}

// The request of the plan of `request`, over `runs` of the settings `scene`.
denoise::DenoiseRequest PlanRequestOf(
    const DenoiseRequest& request, const SceneSettings& scene,
    std::span<const coordinator::directory::FoundRun> runs) {
  return {
      .products = scene.plan.products,
      .scene = request.scene,
      .settings = scene.directory,
      .runs = runs,
      .frames = request.frames,
      .excluded = request.excluded,
      .overwrite = request.overwrite,
      .device = request.devices.kind,
  };
}

// Runs `umbra denoise --dry-run` for `request`. It initializes the libraries,
// reads the render settings and checks the products as the denoise does before
// it reads a frame (denoise::CheckDenoiseProducts), and prints one line of JSON
// on stdout: the members of DryRunHead. It reads no run directory and no frame,
// and writes nothing. Returns 0 when the checks pass, 2 with the error reported
// when they do not, and 1 when the libraries fail to initialize or the line
// fails to serialize.
int DryRun(const DenoiseRequest& request) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto scene = ReadSettings(request);
  if (!scene.has_value()) {
    return kExitUsage;
  }
  if (auto checked =
          denoise::CheckDenoiseProducts(PlanRequestOf(request, *scene, {}));
      !checked.has_value()) {
    return UsageError(checked.error());
  }
  return PrintDryRunLine(
      DryRunHead(request.scene, scene->plan.settings, scene->directory));
}

// The plan of `request`. It reads the scene's render settings, finds the run
// directories, and plans the denoise of their frames. On failure, it reports
// the error and returns the exit status: a usage error for what the plan
// refuses, and a failure for a scene or a file that cannot be read.
std::expected<denoise::DenoisePlan, int> PlanOf(const DenoiseRequest& request) {
  const auto scene = ReadSettings(request);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  const std::filesystem::path& settings = scene->directory;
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
  auto planned = denoise::PlanDenoise(PlanRequestOf(request, *scene, *runs));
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

// Says that a stop request left `left` frames, and returns kExitStopped. The
// frames denoised before it keep their layer.
int StoppedWith(FrameCount left) {
  UMBRA_LOG_WARNING(kCore,
                    "denoise: stopped, with {} left; the same command "
                    "denoises them",
                    Frames(left));
  return kExitStopped;
}

// The devices that --devices chooses on this machine, all of one kind. On
// failure, it reports the error and returns the exit status: a usage error for
// a device that the machine lacks, such as every GPU of a machine with no
// usable GPU, and a failure for hardware that cannot be read.
std::expected<std::vector<devices::RenderDevice>, int> ChosenDevices(
    const devices::DeviceChoice& choice) {
  const auto hardware = devices::ReadHardwareFor(choice.kind);
  if (!hardware.has_value()) {
    return std::unexpected(Failure(hardware.error()));
  }
  auto chosen = devices::ResolveDevices(choice, *hardware);
  if (!chosen.has_value()) {
    return std::unexpected(UsageError(
        Error(chosen.error().code(),
              std::format("denoise: {}", chosen.error().message()))));
  }
  return *std::move(chosen);
}

// The names of `chosen`, as a sentence lists them: "cpu0 and cpu1".
std::string NamesOf(std::span<const devices::RenderDevice> chosen) {
  std::vector<std::string_view> names;
  names.reserve(chosen.size());
  for (const devices::RenderDevice& device : chosen) {
    names.push_back(device.name);
  }
  return base::diagnostic::WordList(names);
}

// The error of CPUs `chosen` that the process cannot be kept on.
Error CannotKeep(std::span<const devices::RenderDevice> chosen,
                 const Error& error) {
  return {error.code(),
          std::format("denoise: cannot keep the denoiser on {}: {}",
                      NamesOf(chosen), error.message())};
}

// Where the CPU's denoiser runs for `choice`: on every thread for every CPU
// node, and on the threads of the nodes named otherwise. For named nodes, it
// keeps every thread of the process on their CPUs
// (include/umbra/base/machine/cpu_affinity.h), and the denoiser runs one
// thread per CPU. Fails as CpusOfNodes and RunEveryThreadOn do, naming the
// nodes.
std::expected<coordinator::image::DenoiseDevice, Error> CpuDenoiseDevice(
    const devices::DeviceChoice& choice,
    std::span<const devices::RenderDevice> chosen) {
  coordinator::image::DenoiseDevice device{
      .cuda_ordinal = std::nullopt,
      .name = {},
      .threads = std::nullopt,
  };
  if (choice.pick != devices::DevicePick::kNamed) {
    return device;
  }
  std::vector<base::identity::NumaNode> nodes;
  for (const devices::RenderDevice& cpu : chosen) {
    nodes.push_back(std::get<base::identity::NumaNode>(cpu.id));
  }
  const auto cpus = base::machine::CpusOfNodes(nodes);
  if (!cpus.has_value()) {
    return std::unexpected(CannotKeep(chosen, cpus.error()));
  }
  auto threads = base::machine::RunEveryThreadOn(*cpus);
  if (!threads.has_value()) {
    return std::unexpected(CannotKeep(chosen, threads.error()));
  }
  device.threads = *threads;
  return device;
}

// Where the denoisers of `choice` run: one on the CPU, or one on each GPU of
// `chosen`. Fails as CpuDenoiseDevice does.
std::expected<std::vector<coordinator::image::DenoiseDevice>, Error>
DenoiseDevicesOf(const devices::DeviceChoice& choice,
                 std::span<const devices::RenderDevice> chosen) {
  if (choice.kind == contract::metric::DeviceKind::kCpu) {
    return CpuDenoiseDevice(choice, chosen)
        .transform([](coordinator::image::DenoiseDevice device) {
          return std::vector{std::move(device)};
        });
  }
  std::vector<coordinator::image::DenoiseDevice> gpus;
  for (const devices::RenderDevice& gpu : chosen) {
    gpus.push_back({
        .cuda_ordinal = std::get<base::identity::CudaOrdinal>(gpu.id),
        .name = gpu.name,
        .threads = std::nullopt,
    });
  }
  return gpus;
}

// The denoisers of `request`, one for each of the devices `chosen`. Fails
// with the device named when one cannot be made, or as DenoiseDevicesOf does.
std::expected<std::vector<std::unique_ptr<coordinator::image::Denoiser>>, Error>
MakeDenoisers(const DenoiseRequest& request,
              std::span<const devices::RenderDevice> chosen) {
  const auto devices = DenoiseDevicesOf(request.devices, chosen);
  if (!devices.has_value()) {
    return std::unexpected(devices.error());
  }
  std::vector<std::unique_ptr<coordinator::image::Denoiser>> denoisers;
  for (const coordinator::image::DenoiseDevice& device : *devices) {
    auto denoiser = coordinator::image::Denoiser::Create(device);
    if (!denoiser.has_value()) {
      return std::unexpected(
          Error(denoiser.error().code(),
                std::format("denoise: cannot make the denoiser on {}: {}",
                            device.name.empty() ? "the CPU" : device.name,
                            denoiser.error().message())));
    }
    denoisers.push_back(*std::move(denoiser));
  }
  return denoisers;
}

// Denoises the frames of `plan` with a denoiser on each device of `chosen`,
// made for them, until `stop` is requested. Returns the exit status, and
// reports a failure or a stop.
int DenoiseOn(const DenoiseRequest& request, const denoise::DenoisePlan& plan,
              std::span<const devices::RenderDevice> chosen,
              const std::stop_token& stop) {
  auto denoisers = MakeDenoisers(request, chosen);
  if (!denoisers.has_value()) {
    return Failure(denoisers.error());
  }
  std::vector<denoise::DenoiseFunction> functions;
  for (const std::unique_ptr<coordinator::image::Denoiser>& made : *denoisers) {
    functions.emplace_back(
        [&denoiser = *made](const coordinator::image::DenoiseImages& images,
                            base::diagnostic::ProgressPhase& phase) {
          return denoiser.Denoise(images, phase);
        });
  }
  const auto summary = denoise::DenoiseFrames(
      plan.frames, {.kind = request.devices.kind, .functions = functions},
      stop);
  if (!summary.has_value()) {
    return Failure(summary.error());
  }
  LogDenoised(plan, *summary);
  if (const int recorded = Recorded(plan, *summary); recorded != kExitSuccess) {
    return recorded;
  }
  if (summary->left > FrameCount()) {
    return StoppedWith(summary->left);
  }
  return kExitSuccess;
}

}  // namespace

int Denoise(const cli::ParsedCommand& denoise) {
  const auto request = ParseDenoise(denoise);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (denoise.Count("dry-run") > 0) {
    return DryRun(*request);
  }
  if (auto handled = HandleStopSignals(RepeatedStop::kSaysAlreadyStopping);
      !handled.has_value()) {
    return Failure(handled.error());
  }
  const StopWatch watch;
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto chosen = ChosenDevices(request->devices);
  if (!chosen.has_value()) {
    return chosen.error();
  }
  const auto plan = PlanOf(*request);
  if (!plan.has_value()) {
    return plan.error();
  }
  if (watch.stop().stop_requested()) {
    return StoppedWith(
        FrameCount(static_cast<FrameCount::Rep>(plan->frames.size())));
  }
  return DenoiseOn(*request, *plan, *chosen, watch.stop());
}

}  // namespace umbra::commands
