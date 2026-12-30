// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the denoise of the frames on disk (include/umbra/denoise/denoise.h).
// Each test writes small frames' files, and denoises them with a stand-in for
// the denoiser: it halves the color, and keeps its alpha. So the tests know
// the result, and run without Open Image Denoise. DenoiseFrames is right when:
// - it adds the umbraDenoise layer to a frame's file, with the denoiser's
//   result, and every other layer and attribute reads back with its value;
// - it writes the kind of device that denoised the frame;
// - a second denoise replaces the layer, and leaves one;
// - a color without an alpha gives a layer of R, G and B;
// - it counts a frame that is not finished apart;
// - it gives each frame's result, in the order of the frames: its product,
//   its time code, its state, what happened to it, its device and its time;
// - a file that changes during its denoise keeps its new content, and the
//   frame counts as changed;
// - a file that is gone when its denoise starts counts as not found;
// - each frame's phase names its file and its place among the frames;
// - a denoiser that fails ends the denoise, names the file, and leaves the
//   frames before it denoised;
// - several denoisers share the frames, each frame denoised once, and the file
//   records the kind of their device;
// - a denoiser that fails among several ends the denoise: the others finish
//   the frame that each holds, and take no other;
// - a stop request finishes and writes the frame in progress, starts no other,
//   and counts the frames left, which the plan of the next command holds;
// - a stop among several denoisers leaves the frames that none took, each
//   frame either denoised or left.

#include "umbra/denoise/denoise.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <latch>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "../base/diagnostic/diagnostics_capture.h"
#include "../coordinator/checkpoint/scratch_directory.h"
#include "frame_files.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/denoise/denoise_plan.h"

namespace umbra::denoise {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::testing::ProgressCapture;
using ::umbra::base::diagnostic::testing::ProgressEvent;
using ::umbra::base::quantity::FrameCount;
using ::umbra::coordinator::checkpoint::ScratchDirectory;

// The stand-in for the denoiser: each output pixel is the color halved, with
// the color's alpha. It counts every pixel into the phase.
std::expected<void, Error> Halve(
    const coordinator::image::DenoiseImages& images,
    base::diagnostic::ProgressPhase& phase) {
  for (std::size_t index = 0; index < images.color.size(); ++index) {
    const bool is_alpha = index % 4 == 3;
    images.output.subspan(index, 1).front() =
        images.color.subspan(index, 1).front() * (is_alpha ? 1.0F : 0.5F);
  }
  phase.Add(images.color.size() / 4);
  return {};
}

// The frame at `file` to denoise, of the layers that WriteFrame writes.
PlannedFrame FrameAt(const std::filesystem::path& file,
                     FrameState state = FrameState::kFinished) {
  return {
      .product = "/Render/beauty",
      .file = file,
      .layers = {.color = "color", .albedo = "albedo", .normal = "normal"},
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .state = state,
      .time_code = base::quantity::TimeCode(1.0),
  };
}

// The channels `channels` of `layer` in `file`, as floats.
std::vector<float> Read(const std::filesystem::path& file,
                        std::string_view layer,
                        std::span<const std::string_view> channels) {
  auto read = base::bridge::oiio::ReadExrLayer(file.string(), layer, channels);
  EXPECT_TRUE(read.has_value()) << read.error().message();
  return read.value_or(std::vector<float>());
}

// The attribute `name` of `file`'s header, if it has one.
std::optional<base::bridge::oiio::ExrReadAttribute> AttributeOf(
    const std::filesystem::path& file, std::string_view name) {
  const auto header = base::bridge::oiio::ReadFirstPartHeader(file.string());
  EXPECT_TRUE(header.has_value()) << header.error().message();
  if (!header.has_value()) {
    return std::nullopt;
  }
  for (const base::bridge::oiio::ExrReadAttribute& attribute :
       header->attributes) {
    if (attribute.name == name) {
      return attribute;
    }
  }
  return std::nullopt;
}

// The R, G, B and A channels.
constexpr std::array<std::string_view, 4> kRgba{"R", "G", "B", "A"};

// Tests with a directory of their own.
class DenoiseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto& initialized = InitializeOnce();
    ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
  }

  // The path of `name` in the test's directory.
  [[nodiscard]] std::filesystem::path PathOf(std::string_view name) const {
    return scratch_.path() / name;
  }

 private:
  // The directory, removed with the test.
  ScratchDirectory scratch_;
};

