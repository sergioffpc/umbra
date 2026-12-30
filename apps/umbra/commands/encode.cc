// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra encode` plans and encodes its movies. See
// apps/umbra/commands/encode.h for the steps.
//
// How a stop signal stops the encode. SIGINT and SIGTERM request a stop
// (apps/umbra/stop_signals.h). A StopWatch, started before the plan, turns the
// request into the stop of a token. The plan looks at the token between its
// steps, and the encode of each movie before each frame. A signal after the
// first changes nothing but a line on stderr. Only Ctrl-\ (SIGQUIT) ends umbra
// at once.

#include "commands/encode.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "movies.h"
#include "stop_signals.h"
#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep
#include "umbra/base/quantity/rational.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/movie/encode.h"
#include "umbra/movie/encode_stats.h"
#include "umbra/movie/movie_plan.h"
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
  // What becomes of a movie that exists: refused, or replaced with
  // --overwrite.
  ExistingMovies existing = ExistingMovies::kRefused;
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
      .existing = encode.Count("overwrite") > 0 ? ExistingMovies::kReplaced
                                                : ExistingMovies::kRefused,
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

// A movie that shows the color with its noise, since no frame of its product
// has the umbraDenoise layer.
struct NoisyMovie {
  // The product, as messages name it.
  std::string product;
  // The color layer that the movie shows.
  std::string layer;
};

// The sequences of the movies that `umbra encode` plans, and the movies that
// show the color with its noise.
struct ReadMovies {
  // The sequence of each movie's frames, in the order of the movies.
  std::vector<umbra::movie::Sequence> sequences;
  // The movies that show the color with its noise.
  std::vector<NoisyMovie> noisy;
};

// The sequences of `movies`, each checked by movie::ReadSequence. Each
// sequence shows the layer that movie::ChooseLayer chooses for its product,
// from `layer`, the layer of --layer, and the umbraDenoise layer. Fails with
// the name of a product whose frames are refused, or that has no layer to
// show.
std::expected<ReadMovies, Error> ReadSequences(
    std::span<const PlannedMovie> movies, std::string_view layer) {
  ReadMovies read;
  for (const PlannedMovie& movie : movies) {
    const auto shown =
        umbra::movie::ChooseLayer(movie, layer, denoise::kDenoiseLayer);
    if (!shown.has_value()) {
      return std::unexpected(shown.error());
    }
    if (shown->choice == umbra::movie::LayerChoice::kNoisy) {
      read.noisy.push_back({.product = movie.product, .layer = shown->name});
    }
    auto sequence = umbra::movie::ReadSequence(movie.frames, shown->name);
    if (!sequence.has_value()) {
      return std::unexpected(
          Error(sequence.error().code(),
                std::format("encode: {}, of the frames in {}: {}",
                            movie.product, QuotedList(movie.directories),
                            sequence.error().message())));
    }
    read.sequences.push_back(std::move(*sequence));
  }
  return read;
}

