// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` finds a scene's runs, and chooses what to show of them.
// apps/umbra/commands/stats.h gives the steps.
//
// The runs and the base are each a scene, a settings' name and a root. The
// three of the base are by default those of the runs. So when the runs take
// their settings from the stage, the base takes the same name, and the command
// reads no stage of the base.
//
// An error may name the `umbra render` command that makes the runs of one side.
// That command line has --render-settings when the stage of that side may not
// choose the same settings.

#include "commands/stats.h"

#include <unistd.h>

#include <charconv>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "stats_compare.h"
#include "stats_denoise.h"
#include "stats_fields.h"
#include "stats_files.h"
#include "stats_movies.h"
#include "stats_view.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/denoise/denoise_stats.h"
#include "umbra/movie/encode_stats.h"

namespace umbra::commands {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::stats::FrameFile;
using ::umbra::stats::JoinedRuns;

// How `umbra stats` writes the figures.
enum class StatsOutput : std::uint8_t {
  // As text for a person, one figure per line.
  kText,
  // As one JSON object for a script, from --json.
  kJson,
};

// The base of --compare, --compare-render-settings and --compare-root.
// Each is empty for the runs' own, and views argv.
struct BaseOptions {
  // The base's scene.
  std::string_view scene;
  // The name of the base's RenderSettings prim.
  std::string_view settings;
  // The base's root.
  std::string_view root;
};

// The runs of one scene and one render settings, under one root.
struct SettingsRuns {
  // The path of the USD file the runs rendered, as given. It views argv.
  std::string_view scene;
  // The name of the RenderSettings prim, as the command line gives it.
  // Empty means the stage's.
  std::string given;
  // The name of the RenderSettings prim: `given`, or the stage's.
  std::string settings;
  // The root of the run directories. It views argv or static storage.
  std::string_view root = coordinator::directory::kDefaultRoot;
};

// What `umbra stats` shows.
struct StatsRequest {
  // The runs. Their settings stay empty until the stage gives them.
  SettingsRuns runs;
  // The frame of --frame, or empty for every frame. It views argv.
  std::string_view frame;
  // The render node of --node, or none for every one.
  std::optional<std::uint64_t> node;
  // How the figures are written.
  StatsOutput output = StatsOutput::kText;
  // The base the runs are compared with, or none.
  std::optional<BaseOptions> base;
};

// A usage error of `umbra stats`, saying `message`.
Error StatsUsage(std::string_view message) {
  return {ErrorCode::kInvalidArgument, std::format("stats: {}", message)};
}

// The render node number `text` of --node. Fails with kInvalidArgument
// when it is not a whole number from 1.
std::expected<std::uint64_t, Error> ParseNode(std::string_view text) {
  // The whole text must be the number.
  std::uint64_t node = 0;
  const char* const first = std::to_address(text.begin());
  const char* const last = std::to_address(text.end());
  const auto [end, error] = std::from_chars(first, last, node);
  if (error != std::errc() || end != last || node == 0) {
    return std::unexpected(StatsUsage(std::format(
        "--node takes a render node's number, from 1, not '{}'", text)));
  }
  return node;
}

// Checks that each option of `stats` that takes a value has one. Fails
// with kInvalidArgument, naming the first that is given empty.
std::expected<void, Error> CheckValues(const cli::ParsedCommand& stats) {
  for (const std::string_view option : {
           "render-settings",
           "root",
           "compare",
           "compare-render-settings",
           "compare-root",
       }) {
    if (stats.Count(option) > 0 && stats.Value(option).empty()) {
      return std::unexpected(
          StatsUsage(std::format("--{} needs a value", option)));
    }
  }
  return {};
}

// The base of `stats`, or none when no base option is given.
std::optional<BaseOptions> BaseOptionsOf(const cli::ParsedCommand& stats) {
  if (stats.Count("compare") == 0 &&
      stats.Count("compare-render-settings") == 0 &&
      stats.Count("compare-root") == 0) {
    return std::nullopt;
  }
  return BaseOptions{
      .scene = stats.Value("compare"),
      .settings = stats.Value("compare-render-settings"),
      .root = stats.Value("compare-root"),
  };
}

// Checks the options of `request` that exclude each other. Fails with
// kInvalidArgument for --node with --json or with a base.
std::expected<void, Error> CheckExclusive(const StatsRequest& request) {
  if (request.node.has_value() && request.output == StatsOutput::kJson) {
    return std::unexpected(
        StatsUsage("--json writes every render node; leave out --node"));
  }
  if (request.node.has_value() && request.base.has_value()) {
    return std::unexpected(StatsUsage(
        "--compare compares devices by name over the render nodes; leave "
        "out --node"));
  }
  return {};
}

// Reads the scene and options of `umbra stats`. Fails with
// kInvalidArgument when there is not exactly one scene, an option is
// given empty, --node is not a number, or --node comes with --json or a
// base.
std::expected<StatsRequest, Error> ParseStats(const cli::ParsedCommand& stats) {
  const auto scene = SceneOf(stats);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  if (auto checked = CheckValues(stats); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  StatsRequest request{
      .runs =
          {
              .scene = *scene,
              .given = std::string(stats.Value("render-settings")),
              .settings = {},
              .root = stats.Count("root") > 0
                          ? stats.Value("root")
                          : coordinator::directory::kDefaultRoot,
          },
      .frame = stats.Value("frame"),
      .node = std::nullopt,
      .output =
          stats.Count("json") > 0 ? StatsOutput::kJson : StatsOutput::kText,
      .base = BaseOptionsOf(stats),
  };
  if (stats.Count("node") > 0) {
    const auto node = ParseNode(stats.Value("node"));
    if (!node.has_value()) {
      return std::unexpected(node.error());
    }
    request.node = *node;
  }
  if (auto checked = CheckExclusive(request); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  return request;
}

// The runs of `request`, with their settings' name: --render-settings, or
// the stage's. On failure, Resolve reports the error and returns the exit
// status: a failure when the libraries or the scene cannot be read, and a
// usage error when the stage chooses no single RenderSettings prim.
std::expected<SettingsRuns, int> Resolve(const StatsRequest& request) {
  SettingsRuns runs = request.runs;
  if (!runs.given.empty()) {
    runs.settings = runs.given;
    return runs;
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return std::unexpected(Failure(initialized.error()));
  }
  auto plan = ReadScenePlan(runs.scene, {});
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  runs.settings = std::move(plan->settings);
  return runs;
}

// The base `options`, of the runs `runs`. Each of its scene, settings and
// root defaults to the runs' own. Its command line names the settings,
// unless both sides take them from the same stage.
SettingsRuns BaseOf(const BaseOptions& options, const SettingsRuns& runs) {
  SettingsRuns base = runs;
  if (!options.scene.empty()) {
    base.scene = options.scene;
  }
  if (!options.settings.empty()) {
    base.settings = std::string(options.settings);
  }
  if (!options.root.empty()) {
    base.root = options.root;
  }
  const bool same_stage = runs.given.empty() && base.scene == runs.scene &&
                          options.settings.empty();
  base.given = same_stage ? std::string() : base.settings;
  return base;
}

// The settings' directory of `runs`.
std::filesystem::path DirectoryOf(const SettingsRuns& runs) {
  return coordinator::directory::SettingsDirectory(runs.root, runs.scene,
                                                   runs.settings);
}

// How many frames `run` renders: 1 for the default time. A directory whose
// name gives more frames than a FrameCount holds counts as that many.
base::quantity::FrameCount FrameCountOf(
    const coordinator::directory::FoundRun& run) {
  if (!run.frames.has_value()) {
    return base::quantity::FrameCount(1);
  }
  const auto frames = coordinator::directory::Frames::Of(
      {.start = run.frames->first, .end = run.frames->last}, run.frames->step);
  return frames.has_value()
             ? frames->count()
             : base::quantity::FrameCount(
                   std::numeric_limits<base::quantity::FrameCount::Rep>::max());
}

// Joins the stats files of every run directory of `runs`. Fails with
// kInvalidArgument when there is no run directory, naming the command that
// renders one, and as stats::JoinRuns does. Fails with kUnavailable when
// the settings' directory cannot be read.
std::expected<JoinedRuns, Error> Join(const SettingsRuns& runs) {
  const std::filesystem::path settings = DirectoryOf(runs);
  const auto found = coordinator::directory::RunsIn(settings);
  if (!found.has_value()) {
    return std::unexpected(
        Error(found.error().code(),
              std::format("stats: {}", found.error().message())));
  }
  if (found->empty()) {
    return std::unexpected(StatsUsage(std::format(
        "there is no run in '{}'; {}", settings.string(),
        coordinator::directory::RenderFirst(
            SceneCommand("render", runs.scene, runs.given, runs.root),
            runs.root))));
  }
  std::vector<stats::RunToJoin> joined;
  joined.reserve(found->size());
  for (const coordinator::directory::FoundRun& run : *found) {
    joined.push_back({
        .directory = run.directory,
        .name = run.directory.filename().string(),
        .frames = FrameCountOf(run),
        .progress = run.progress(),
    });
  }
  return stats::JoinRuns(joined);
}

// The figures of the movies, as stats.encode.json holds them. None when there
// is no such file.
using MaybeMovies = std::optional<std::vector<movie::EncodedMovie>>;

// The movies of `runs` that `request` shows: none with --frame, since a movie
// is of many frames, none with --node, which shows one render node alone, and
// none when the settings' directory has no stats.encode.json. Fails as
// movie::ReadEncodeStats does.
std::expected<MaybeMovies, Error> MoviesOf(const StatsRequest& request,
                                           const SettingsRuns& runs) {
  if (!request.frame.empty() || request.node.has_value()) {
    return std::nullopt;
  }
  auto movies = movie::ReadEncodeStats(DirectoryOf(runs));
  if (!movies.has_value()) {
    return std::unexpected(
        Error(movies.error().code(),
              std::format("stats: {}", movies.error().message())));
  }
  return *std::move(movies);
}

// The figures of the denoise, as stats.denoise.json holds them. None when
// there is no such file.
using MaybeDenoised = std::optional<std::vector<denoise::DenoisedFrame>>;

// The entries of the denoise of `runs` that `request` shows: those of the
// frame of --frame, or every one. None with --node, which shows one render
// node alone, and none when the settings' directory has no stats.denoise.json.
// Fails as denoise::ReadDenoiseStats does.
std::expected<MaybeDenoised, Error> DenoisedOf(const StatsRequest& request,
                                               const SettingsRuns& runs) {
  if (request.node.has_value()) {
    return std::nullopt;
  }
  auto frames = denoise::ReadDenoiseStats(DirectoryOf(runs));
  if (!frames.has_value()) {
    return std::unexpected(
        Error(frames.error().code(),
              std::format("stats: {}", frames.error().message())));
  }
  if (!request.frame.empty() && frames->has_value()) {
    return stats::FrameEntries(**frames, request.frame);
  }
  return *std::move(frames);
}

// What `umbra stats` shows beside the frames: the figures of the files that
// later commands write in the settings' directory.
struct LaterFigures {
  // The movies of `umbra encode`.
  MaybeMovies movies;
  // The frames of `umbra denoise`.
  MaybeDenoised denoised;
};

// Prints the JSON of `frames`, with the member `encode` of the movies and the
// member `denoise` of the denoised frames of `later`, when there are any.
// Fails as the serializer does.
std::expected<void, Error> PrintJson(std::span<const FrameFile> frames,
                                     const LaterFigures& later) {
  base::bridge::json::Value joined = stats::JoinedReport(frames);
  if (later.movies.has_value()) {
    joined = stats::WithMovies(joined, *later.movies);
  }
  if (later.denoised.has_value()) {
    joined = stats::WithDenoise(joined, *later.denoised);
  }
  const auto text = base::bridge::json::Serialize(joined);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  std::print("{}\n", *text);
  return {};
}

// How the text draws the figures that deserve attention. It marks them when
// stdout is a terminal. A pipe or a file gets no escape sequence. NO_COLOR,
// which asks for no colors, leaves the marks, since they have none.
stats::MarkStyle StdoutMarks() {
  return isatty(STDOUT_FILENO) == 1 ? stats::MarkStyle::kReverse
                                    : stats::MarkStyle::kNone;
}

// The text of `frames` of `joined`, as `request` asks. Fails with
// kInvalidArgument for a --node with several frames, or a render node the
// frame lacks.
std::expected<std::string, Error> FramesText(
    const StatsRequest& request, const JoinedRuns& joined,
    std::span<const FrameFile> frames) {
  if (frames.size() == 1) {
    return stats::FrameText(frames.front().report, request.node, StdoutMarks());
  }
  if (request.node.has_value()) {
    return std::unexpected(StatsUsage(
        "--node shows one frame; choose it with --frame among several"));
  }
  return stats::RunText(frames, joined.not_completed, StdoutMarks());
}

// Prints `frames` of `joined`, then the sections of the denoise and of the
// movies of `later`, as `request` asks. Fails as FramesText and PrintJson do.
std::expected<void, Error> PrintStats(const StatsRequest& request,
                                      const JoinedRuns& joined,
                                      std::span<const FrameFile> frames,
                                      const LaterFigures& later) {
  if (request.output == StatsOutput::kJson) {
    return PrintJson(frames, later);
  }
  const auto text = FramesText(request, joined, frames);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  std::print("{}", *text);
  if (later.denoised.has_value()) {
    std::print("{}", request.frame.empty()
                         ? stats::DenoiseText(*later.denoised)
                         : stats::FrameDenoiseText(*later.denoised));
  }
  if (later.movies.has_value()) {
    std::print("{}", stats::MoviesText(*later.movies));
  }
  return {};
}

// Prints the comparison of `current` with `base`, as `request` asks.
// Fails with kInvalidArgument when the runs share no frame.
std::expected<void, Error> PrintComparison(const StatsRequest& request,
                                           std::span<const FrameFile> base,
                                           std::span<const FrameFile> current) {
  if (request.output == StatsOutput::kJson) {
    const auto report = stats::ComparedReport(base, current);
    if (!report.has_value()) {
      return std::unexpected(report.error());
    }
    const auto text = base::bridge::json::Serialize(*report);
    if (!text.has_value()) {
      return std::unexpected(text.error());
    }
    std::print("{}\n", *text);
    return {};
  }
  const auto text = stats::CompareText(base, current, StdoutMarks());
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  std::print("{}", *text);
  return {};
}

// The frames of `frames` that `frame` chooses: the one of that name, or
// all of them when `frame` is empty. Fails with kInvalidArgument, naming
// the frames there are, when none has the name.
std::expected<std::span<const FrameFile>, Error> Choose(
    std::span<const FrameFile> frames, std::string_view frame) {
  if (frame.empty()) {
    return frames;
  }
  const auto found = stats::FindFrame(frames, frame);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  return frames.subspan(*found, 1);
}

// Prints the comparison of `current`, the frames of `runs` that --frame
// chooses, with the base `options` of `request`. Fails with
// kInvalidArgument when the base is the runs themselves, and as Join,
// Choose and PrintComparison do.
std::expected<void, Error> Compare(const StatsRequest& request,
                                   const BaseOptions& options,
                                   const SettingsRuns& runs,
                                   std::span<const FrameFile> current) {
  const SettingsRuns base = BaseOf(options, runs);
  if (DirectoryOf(base).lexically_normal() ==
      DirectoryOf(runs).lexically_normal()) {
    return std::unexpected(StatsUsage(std::format(
        "the base is the runs in '{}' themselves; give another scene, "
        "render settings or root to compare with",
        DirectoryOf(runs).string())));
  }
  const auto joined = Join(base);
  if (!joined.has_value()) {
    return std::unexpected(joined.error());
  }
  const auto chosen = Choose(joined->frames, request.frame);
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  return PrintComparison(request, *chosen, current);
}

// Prints what `request` asks of `runs`, or of `runs` compared with its
// base.
std::expected<void, Error> Show(const StatsRequest& request,
                                const SettingsRuns& runs) {
  const auto joined = Join(runs);
  if (!joined.has_value()) {
    return std::unexpected(joined.error());
  }
  const auto chosen = Choose(joined->frames, request.frame);
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  if (!request.base.has_value()) {
    auto movies = MoviesOf(request, runs);
    if (!movies.has_value()) {
      return std::unexpected(movies.error());
    }
    auto denoised = DenoisedOf(request, runs);
    if (!denoised.has_value()) {
      return std::unexpected(denoised.error());
    }
    return PrintStats(
        request, *joined, *chosen,
        {.movies = *std::move(movies), .denoised = *std::move(denoised)});
  }
  return Compare(request, *request.base, runs, *chosen);
}

}  // namespace

int Stats(const cli::ParsedCommand& stats) {
  const auto request = ParseStats(stats);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  const auto runs = Resolve(*request);
  if (!runs.has_value()) {
    return runs.error();
  }
  if (auto shown = Show(*request, *runs); !shown.has_value()) {
    return Refused(shown.error());
  }
  return kExitSuccess;
}

}  // namespace umbra::commands