// The file gains the umbraDenoise layer, the color halved. The color, the
// albedo, the normal and the depth, and the passes attribute, read back with
// the values that they had. The device attribute says cpu.
TEST_F(DenoiseTest, AddsTheLayerAndKeepsTheRestOfTheFile) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  WriteFrame(file, 1.0);
  const std::array frames{FrameAt(file)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->denoised, FrameCount(1));
  EXPECT_EQ(summary->changed, FrameCount());
  const std::vector<float> color = PixelsOf(0, 4, 1.0);
  std::vector<float> halved = color;
  for (std::size_t index = 0; index < halved.size(); ++index) {
    if (index % 4 != 3) {
      halved.at(index) *= 0.5F;
    }
  }
  EXPECT_EQ(Read(file, kDenoiseLayer, kRgba), halved);
  EXPECT_EQ(Read(file, "color", kRgba), color);
  EXPECT_EQ(Read(file, "albedo", std::span(kRgba).first(3)),
            PixelsOf(1, 3, 1.0));
  const std::array<std::string_view, 3> xyz{"X", "Y", "Z"};
  EXPECT_EQ(Read(file, "normal", xyz), PixelsOf(2, 3, 1.0));
  const std::array<std::string_view, 1> depth{"Z"};
  EXPECT_EQ(Read(file, "depth", depth), PixelsOf(3, 1, 1.0));
  const auto passes = AttributeOf(file, "umbra:passes");
  ASSERT_TRUE(passes.has_value());
  EXPECT_EQ(passes->value, (decltype(passes->value)(std::int32_t{kPasses})));
  const auto device = AttributeOf(file, kDenoiseDeviceAttribute);
  ASSERT_TRUE(device.has_value());
  EXPECT_EQ(device->value, (decltype(device->value)(std::string("cpu"))));
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->time_code, base::quantity::TimeCode(1.0));
  EXPECT_FALSE(std::filesystem::exists(file.string() + ".tmp"));
}

// A second denoise replaces the layer: the file holds one umbraDenoise layer,
// of four channels, and the result of the second.
TEST_F(DenoiseTest, ASecondDenoiseReplacesTheLayer) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  WriteFrame(file, 1.0, {.other = kDenoiseLayer});
  const std::array frames{FrameAt(file)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  ASSERT_TRUE(header.has_value());
  const auto layer = std::ranges::find(
      header->layers, kDenoiseLayer, &base::bridge::oiio::ExrHeaderLayer::name);
  ASSERT_NE(layer, header->layers.end());
  EXPECT_EQ(layer->channels.size(), 4U);
  EXPECT_EQ(Read(file, kDenoiseLayer, std::span(kRgba).first(1)).front(),
            PixelsOf(0, 4, 1.0).front() * 0.5F);
}

// A color without an alpha is denoised as opaque, and its layer has R, G and
// B.
TEST_F(DenoiseTest, AColorWithoutAlphaGivesALayerOfThreeChannels) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  WriteFrame(file, 1.0, {.color = {}});
  const std::vector<float> rgb = PixelsOf(0, 3, 1.0);
  const std::array<base::bridge::oiio::ExrLayer, 1> layers{{{
      .name = "color",
      .channels = std::span(kRgba).first(3),
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .pixels = rgb,
  }}};
  const auto added = base::bridge::oiio::AddExrLayer({.file = file.string(),
                                                      .layer = layers.front(),
                                                      .attributes = {},
                                                      .check = {}});
  ASSERT_TRUE(added.has_value()) << added.error().message();
  const std::array frames{FrameAt(file)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  ASSERT_TRUE(header.has_value());
  const auto layer = std::ranges::find(
      header->layers, kDenoiseLayer, &base::bridge::oiio::ExrHeaderLayer::name);
  ASSERT_NE(layer, header->layers.end());
  EXPECT_EQ(layer->channels, (std::vector<std::string>{"R", "G", "B"}));
}

