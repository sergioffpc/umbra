// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frames of a plan are denoised. include/umbra/denoise/denoise.h says
// what a denoise keeps of a frame's file, and why it checks the file before it
// replaces it.
//
// For each frame:
// 1. Note the file's stamp: its device and inode, which name the file on its
//    disk, its size, and the times of its last changes.
// 2. Read the header, for the size of the image, and the color, the albedo
//    and the normal. A color without an alpha takes an alpha of 1.
// 3. Denoise the images, in a phase of their own.
// 4. Add the umbraDenoise layer and the device attribute to the file. Its
//    temporary file is checked against the stamp before the rename. A stamp
//    that differs, or a file that has gone, counts the frame as changed.
//
// Several denoisers share the frames through an atomic counter, the index of
// the next frame to take. Each runs on a thread of its own, and adds its
// frames to the summary under a lock, once per frame. A failure raises a flag
// that the others read before they take a frame. A stop request is read there
// too, and the frames that no denoiser took are counted as left.

#include "umbra/denoise/denoise.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/shared/metric/device_kind.h"

namespace umbra::denoise {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;

// What tells one file from another at the same path, as stat gives it. A file
// that a rename put in place has another inode. A file written in place has
// another size or another time of its last change.
struct FileStamp {
  // The device that holds the file.
  dev_t device{};
  // The file's number on that device.
  ino_t inode{};
  // Its size.
  base::quantity::Bytes size;
  // The time of the last change of its content, since the epoch.
  std::chrono::nanoseconds modified{};
  // The time of the last change of its content or its attributes, since the
  // epoch.
  std::chrono::nanoseconds changed{};

