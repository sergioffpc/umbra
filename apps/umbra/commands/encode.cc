// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra encode` plans and encodes its movies. See
// apps/umbra/commands/encode.h for the steps.

#include "commands/encode.h"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "movies.h"
#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep
#include "umbra/base/quantity/rational.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/movie/encode.h"
#include "umbra/movie/encode_stats.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// What `umbra encode` encodes: the runs of its scene, and how.
struct EncodeRequest {
  // The path of the USD file the run rendered, as given. It views argv.
  std::string_view scene;
  // The name of the RenderSettings prim from --render-settings. Empty means
  // the stage's. It views argv.
  std::string_view settings;
  // The root of the run directories, from --root, or kDefaultRoot. It views
  // argv or static storage.
  std::string_view root = coordinator::directory::kDefaultRoot;
  // The layer from --layer. Empty means the default. It views argv.
  std::string_view layer;
};

// Reads the scene and options of `umbra encode`. Fails with
// kInvalidArgument when there is not exactly one scene, or --root or
// --layer is empty.
std::expected<EncodeRequest, Error> ParseEncode(
    const cli::ParsedCommand& encode) {
  const auto scene = SceneOf(encode);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  EncodeRequest request{
      .scene = *scene,
      .settings = encode.Value("render-settings"),
      .root = encode.Count("root") > 0 ? encode.Value("root")
                                       : coordinator::directory::kDefaultRoot,
      .layer = encode.Value("layer"),
  };
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "encode: --root needs a directory"));
  }
  if (encode.Count("layer") > 0 && request.layer.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "encode: --layer needs a name"));
  }
  return request;
}

// A frame rate as a movie's summary shows it: "24", or "24000/1001".
std::string RateText(base::quantity::Rational rate) {
  return rate.Denominator() == 1
             ? std::format("{}", rate.Numerator())
             : std::format("{}/{}", rate.Numerator(), rate.Denominator());
}

// Logs the line that ends the encoding of `sequence` into `file`.
void LogEncoded(const std::filesystem::path& file,
                const umbra::movie::Sequence& sequence,
                const umbra::movie::Encoded& encoded) {
  UMBRA_LOG_INFO(
      kFfmpeg,
      "Encoded {} in {}: {} frames of {} at {} fps, {}×{}, MaxCLL {:cd/m²}, "
      "MaxFALL {:cd/m²}, {}",
      file.string(), base::diagnostic::FormatDuration(encoded.time),
      base::diagnostic::FormatCount(encoded.written.pictures), sequence.layer,
      RateText(sequence.frame_rate), sequence.size.at(0), sequence.size.at(1),
      encoded.light_level.max_content_light_level,
      encoded.light_level.max_frame_average_light_level, encoded.written.bytes);
}

// `directories`, each quoted, and separated by commas: "'a', 'b'".
std::string QuotedList(std::span<const std::filesystem::path> directories) {
  std::string list;
  for (const std::filesystem::path& directory : directories) {
    list += std::format("{}'{}'", list.empty() ? "" : ", ", directory.string());
  }
  return list;
}

// The sequences of `movies`, each checked by movie::ReadSequence. Each
// sequence shows `layer`, or the movie's own default layer when `layer`
// is empty. Fails with the name of a product whose frames are refused, or
// that has no default layer.
std::expected<std::vector<umbra::movie::Sequence>, Error> ReadSequences(
    std::span<const PlannedMovie> movies, std::string_view layer) {
  std::vector<umbra::movie::Sequence> sequences;
  for (const PlannedMovie& movie : movies) {
    const std::string_view shown = layer.empty() ? movie.layer : layer;
    if (shown.empty()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("encode: {} has neither a denoised nor a color "
                            "var; choose its layer with --layer",
                            movie.product)));
    }
    auto sequence = umbra::movie::ReadSequence(movie.frames, shown);
    if (!sequence.has_value()) {
      return std::unexpected(
          Error(sequence.error().code(),
                std::format("encode: {}, of the frames in {}: {}",
                            movie.product, QuotedList(movie.directories),
                            sequence.error().message())));
    }
    sequences.push_back(std::move(*sequence));
  }
  return sequences;
}

// The movies that `umbra encode` makes, all checked: each product's movie,
// and the sequence of its frames, in the same order.
struct EncodePlan {
  // The settings' directory, where the movies and their figures go.
  std::filesystem::path settings;
  // The movies, with their products' frames.
  std::vector<PlannedMovie> movies;
  // The sequence of each movie's frames.
  std::vector<umbra::movie::Sequence> sequences;
};

// How many frames of `runs` are not finished: each has a checkpoint.
base::quantity::FrameCount UnfinishedIn(
    std::span<const coordinator::directory::FoundRun> runs) {
  base::quantity::FrameCount count;
  for (const coordinator::directory::FoundRun& run : runs) {
    count += base::quantity::FrameCount(
        static_cast<std::uint32_t>(run.checkpoints.size()));
  }
  return count;
}