// A frame that is not finished is denoised, and counted among the denoised
// and apart.
TEST_F(DenoiseTest, CountsAFrameThatIsNotFinishedApart) {
  const std::filesystem::path first = PathOf("beauty.0001.exr");
  const std::filesystem::path second = PathOf("beauty.0002.exr");
  WriteFrame(first, 1.0);
  WriteFrame(second, 2.0);
  const std::array frames{FrameAt(first),
                          FrameAt(second, FrameState::kUnfinished)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->denoised, FrameCount(2));
  EXPECT_EQ(summary->unfinished, FrameCount(1));
}

// Each frame has its result, in the order of the frames: the first denoised
// on the CPU, the second gone, the third not finished.
TEST_F(DenoiseTest, GivesEachFramesResult) {
  const std::filesystem::path first = PathOf("beauty.0001.exr");
  const std::filesystem::path gone = PathOf("beauty.0002.exr");
  const std::filesystem::path third = PathOf("beauty.0003.exr");
  WriteFrame(first, 1.0);
  WriteFrame(third, 3.0);
  std::array frames{FrameAt(first), FrameAt(gone),
                    FrameAt(third, FrameState::kUnfinished)};
  frames.at(1).time_code = base::quantity::TimeCode(2.0);
  frames.at(2).time_code = std::nullopt;

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  ASSERT_EQ(summary->results.size(), 3U);
  const FrameResult& denoised = summary->results.at(0);
  EXPECT_EQ(denoised.product, "/Render/beauty");
  EXPECT_EQ(denoised.time_code, base::quantity::TimeCode(1.0));
  EXPECT_EQ(denoised.state, FrameState::kFinished);
  EXPECT_EQ(denoised.outcome, FrameOutcome::kDenoised);
  EXPECT_EQ(denoised.device, contract::metric::DeviceKind::kCpu);
  EXPECT_GT(denoised.time, std::chrono::duration<double>::zero());
  EXPECT_EQ(summary->results.at(1).time_code, base::quantity::TimeCode(2.0));
  EXPECT_EQ(summary->results.at(1).outcome, FrameOutcome::kNotFound);
  EXPECT_EQ(summary->results.at(2).time_code, std::nullopt);
  EXPECT_EQ(summary->results.at(2).state, FrameState::kUnfinished);
  EXPECT_EQ(summary->results.at(2).outcome, FrameOutcome::kDenoised);
}

// A render writes the frame again while it is denoised. The command keeps the
// new file, without the layer, and counts the frame as changed.
TEST_F(DenoiseTest, KeepsAFileThatChangesDuringItsDenoise) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  WriteFrame(file, 1.0);
  const std::array frames{FrameAt(file)};
  const DenoiseFunction rewrite =
      [&file](const coordinator::image::DenoiseImages& images,
              base::diagnostic::ProgressPhase& phase) {
        WriteFrame(file, 7.0);
        return Halve(images, phase);
      };

  const auto summary = DenoiseFrames(frames, rewrite, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->changed, FrameCount(1));
  EXPECT_EQ(summary->denoised, FrameCount());
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->time_code, base::quantity::TimeCode(7.0));
  EXPECT_FALSE(
      std::ranges::contains(header->layers, kDenoiseLayer,
                            &base::bridge::oiio::ExrHeaderLayer::name));
  EXPECT_FALSE(std::filesystem::exists(file.string() + ".tmp"));
}

// The file of the first frame is gone before the denoise. It counts as not
// found, and the second frame is denoised.
TEST_F(DenoiseTest, AFileThatIsGoneCountsAsNotFound) {
  const std::filesystem::path gone = PathOf("beauty.0001.exr");
  const std::filesystem::path second = PathOf("beauty.0002.exr");
  WriteFrame(second, 2.0);
  const std::array frames{FrameAt(gone), FrameAt(second)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->not_found, FrameCount(1));
  EXPECT_EQ(summary->changed, FrameCount());
  EXPECT_EQ(summary->denoised, FrameCount(1));
}