  // Whether two stamps are of the same file, unchanged.
  friend bool operator==(const FileStamp&, const FileStamp&) = default;
};

// The time `time`, as stat gives it, since the epoch.
std::chrono::nanoseconds SinceEpoch(const timespec& time) {
  return std::chrono::seconds(time.tv_sec) +
         std::chrono::nanoseconds(time.tv_nsec);
}

// The stamp of the file at `file`. Fails with kNotFound when it does not
// exist, and with kUnavailable when stat fails otherwise.
std::expected<FileStamp, Error> StampOf(const std::filesystem::path& file) {
  struct stat status {};
  if (stat(file.c_str(), &status) != 0) {
    const int error = errno;
    return std::unexpected(
        Error(error == ENOENT ? ErrorCode::kNotFound : ErrorCode::kUnavailable,
              std::format("cannot read '{}': {}", file.string(),
                          std::system_category().message(error))));
  }
  return FileStamp{
      .device = status.st_dev,
      .inode = status.st_ino,
      .size = base::quantity::Bytes(static_cast<std::uint64_t>(status.st_size)),
      .modified = SinceEpoch(status.st_mtim),
      .changed = SinceEpoch(status.st_ctim),
  };
}

// The error of a file that is no longer the one that was read.
Error Changed(const std::filesystem::path& file) {
  return {ErrorCode::kFailedPrecondition,
          std::format("'{}' changed during its denoise", file.string())};
}

// Checks that the file at `file` still has the stamp `stamp`. Fails with
// kFailedPrecondition when it has another, or has gone.
std::expected<void, Error> CheckStamp(const std::filesystem::path& file,
                                      const FileStamp& stamp) {
  const auto now = StampOf(file);
  if (!now.has_value() || *now != stamp) {
    return std::unexpected(Changed(file));
  }
  return {};
}

// The images of a frame, read from its file, and the memory of its output.
struct FrameImages {
  // The width and the height of the data window.
  base::math::Vector2i<base::math::Raster> size;
  // The color, four floats per pixel.
  std::vector<float> color;
  // The albedo, three floats per pixel.
  std::vector<float> albedo;
  // The normal, three floats per pixel.
  std::vector<float> normal;
  // The denoised color, four floats per pixel.
  std::vector<float> output;
  // The channels of the umbraDenoise layer, those of the color: R, G, B and
  // A, or R, G and B for a color without an alpha.
  std::vector<std::string_view> channels;
};

// `rgb`, three floats per pixel, with an alpha of 1 after each pixel.
std::vector<float> WithOpaqueAlpha(std::span<const float> rgb) {
  std::vector<float> rgba;
  rgba.reserve(rgb.size() / 3 * 4);
  for (std::size_t pixel = 0; pixel + 3 <= rgb.size(); pixel += 3) {
    const std::span<const float> color = rgb.subspan(pixel, 3);
    rgba.insert(rgba.end(), color.begin(), color.end());
    rgba.push_back(1.0F);
  }
  return rgba;
}

// Reads the color of `frame`, four floats per pixel, into `images`, with the
// names of its channels.
std::expected<void, Error> ReadColor(
    const PlannedFrame& frame, const base::bridge::oiio::ExrHeader& header,
    FrameImages& images) {
  static constexpr std::array<std::string_view, 4> kRgba{"R", "G", "B", "A"};
  const auto layer =
      std::ranges::find(header.layers, frame.layers.color,
                        &base::bridge::oiio::ExrHeaderLayer::name);
  const bool has_alpha = layer != header.layers.end() &&
                         std::ranges::contains(layer->channels, "A");
  const std::span<const std::string_view> names =
      has_alpha ? std::span<const std::string_view>(kRgba)
                : std::span<const std::string_view>(kRgba).first(3);
  auto color = base::bridge::oiio::ReadExrLayer(frame.file.string(),
                                                frame.layers.color, names);
  if (!color.has_value()) {
    return std::unexpected(color.error());
  }
  images.color = has_alpha ? std::move(*color) : WithOpaqueAlpha(*color);
  images.channels.assign(names.begin(), names.end());
  return {};
}

// Reads the images of `frame`, whose file has `header`. Fails with
// kUnavailable or kInvalidArgument, as base::bridge::oiio::ReadExrLayer does.
std::expected<FrameImages, Error> ReadImages(
    const PlannedFrame& frame, const base::bridge::oiio::ExrHeader& header) {
  static constexpr std::array<std::string_view, 3> kRgb{"R", "G", "B"};
  static constexpr std::array<std::string_view, 3> kXyz{"X", "Y", "Z"};
  FrameImages images{
      .size = {header.data_size.at(0), header.data_size.at(1)},
      .color = {},
      .albedo = {},
      .normal = {},
      .output = {},
      .channels = {},
  };
  if (auto read = ReadColor(frame, header, images); !read.has_value()) {
    return std::unexpected(read.error());
  }
  auto albedo = base::bridge::oiio::ReadExrLayer(frame.file.string(),
                                                 frame.layers.albedo, kRgb);
  auto normal = base::bridge::oiio::ReadExrLayer(frame.file.string(),
                                                 frame.layers.normal, kXyz);
  if (!albedo.has_value()) {
    return std::unexpected(albedo.error());
  }
  if (!normal.has_value()) {
    return std::unexpected(normal.error());
  }
  images.albedo = std::move(*albedo);
  images.normal = std::move(*normal);
  images.output.assign(images.color.size(), 0.0F);
  return images;
}

// The denoised color of `images` with the channels of their color: all four,
// or R, G and B alone.
std::vector<float> LayerPixels(const FrameImages& images) {
  if (images.channels.size() == 4) {
    return images.output;
  }
  std::vector<float> rgb;
  rgb.reserve(images.output.size() / 4 * 3);
  const std::span<const float> output = images.output;
  for (std::size_t pixel = 0; pixel + 4 <= output.size(); pixel += 4) {
    const std::span<const float> color = output.subspan(pixel, 3);
    rgb.insert(rgb.end(), color.begin(), color.end());
  }
  return rgb;
}

// Where a frame stands among the frames of a denoise: the third of 24.
struct FramePosition {
  // Its index, counted from 0.
  base::quantity::FrameIndex index;
  // How many frames the denoise has.
  FrameCount count;
};

// Denoises `images` of `frame`, at `position`, with `denoise`, in the phase
// "Denoising <file> (3 of 24)". Fails with the denoiser's error, the file
// named.
std::expected<void, Error> DenoiseImages(const PlannedFrame& frame,
                                         const FramePosition& position,
                                         FrameImages& images,
                                         const DenoiseFunction& denoise) {
  const auto pixels = static_cast<std::uint64_t>(images.size.x()) *
                      static_cast<std::uint64_t>(images.size.y());
  base::diagnostic::ProgressPhase phase(
      std::format("Denoising {} ({} of {})", frame.file.string(),
                  position.index.Value() + 1, position.count.Value()),
      "pixels", pixels);
  if (auto denoised = denoise(
          {
              .size = images.size,
              .color = images.color,
              .albedo = images.albedo,
              .normal = images.normal,
              .output = images.output,
          },
          phase);
      !denoised.has_value()) {
    return std::unexpected(Error(denoised.error().code(),
                                 std::format("{}: {}", frame.file.string(),
                                             denoised.error().message())));
  }
  static_cast<void>(phase.Finish());
  return {};
}

// Writes the denoised `images` of `frame` into its file, with the device
// attribute of `kind`, unless the file no longer has `stamp`.
std::expected<FrameOutcome, Error> WriteLayer(const PlannedFrame& frame,
                                              const FrameImages& images,
                                              const FileStamp& stamp,
                                              shared::metric::DeviceKind kind) {
  const std::vector<float> pixels = LayerPixels(images);
  const std::array attributes{
      base::bridge::oiio::ExrAttribute{
          .name = kDenoiseDeviceAttribute,
          .value = shared::metric::DeviceKindName(kind),
      },
  };
  const auto written = base::bridge::oiio::AddExrLayer({
      .file = frame.file.string(),
      .layer =
          {
              .name = kDenoiseLayer,
              .channels = images.channels,
              .format = frame.format,
              .pixels = pixels,
          },
      .attributes = attributes,
      .check = [&] { return CheckStamp(frame.file, stamp); },
  });
  if (written.has_value()) {
    return FrameOutcome::kDenoised;
  }
  if (written.error().code() == ErrorCode::kFailedPrecondition ||
      written.error().code() == ErrorCode::kNotFound) {
    return FrameOutcome::kChanged;
  }
  return std::unexpected(written.error());
}

// Denoises `frame` into its file, on a device of `kind`. See DenoiseFrames.
std::expected<FrameOutcome, Error> DenoiseFrame(
    const PlannedFrame& frame, const FramePosition& position,
    const DenoiseFunction& denoise, shared::metric::DeviceKind kind) {
  const auto stamp = StampOf(frame.file);
  if (!stamp.has_value()) {
    if (stamp.error().code() == ErrorCode::kNotFound) {
      return FrameOutcome::kNotFound;
    }
    return std::unexpected(stamp.error());
  }
  const auto header = base::bridge::oiio::ReadExrHeader(frame.file.string());
  if (!header.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, std::string(header.error().message())));
  }
  auto images = ReadImages(frame, *header);
  if (!images.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, std::string(images.error().message())));
  }
  if (auto denoised = DenoiseImages(frame, position, *images, denoise);
      !denoised.has_value()) {
    return std::unexpected(denoised.error());
  }
  return WriteLayer(frame, *images, *stamp, kind);
}