// Warns that `unfinished` frames are not finished, if any is.
void WarnOfUnfinished(base::quantity::FrameCount unfinished) {
  if (unfinished == base::quantity::FrameCount()) {
    return;
  }
  const bool is_one = unfinished == base::quantity::FrameCount(1);
  UMBRA_LOG_WARNING(kCore,
                    "encode: {} {} not finished, and the movie shows the noise "
                    "{} still {}",
                    unfinished, is_one ? "frame is" : "frames are",
                    is_one ? "it" : "they", is_one ? "has" : "have");
}

// The local time now, as the names of movies of unfinished frames hold it:
// "20261227154210", for 27 December 2026 at 15:42:10.
std::string LocalTimestamp() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  return std::format("{:04}{:02}{:02}{:02}{:02}{:02}", local.tm_year + 1900,
                     local.tm_mon + 1, local.tm_mday, local.tm_hour,
                     local.tm_min, local.tm_sec);
}

// The plan of `request`. PlanEncode reads the scene's render settings. It
// finds the run directories, and each product's frames in them. Frames that are
// not finished take part with their images so far, and a warning counts them.
// It checks all of them before anything is encoded. On failure, PlanEncode
// reports the error and returns the exit status. Settings that the name
// does not choose, a product whose file leads out of the run directory, and
// refused runs or frames are usage errors. A scene or file that cannot be read
// is a failure.
std::expected<EncodePlan, int> PlanEncode(const EncodeRequest& request) {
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
  const auto runs = coordinator::directory::RunsOfFrames(
      settings, request.root,
      SceneCommand("render", request.scene, request.settings, request.root));
  if (!runs.has_value()) {
    return std::unexpected(Refused(runs.error()));
  }
  const base::quantity::FrameCount unfinished = UnfinishedIn(*runs);
  auto movies =
      PlanMovies(*plan, request.scene, settings, *runs,
                 unfinished > base::quantity::FrameCount() ? LocalTimestamp()
                                                           : std::string());
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  auto sequences = ReadSequences(*movies, request.layer);
  if (!sequences.has_value()) {
    return std::unexpected(Refused(sequences.error()));
  }
  WarnOfUnfinished(unfinished);
  return EncodePlan{
      .settings = settings,
      .movies = std::move(*movies),
      .sequences = std::move(*sequences),
  };
}

// Creates the directory of the movie `file`, if it is missing. A movie lies in
// the settings' directory, in the subdirectories that its productName has:
// `color/beauty.$F4.exr` gives `color/shot010-beauty.mp4`. Fails with
// kUnavailable when the directory cannot be created.
std::expected<void, Error> CreateMovieDirectory(
    const std::filesystem::path& file) {
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  if (error != std::error_code()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("encode: cannot create the directory '{}': {}",
                          file.parent_path().string(), error.message())));
  }
  return {};
}

// What EncodeMovies did: the movies it wrote, and the error of the movie that
// failed, if one did.
struct EncodedMovies {
  // The figures of each movie written, in order.
  std::vector<umbra::movie::EncodedMovie> written;
  // The error of the movie that failed, or none when every movie is written.
  std::optional<Error> failure;
};

// Encodes every movie of `plan`, in order, and keeps the figures of each as it
// completes. Stops at the first movie that fails, with the movies before it.
EncodedMovies EncodeMovies(const EncodePlan& plan) {
  EncodedMovies movies;
  for (const auto& [movie, sequence] :
       std::views::zip(plan.movies, plan.sequences)) {
    const auto encoded = CreateMovieDirectory(movie.file).and_then([&] {
      return umbra::movie::Encode(sequence, movie.file.string());
    });
    if (!encoded.has_value()) {
      movies.failure = encoded.error();
      return movies;
    }
    LogEncoded(movie.file, sequence, *encoded);
    movies.written.push_back(
        umbra::movie::EncodedMovieOf(movie, sequence, *encoded, plan.settings,
                                     std::chrono::system_clock::now()));
  }
  return movies;
}

}  // namespace

int Encode(const cli::ParsedCommand& encode) {
  const auto request = ParseEncode(encode);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto plan = PlanEncode(*request);
  if (!plan.has_value()) {
    return plan.error();
  }
  const EncodedMovies movies = EncodeMovies(*plan);
  const auto recorded =
      umbra::movie::WriteEncodeStats(plan->settings, movies.written);
  if (movies.failure.has_value()) {
    if (!recorded.has_value()) {
      UMBRA_LOG_ERROR(kCore, "encode: {}", recorded.error().message());
    }
    return Failure(*movies.failure);
  }
  if (!recorded.has_value()) {
    return Failure(
        Error(recorded.error().code(),
              std::format("encode: {}", recorded.error().message())));
  }
  return kExitSuccess;
}

}  // namespace umbra::commands
