// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra encode` plans and encodes its movies. See
// apps/umbra/commands/encode.h for the steps.
//
// How SIGTERM stops the encode. A signal interrupts a thread anywhere, so the
// function that handles it may touch nothing but a lock-free atomic. But
// movie::Encode stops through a stop token. So there are two parts:
//
// 1. The handler of SIGTERM sets a flag, once. It resets as it runs, so a
//    second SIGTERM has its default action, and ends the process at once.
// 2. A thread watches the flag, and requests the stop of the token that the
//    encode of each movie looks at before each frame.
//
// SIGINT keeps its default action, and ends the process at once too.

#include "commands/encode.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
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
#include <thread>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "movies.h"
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

// The plan of `request`. PlanEncode names and checks the movies (NameEncode).
// It finds the run directories, and each product's frames in them. Frames that
// are not finished take part with their images so far, and a warning counts
// them. It checks all of them before anything is encoded. On failure,
// PlanEncode reports the error and returns the exit status. Refused runs or
// frames are usage errors, and a file that cannot be read is a failure.
std::expected<EncodePlan, int> PlanEncode(const EncodeRequest& request) {
  const auto named = NameEncode(request);
  if (!named.has_value()) {
    return std::unexpected(named.error());
  }
  const auto runs = coordinator::directory::RunsOfFrames(
      named->settings, request.root,
      SceneCommand("render", request.scene, request.settings, request.root));
  if (!runs.has_value()) {
    return std::unexpected(Refused(runs.error()));
  }
  auto movies = FindMovieFrames(named->movies, named->settings, *runs);
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  auto sequences = ReadSequences(*movies, request.layer);
  if (!sequences.has_value()) {
    return std::unexpected(Refused(sequences.error()));
  }
  WarnOfUnfinished(UnfinishedIn(*runs));
  return EncodePlan{
      .settings = named->settings,
      .movies = std::move(*movies),
      .sequences = std::move(*sequences),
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
    movies.emplace_back(AbsoluteText(movie.movie.file));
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

// Whether SIGTERM asks the encode to stop. The handler sets it, and the
// watcher of WatchStop reads it. A signal handler reaches nothing but a global.
// A lock-free atomic is both async-signal-safe and safe across threads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

// The handler of SIGTERM, which asks the encode to stop.
void RequestStop(int /*signal*/) { stop_requested.store(true); }

// How often the watcher looks for a stop request.
constexpr std::chrono::milliseconds kStopPoll{10};

// Has SIGTERM stop the encode, once. The handler resets as it runs, so a
// second SIGTERM ends umbra at once, as the default action does. SA_RESTART
// resumes the system calls that the signal interrupts. Fails with kUnavailable
// when the system refuses the handler.
std::expected<void, Error> HandleStopSignal() {
  struct sigaction action{};
  action.sa_handler = RequestStop;
  sigemptyset(&action.sa_mask);
  action.sa_flags = static_cast<int>(SA_RESETHAND | SA_RESTART);
  if (sigaction(SIGTERM, &action, nullptr) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot handle SIGTERM: {}",
                          std::system_category().message(errno))));
  }
  return {};
}

// Requests the stop of `stop` once SIGTERM sets stop_requested. It looks every
// kStopPoll, until `watching` asks it to end.
void WatchStop(const std::stop_token& watching, std::stop_source stop) {
  while (!watching.stop_requested()) {
    if (stop_requested.load()) {
      stop.request_stop();
      return;
    }
    std::this_thread::sleep_for(kStopPoll);
  }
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
// completes. Ends at the first movie that fails or that SIGTERM stops, with the
// movies before it.
EncodedMovies EncodeMovies(const EncodePlan& plan) {
  const std::stop_source stop;
  const std::jthread watcher(
      [stop](const std::stop_token& watching) { WatchStop(watching, stop); });
  EncodedMovies movies;
  for (const auto& [movie, sequence] :
       std::views::zip(plan.movies, plan.sequences)) {
    const auto encoded = CreateMovieDirectory(movie.file).and_then([&] {
      return umbra::movie::Encode(sequence, movie.file.string(),
                                  stop.get_token());
    });
    if (!encoded.has_value()) {
      movies.failure = encoded.error();
      return movies;
    }
    if (!encoded->has_value()) {
      movies.stopped = movie.file;
      return movies;
    }
    LogEncoded(movie.file, sequence, **encoded);
    movies.written.push_back(
        umbra::movie::EncodedMovieOf(movie, sequence, **encoded, plan.settings,
                                     std::chrono::system_clock::now()));
  }
  return movies;
}

// The exit status of `movies`, whose figures `recorded` wrote. A failure
// returns 1, and a stop 75, each after it reports why. A file of figures that
// cannot be written is a failure too.
int EndOf(const EncodePlan& plan, const EncodedMovies& movies,
          const std::expected<void, Error>& recorded) {
  if (movies.failure.has_value() || movies.stopped.has_value()) {
    if (!recorded.has_value()) {
      UMBRA_LOG_ERROR(kCore, "encode: {}", recorded.error().message());
    }
  }
  if (movies.failure.has_value()) {
    return Failure(*movies.failure);
  }
  if (movies.stopped.has_value()) {
    UMBRA_LOG_WARNING(kCore,
                      "encode: SIGTERM stopped it before '{}' was complete; "
                      "{} of {} movies are written, and the same command "
                      "with --overwrite encodes them all again",
                      movies.stopped->string(), movies.written.size(),
                      plan.movies.size());
    return kExitSuspended;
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
  const bool is_dry_run = encode.Count("dry-run") > 0;
  if (!is_dry_run) {
    if (auto handled = HandleStopSignal(); !handled.has_value()) {
      return Failure(handled.error());
    }
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  if (is_dry_run) {
    return DryRun(*request);
  }
  const auto plan = PlanEncode(*request);
  if (!plan.has_value()) {
    return plan.error();
  }
  const EncodedMovies movies = EncodeMovies(*plan);
  return EndOf(*plan, movies,
               umbra::movie::WriteEncodeStats(plan->settings, movies.written));
}

}  // namespace umbra::commands