// Counts the `outcome` of a frame in the state `state` into `summary`.
void Count(FrameOutcome outcome, FrameState state, DenoiseSummary& summary) {
  switch (outcome) {
    case FrameOutcome::kChanged:
      summary.changed += FrameCount(1);
      return;
    case FrameOutcome::kNotFound:
      summary.not_found += FrameCount(1);
      return;
    case FrameOutcome::kDenoised:
      summary.denoised += FrameCount(1);
      if (state == FrameState::kUnfinished) {
        summary.unfinished += FrameCount(1);
      }
      return;
  }
}

// The result of `frame`, which ended as `outcome` after `time`, on a device of
// `kind`.
FrameResult ResultOf(const PlannedFrame& frame, FrameOutcome outcome,
                     shared::metric::DeviceKind kind,
                     std::chrono::duration<double> time) {
  return {
      .product = frame.product,
      .time_code = frame.time_code,
      .state = frame.state,
      .outcome = outcome,
      .device = kind,
      .time = time,
  };
}

// What the denoisers of one denoise share.
struct SharedFrames {
  // The frames.
  std::span<const PlannedFrame> frames;
  // The kind of the denoisers' device.
  shared::metric::DeviceKind kind = shared::metric::DeviceKind::kCpu;
  // The index of the next frame to take.
  std::atomic<std::size_t> next{0};
  // Whether a denoiser failed, so that the others take no frame.
  std::atomic<bool> failed{false};
  // Requested when the denoise is to stop, so that no denoiser takes a frame.
  std::stop_token stop;
  // Guards `summary`, `results` and `error`.
  std::mutex mutex;
  // What the frames denoised so far did.
  DenoiseSummary summary;
  // The result of each frame taken, at the frame's index in `frames`, so that
  // the summary lists them in the order of the plan whatever denoiser took
  // them.
  std::vector<std::optional<FrameResult>> results;
  // The first failure, if any.
  std::optional<Error> error;
};