// Each frame is a phase of its own, which names the file and the frame's place
// among the frames.
TEST_F(DenoiseTest, EachPhaseNamesItsFrameAndItsPlace) {
  const std::filesystem::path first = PathOf("beauty.0001.exr");
  const std::filesystem::path second = PathOf("beauty.0002.exr");
  WriteFrame(first, 1.0);
  WriteFrame(second, 2.0);
  const std::array frames{FrameAt(first), FrameAt(second)};
  const ProgressCapture shown;

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  std::vector<std::string> began;
  for (const ProgressEvent& event : shown.Events()) {
    if (event.kind == ProgressEvent::Kind::kBegan) {
      began.push_back(event.text);
    }
  }
  EXPECT_EQ(began, (std::vector<std::string>{
                       std::format("Denoising {} (1 of 2)", first.string()),
                       std::format("Denoising {} (2 of 2)", second.string()),
                   }));
}

// The denoiser fails at the second frame. The denoise ends with its error and
// the file's name, and the first frame keeps its layer.
TEST_F(DenoiseTest, AFailureEndsTheDenoiseAndKeepsTheFramesBefore) {
  const std::filesystem::path first = PathOf("beauty.0001.exr");
  const std::filesystem::path second = PathOf("beauty.0002.exr");
  WriteFrame(first, 1.0);
  WriteFrame(second, 2.0);
  const std::array frames{FrameAt(first), FrameAt(second)};
  int calls = 0;
  const DenoiseFunction failing =
      [&calls](const coordinator::image::DenoiseImages& images,
               base::diagnostic::ProgressPhase& phase)
      -> std::expected<void, Error> {
    if (++calls == 2) {
      return std::unexpected(Error(ErrorCode::kUnavailable, "out of memory"));
    }
    return Halve(images, phase);
  };

  const auto summary = DenoiseFrames(frames, failing, std::stop_token());

  ASSERT_FALSE(summary.has_value());
  EXPECT_EQ(summary.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(std::string(summary.error().message()).contains(second.string()))
      << summary.error().message();
  const auto header = base::bridge::oiio::ReadExrHeader(first.string());
  ASSERT_TRUE(header.has_value());
  EXPECT_TRUE(std::ranges::contains(header->layers, kDenoiseLayer,
                                    &base::bridge::oiio::ExrHeaderLayer::name));
}

// A file that cannot be read ends the denoise with kUnavailable.
TEST_F(DenoiseTest, AFileThatCannotBeReadIsAFailure) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  {
    std::ofstream junk(file);
    junk << "not an image";
  }
  const std::array frames{FrameAt(file)};

  const auto summary = DenoiseFrames(frames, Halve, std::stop_token());

  ASSERT_FALSE(summary.has_value());
  EXPECT_EQ(summary.error().code(), ErrorCode::kUnavailable);
}

// The files of the frames at `files`, each with the layers that WriteFrame
// writes, at the time codes 1, 2 and so on.
std::vector<PlannedFrame> FramesAt(
    std::span<const std::filesystem::path> files) {
  std::vector<PlannedFrame> frames;
  double time_code = 1.0;
  for (const std::filesystem::path& file : files) {
    WriteFrame(file, time_code);
    frames.push_back(FrameAt(file));
    time_code += 1.0;
  }
  return frames;
}