// Warns once for each movie of `noisy` that it shows the color with its noise.
void WarnOfNoise(std::span<const NoisyMovie> noisy) {
  for (const auto& [product, layer] : noisy) {
    UMBRA_LOG_WARNING(kCore,
                      "encode: no frame of {} has the layer '{}', so its movie "
                      "shows '{}' with its noise; run umbra denoise to take it "
                      "out",
                      product, denoise::kDenoiseLayer, layer);
  }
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

// The movies of `request`, named and checked before any frame is read.
struct NamedEncode {
  // The name of the RenderSettings prim, as the dry run's line holds it.
  std::string settings_name;
  // The settings' directory, the parent of the run directories.
  std::filesystem::path settings;
  // The movies, without their frames.
  std::vector<NamedMovie> movies;
};

// Reads the scene's render settings, and names and checks its movies, as
// NameMovies does. It reads no run directory and no frame. On failure, it
// reports the error and returns the exit status. Settings that the name does
// not choose, a product whose file leads out of the run directory, and refused
// movies are usage errors. A scene or file that cannot be read is a failure.
std::expected<NamedEncode, int> NameEncode(const EncodeRequest& request) {
  auto plan = ReadScenePlan(request.scene, request.settings);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  if (auto checked = coordinator::directory::CheckProductFiles(plan->products);
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  std::filesystem::path settings = coordinator::directory::SettingsDirectory(
      request.root, request.scene, plan->settings);
  auto movies = NameMovies(*plan, request.scene, settings, request.existing);
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  return NamedEncode{
      .settings_name = std::move(plan->settings),
      .settings = std::move(settings),
      .movies = *std::move(movies),
  };
}

// Says that a stop signal stopped the encode before it encoded a movie, and
// returns kExitStopped. Nothing is written.
int StoppedInPlan() {
  UMBRA_LOG_WARNING(kCore,
                    "encode: stopped before any movie was encoded; nothing is "
                    "written, and the same command encodes them");
  return kExitStopped;
}

// The plan of `request`. PlanEncode names and checks the movies (NameEncode).
// It finds the run directories, and each product's frames in them. Frames that
// are not finished take part with their images so far, and a warning counts
// them. It checks all of them before anything is encoded. On failure,
// PlanEncode reports the error and returns the exit status. Refused runs or
// frames are usage errors, and a file that cannot be read is a failure. Once
// `stop` is requested, PlanEncode ends after its step in progress, says so, and
// returns kExitStopped.
std::expected<EncodePlan, int> PlanEncode(const EncodeRequest& request,
                                          const std::stop_token& stop) {
  const auto named = NameEncode(request);
  if (!named.has_value()) {
    return std::unexpected(named.error());
  }
  if (stop.stop_requested()) {
    return std::unexpected(StoppedInPlan());
  }
  const auto runs = coordinator::directory::RunsOfFrames(
      named->settings, request.root,
      SceneCommand("render", request.scene, request.settings, request.root));
  if (!runs.has_value()) {
    return std::unexpected(Refused(runs.error()));
  }
  if (stop.stop_requested()) {
    return std::unexpected(StoppedInPlan());
  }
  auto movies = FindMovieFrames(named->movies, named->settings, *runs);
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  auto read = ReadSequences(*movies, request.layer);
  if (!read.has_value()) {
    return std::unexpected(Refused(read.error()));
  }
  if (stop.stop_requested()) {
    return std::unexpected(StoppedInPlan());
  }
  WarnOfUnfinished(UnfinishedIn(*runs));
  WarnOfNoise(read->noisy);
  return EncodePlan{
      .settings = named->settings,
      .movies = std::move(*movies),
      .sequences = std::move(read->sequences),
  };
}

// `path` as an absolute, normal path, or as it is when it has none.
std::string AbsoluteText(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::path absolute = std::filesystem::absolute(path, error);
  return error ? path.string() : absolute.lexically_normal().string();
}

// The line that `umbra encode --dry-run` prints for `request`, whose movies are
// `named`. It holds umbra's version and commit, the scene's name, the settings'
// name, the settings' directory and the file of each movie, both as absolute
// paths.
base::bridge::json::Value DryRunLine(const EncodeRequest& request,
                                     const NamedEncode& named) {
  base::bridge::json::Array movies;
  for (const NamedMovie& movie : named.movies) {
    movies.emplace_back(AbsoluteText(movie.file));
  }
  std::string scene = std::filesystem::path(request.scene).stem().string();
  base::core::Build build = base::core::ThisBuild();
  return base::bridge::json::Object{
      {.name = "version", .value = std::move(build.version)},
      {.name = "commit", .value = std::move(build.commit)},
      {.name = "scene", .value = std::move(scene)},
      {.name = "settings", .value = named.settings_name},
      {.name = "directory", .value = AbsoluteText(named.settings)},
      {.name = "movies", .value = std::move(movies)},
  };
}

// Runs `umbra encode --dry-run` for `request`. It names and checks the movies
// as the encode does before it reads a frame, and prints DryRunLine on stdout.
// It writes nothing. Returns 0 when the checks pass, 2 with the error reported
// when they do not, and 1 when the line fails to serialize.
int DryRun(const EncodeRequest& request) {
  const auto named = NameEncode(request);
  if (!named.has_value()) {
    return kExitUsage;
  }
  const auto line = base::bridge::json::Serialize(DryRunLine(request, *named));
  if (!line.has_value()) {
    return Failure(line.error());
  }
  std::print(stdout, "{}\n", *line);
  return kExitSuccess;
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
// failed, or the movie that a stop stopped, if one did.
struct EncodedMovies {
  // The figures of each movie written, in order.
  std::vector<umbra::movie::EncodedMovie> written;
  // The error of the movie that failed, or none.
  std::optional<Error> failure;
  // The file of the movie that a stop request stopped, or none.
  std::optional<std::filesystem::path> stopped;
};

// Encodes every movie of `plan`, in order, and keeps the figures of each as it
// completes. Ends at the first movie that fails, or that `stop` stops, with
// the movies before it.
EncodedMovies EncodeMovies(const EncodePlan& plan,
                           const std::stop_token& stop) {
  EncodedMovies movies;
  for (const auto& [movie, sequence] :
       std::views::zip(plan.movies, plan.sequences)) {
    const auto encoded = CreateMovieDirectory(movie.file).and_then([&] {
      return umbra::movie::Encode(sequence, movie.file.string(), stop);
    });
    if (!encoded.has_value()) {
      movies.failure = encoded.error();
      return movies;
    }
    if (std::holds_alternative<umbra::movie::Stopped>(*encoded)) {
      movies.stopped = movie.file;
      return movies;
    }
    const auto& written = std::get<umbra::movie::Encoded>(*encoded);
    LogEncoded(movie.file, sequence, written);
    movies.written.push_back(
        umbra::movie::EncodedMovieOf(movie, sequence, written, plan.settings,
                                     std::chrono::system_clock::now()));
  }
  return movies;
}

// The exit status of `movies`, whose figures `recorded` wrote. A failure
// returns 1, and a stop kExitStopped, each after it reports why. A file of
// figures that cannot be written is a failure too.
int EndOf(const EncodePlan& plan, const EncodedMovies& movies,
          const std::expected<void, Error>& recorded) {
  if ((movies.failure.has_value() || movies.stopped.has_value()) &&
      !recorded.has_value()) {
    UMBRA_LOG_ERROR(kCore, "encode: {}", recorded.error().message());
  }
  if (movies.failure.has_value()) {
    return Failure(*movies.failure);
  }
  if (movies.stopped.has_value()) {
    UMBRA_LOG_WARNING(kCore,
                      "encode: stopped before '{}' was complete; {} of {} "
                      "movies are written, and the same command with "
                      "--overwrite encodes them all again",
                      movies.stopped->string(), movies.written.size(),
                      plan.movies.size());
    return kExitStopped;
  }
  if (!recorded.has_value()) {
    return Failure(
        Error(recorded.error().code(),
              std::format("encode: {}", recorded.error().message())));
  }
  return kExitSuccess;
}

}  // namespace

int Encode(const cli::ParsedCommand& encode) {
  const auto request = ParseEncode(encode);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (encode.Count("dry-run") > 0) {
    if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
      return Failure(initialized.error());
    }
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
  const auto plan = PlanEncode(*request, watch.stop());
  if (!plan.has_value()) {
    return plan.error();
  }
  const EncodedMovies movies = EncodeMovies(*plan, watch.stop());
  // A stop before the first movie is complete writes nothing, as a refusal.
  const bool is_stopped_before_any =
      movies.stopped.has_value() && movies.written.empty();
  return EndOf(*plan, movies,
               is_stopped_before_any ? std::expected<void, Error>()
                                     : umbra::movie::WriteEncodeStats(
                                           plan->settings, movies.written));
}

}  // namespace umbra::commands