// Notes in `shared`, whose mutex the caller holds, that a denoiser failed with
// `error`. The first failure is the one that the denoise returns.
void Fail(SharedFrames& shared, const Error& error) {
  if (!shared.error.has_value()) {
    shared.error =
        Error(error.code(), std::format("denoise: {}", error.message()));
  }
  shared.failed.store(true);
}

// Denoises the frames of `shared` with `denoise`, one after another, until
// none is left, a denoiser fails or a stop is requested.
void TakeFrames(SharedFrames& shared, const DenoiseFunction& denoise) {
  const FrameCount count(static_cast<FrameCount::Rep>(shared.frames.size()));
  while (!shared.failed.load() && !shared.stop.stop_requested()) {
    const std::size_t index = shared.next.fetch_add(1);
    if (index >= shared.frames.size()) {
      return;
    }
    const PlannedFrame& frame = shared.frames.subspan(index, 1).front();
    // A plan holds fewer frames than a FrameCount counts: a run's frames are
    // FrameCounts too.
    const FramePosition position{
        .index = base::quantity::FrameIndex(
            static_cast<base::quantity::FrameIndex::Rep>(index)),
        .count = count,
    };
    const auto frame_start = std::chrono::steady_clock::now();
    const auto outcome = DenoiseFrame(frame, position, denoise, shared.kind);
    const auto time = std::chrono::steady_clock::now() - frame_start;
    const std::scoped_lock lock(shared.mutex);
    if (!outcome.has_value()) {
      Fail(shared, outcome.error());
      return;
    }
    Count(*outcome, frame.state, shared.summary);
    shared.results.at(index) = ResultOf(frame, *outcome, shared.kind, time);
  }
}

// Runs a thread for each of `functions`, which takes the frames of `shared`,
// and waits for them all.
void TakeFramesOnThreads(SharedFrames& shared,
                         std::span<const DenoiseFunction> functions) {
  std::vector<std::jthread> threads;
  threads.reserve(functions.size());
  for (const DenoiseFunction& denoise : functions) {
    threads.emplace_back([&shared, &denoise] {
      base::thread::ConfigureThread("denoise");
      TakeFrames(shared, denoise);
    });
  }
}

}  // namespace

std::expected<DenoiseSummary, Error> DenoiseFrames(
    std::span<const PlannedFrame> frames, const Denoisers& denoisers,
    const std::stop_token& stop) {
  const auto start = std::chrono::steady_clock::now();
  SharedFrames shared;
  shared.frames = frames;
  shared.kind = denoisers.kind;
  shared.stop = stop;
  shared.results.resize(frames.size());
  if (denoisers.functions.size() == 1) {
    TakeFrames(shared, denoisers.functions.front());
  } else {
    TakeFramesOnThreads(shared, denoisers.functions);
  }
  if (shared.error.has_value()) {
    return std::unexpected(*std::move(shared.error));
  }
  shared.summary.time = std::chrono::steady_clock::now() - start;
  shared.summary.results.reserve(frames.size());
  for (std::optional<FrameResult>& result : shared.results) {
    if (result.has_value()) {
      shared.summary.results.push_back(*std::move(result));
    } else {
      shared.summary.left += FrameCount(1);
    }
  }
  return std::move(shared.summary);
}

std::expected<DenoiseSummary, Error> DenoiseFrames(
    std::span<const PlannedFrame> frames, const DenoiseFunction& denoise,
    const std::stop_token& stop) {
  const std::array functions{denoise};
  return DenoiseFrames(frames,
                       {
                           .kind = shared::metric::DeviceKind::kCpu,
                           .functions = functions,
                       },
                       stop);
}

}  // namespace umbra::denoise