// Two denoisers on GPUs share six frames. The first holds its first frame
// until the second has denoised one, so both take frames. Each frame is
// denoised once, and its file says gpu.
TEST_F(DenoiseTest, SeveralDenoisersShareTheFrames) {
  std::vector<std::filesystem::path> files;
  for (int frame = 1; frame <= 6; ++frame) {
    files.push_back(PathOf(std::format("beauty.000{}.exr", frame)));
  }
  const std::vector<PlannedFrame> frames = FramesAt(files);
  std::mutex mutex;
  std::vector<float> seen;
  std::latch second_done(1);
  const auto record = [&](const coordinator::image::DenoiseImages& images,
                          base::diagnostic::ProgressPhase& phase) {
    {
      const std::scoped_lock lock(mutex);
      seen.push_back(images.color.front());
    }
    return Halve(images, phase);
  };
  bool first_waits = true;
  bool second_counts = true;
  const std::array<DenoiseFunction, 2> functions{
      [&](const coordinator::image::DenoiseImages& images,
          base::diagnostic::ProgressPhase& phase) {
        if (std::exchange(first_waits, false)) {
          second_done.wait();
        }
        return record(images, phase);
      },
      [&](const coordinator::image::DenoiseImages& images,
          base::diagnostic::ProgressPhase& phase) {
        auto denoised = record(images, phase);
        if (std::exchange(second_counts, false)) {
          second_done.count_down();
        }
        return denoised;
      },
  };

  const auto summary = DenoiseFrames(
      frames,
      {.kind = contract::metric::DeviceKind::kGpu, .functions = functions},
      std::stop_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->denoised, FrameCount(6));
  std::ranges::sort(seen);
  std::vector<float> expected;
  for (int frame = 1; frame <= 6; ++frame) {
    expected.push_back(PixelsOf(0, 4, frame).front());
  }
  EXPECT_EQ(seen, expected);
  for (const std::filesystem::path& file : files) {
    const auto device = AttributeOf(file, kDenoiseDeviceAttribute);
    ASSERT_TRUE(device.has_value());
    EXPECT_EQ(device->value, (decltype(device->value)(std::string("gpu"))));
  }
}

// The second of two denoisers fails at its first frame, while the first holds
// a frame of its own. The denoise fails, the first finishes its frame, which
// keeps its layer, and the frame that failed is left as it was.
TEST_F(DenoiseTest, AFailureAmongSeveralDenoisersEndsTheDenoise) {
  std::vector<std::filesystem::path> files;
  for (int frame = 1; frame <= 4; ++frame) {
    files.push_back(PathOf(std::format("beauty.000{}.exr", frame)));
  }
  const std::vector<PlannedFrame> frames = FramesAt(files);
  std::latch failing(1);
  std::latch holding(1);
  float held = 0.0F;
  float lost = 0.0F;
  const std::array<DenoiseFunction, 2> functions{
      [&](const coordinator::image::DenoiseImages& images,
          base::diagnostic::ProgressPhase& phase) {
        if (held == 0.0F) {
          held = images.color.front();
          holding.count_down();
          failing.wait();
        }
        return Halve(images, phase);
      },
      [&](const coordinator::image::DenoiseImages& images,
          base::diagnostic::ProgressPhase&) -> std::expected<void, Error> {
        holding.wait();
        lost = images.color.front();
        failing.count_down();
        return std::unexpected(Error(ErrorCode::kUnavailable, "GPU lost"));
      },
  };

  const auto summary = DenoiseFrames(
      frames,
      {.kind = contract::metric::DeviceKind::kGpu, .functions = functions},
      std::stop_token());

  ASSERT_FALSE(summary.has_value());
  EXPECT_EQ(summary.error().code(), ErrorCode::kUnavailable);
  for (const std::filesystem::path& file : files) {
    const auto header = base::bridge::oiio::ReadExrHeader(file.string());
    ASSERT_TRUE(header.has_value());
    const float color = Read(file, "color", std::span(kRgba).first(1)).front();
    const bool has_layer =
        std::ranges::contains(header->layers, kDenoiseLayer,
                              &base::bridge::oiio::ExrHeaderLayer::name);
    if (color == held) {
      EXPECT_TRUE(has_layer) << file;
    }
    if (color == lost) {
      EXPECT_FALSE(has_layer) << file;
    }
  }
}

// Whether the file at `file` has the umbraDenoise layer.
bool HasDenoiseLayer(const std::filesystem::path& file) {
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  EXPECT_TRUE(header.has_value()) << header.error().message();
  return header.has_value() &&
         std::ranges::contains(header->layers, kDenoiseLayer,
                               &base::bridge::oiio::ExrHeaderLayer::name);
}

