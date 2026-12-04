// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra encode` plans and encodes its movies. See
// apps/umbra/commands/encode.h for its steps.

#include "commands/encode.h"

#include <expected>
#include <filesystem>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "movies.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/ffmpeg/movie.h"
#include "umbra/movie/encode.h"
#include "umbra/resume/run_directory.h"

namespace umbra::commands {
namespace {

using core::Error;
using core::ErrorCode;

// What `umbra encode` encodes: the run of its scene, and how.
struct EncodeRequest {
  // The path of the USD file the run rendered, as given; viewing argv.
  std::string_view scene;
  // The RenderSettings prim of --settings, or empty for the stage's;
  // viewing argv.
  std::string_view settings;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = resume::kDefaultRoot;
  // Whether --overwrite encodes a movie again when it exists.
  resume::Overwrite overwrite = resume::Overwrite::kNo;
  // The layer of --layer, or empty for the default; viewing argv.
  std::string_view layer;
};

// The scene and options of `umbra encode`: exactly one scene.
std::expected<EncodeRequest, Error> ParseEncode(
    const cli::ParsedCommand& encode) {
  const auto scene = SceneOf(encode);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  EncodeRequest request{
      .scene = *scene,
      .settings = encode.Value("settings"),
      .root = encode.Count("root") > 0 ? encode.Value("root")
                                       : resume::kDefaultRoot,
      .overwrite = encode.Count("overwrite") > 0 ? resume::Overwrite::kYes
                                                 : resume::Overwrite::kNo,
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
std::string RateText(ext::ffmpeg::Rational rate) {
  return rate.denominator == 1
             ? std::format("{}", rate.numerator)
             : std::format("{}/{}", rate.numerator, rate.denominator);
}

// The line that ends the encoding of `sequence` into `file`, on stderr.
void LogEncoded(const std::filesystem::path& file,
                const umbra::movie::Sequence& sequence,
                const umbra::movie::Encoded& encoded) {
  UMBRA_LOG_INFO(
      kFfmpeg,
      "Encoded {} in {}: {} frames of {} at {} fps, {}×{}, MaxCLL {} cd/m², "
      "MaxFALL {} cd/m², {}",
      file.string(), core::FormatDuration(encoded.time),
      core::FormatCount(encoded.written.pictures), sequence.layer,
      RateText(sequence.frame_rate), sequence.size.at(0), sequence.size.at(1),
      encoded.light_level.max_content_light_level,
      encoded.light_level.max_frame_average_light_level,
      core::FormatBytes(encoded.written.bytes));
}

// `directories`, each quoted, separated by commas: "'a', 'b'".
std::string QuotedList(std::span<const std::filesystem::path> directories) {
  std::string list;
  for (const std::filesystem::path& directory : directories) {
    list += std::format("{}'{}'", list.empty() ? "" : ", ", directory.string());
  }
  return list;
}

// The sequences of `movies`, each checked by movie::ReadSequence with
// `layer`, or, when it is empty, the movie's own default layer. Fails
// naming the product whose frames are refused, or that has no default
// layer.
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

// The movies `umbra encode` makes, checked: each product's movie and the
// sequence of its frames, in the same order.
struct EncodePlan {
  // The movies, with their products' frames.
  std::vector<PlannedMovie> movies;
  // The sequence of each movie's frames.
  std::vector<umbra::movie::Sequence> sequences;
};

// The plan of `request`: reads the scene's render settings, finds its run
// directories of frames and each product's frames in them, and checks all of
// them before anything is encoded. Reports its error and gives its exit code
// when it fails: a usage error for a run or frames it refuses, a failure when
// the scene or a file cannot be read.
std::expected<EncodePlan, int> PlanEncode(const EncodeRequest& request) {
  const auto plan = delegate::ReadRenderPlan(request.scene, request.settings);
  if (!plan.has_value()) {
    return std::unexpected(Failure(plan.error()));
  }
  const std::filesystem::path settings =
      resume::SettingsDirectory(request.root, request.scene, plan->settings);
  const auto runs = resume::CompletedRuns(settings, request.root);
  if (!runs.has_value()) {
    return std::unexpected(Refused(runs.error()));
  }
  auto movies =
      PlanMovies(*plan, request.scene, settings, *runs, request.overwrite);
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  auto sequences = ReadSequences(*movies, request.layer);
  if (!sequences.has_value()) {
    return std::unexpected(Refused(sequences.error()));
  }
  return EncodePlan{
      .movies = std::move(*movies),
      .sequences = std::move(*sequences),
  };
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
  for (const auto& [movie, sequence] :
       std::views::zip(plan->movies, plan->sequences)) {
    const auto encoded = umbra::movie::Encode(sequence, movie.file.string());
    if (!encoded.has_value()) {
      return Failure(encoded.error());
    }
    LogEncoded(movie.file, sequence, *encoded);
  }
  return kExitSuccess;
}

}  // namespace umbra::commands