// A stop is requested during the denoise of the first of three frames. The
// first is finished and written, the two others are left as they were and
// counted, and the plan of the next command holds them alone.
TEST_F(DenoiseTest, AStopFinishesTheFrameInProgressAndLeavesTheRest) {
  const std::filesystem::path settings = PathOf("final");
  const coordinator::directory::FoundRun run = RunOf(settings, 1.0, 3.0);
  std::vector<PlannedFrame> frames;
  for (const double frame : {1.0, 2.0, 3.0}) {
    const std::filesystem::path file =
        run.directory / std::format("beauty.000{}.exr", frame);
    WriteFrame(file, frame);
    frames.push_back(FrameAt(file));
  }
  std::stop_source stop;
  const DenoiseFunction stopping =
      [&stop](const coordinator::image::DenoiseImages& images,
              base::diagnostic::ProgressPhase& phase) {
        static_cast<void>(stop.request_stop());
        return Halve(images, phase);
      };

  const auto summary = DenoiseFrames(frames, stopping, stop.get_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->denoised, FrameCount(1));
  EXPECT_EQ(summary->left, FrameCount(2));
  EXPECT_TRUE(HasDenoiseLayer(frames.at(0).file));
  EXPECT_FALSE(HasDenoiseLayer(frames.at(1).file));
  EXPECT_FALSE(HasDenoiseLayer(frames.at(2).file));
  const std::array runs{run};
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  const auto next = PlanDenoise({
      .products = products,
      .scene = "scenes/shot010.usda",
      .settings = settings,
      .runs = runs,
      .frames = std::nullopt,
      .excluded = {},
      .overwrite = Overwrite::kSkip,
  });
  ASSERT_TRUE(next.has_value()) << next.error().message();
  EXPECT_EQ(next->skipped, FrameCount(1));
  ASSERT_EQ(next->frames.size(), 2U);
  EXPECT_EQ(next->frames.at(0).file, frames.at(1).file);
  EXPECT_EQ(next->frames.at(1).file, frames.at(2).file);
}

// A stop requested before the denoise starts no frame, and counts them all as
// left.
TEST_F(DenoiseTest, AStopBeforeTheFirstFrameLeavesThemAll) {
  const std::filesystem::path file = PathOf("beauty.0001.exr");
  WriteFrame(file, 1.0);
  const std::array frames{FrameAt(file)};
  std::stop_source stop;
  static_cast<void>(stop.request_stop());

  const auto summary = DenoiseFrames(frames, Halve, stop.get_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_EQ(summary->denoised, FrameCount());
  EXPECT_EQ(summary->left, FrameCount(1));
  EXPECT_FALSE(HasDenoiseLayer(file));
}

// The first of two denoisers requests a stop during its first frame. Each of
// the six frames is then either denoised, with its layer, or left as it was,
// and the frames left are those that no denoiser took.
TEST_F(DenoiseTest, AStopAmongSeveralDenoisersLeavesTheFramesNoneTook) {
  std::vector<std::filesystem::path> files;
  for (int frame = 1; frame <= 6; ++frame) {
    files.push_back(PathOf(std::format("beauty.000{}.exr", frame)));
  }
  const std::vector<PlannedFrame> frames = FramesAt(files);
  std::stop_source stop;
  const std::array<DenoiseFunction, 2> functions{
      [&stop](const coordinator::image::DenoiseImages& images,
              base::diagnostic::ProgressPhase& phase) {
        static_cast<void>(stop.request_stop());
        return Halve(images, phase);
      },
      Halve,
  };

  const auto summary = DenoiseFrames(
      frames,
      {.kind = contract::metric::DeviceKind::kGpu, .functions = functions},
      stop.get_token());

  ASSERT_TRUE(summary.has_value()) << summary.error().message();
  EXPECT_GE(summary->denoised, FrameCount(1));
  EXPECT_GT(summary->left, FrameCount());
  EXPECT_EQ(summary->denoised + summary->left, FrameCount(6));
  EXPECT_EQ(summary->results.size(),
            static_cast<std::size_t>(summary->denoised.Value()));
  FrameCount with_layer;
  for (const std::filesystem::path& file : files) {
    if (HasDenoiseLayer(file)) {
      with_layer += FrameCount(1);
    }
  }
  EXPECT_EQ(with_layer, summary->denoised);
}

}  // namespace
}  // namespace umbra::denoise
