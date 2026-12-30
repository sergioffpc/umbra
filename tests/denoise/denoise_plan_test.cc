// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the plan of `umbra denoise` (include/umbra/denoise/denoise_plan.h).
// Each test writes small frames' files into run directories of its own. The
// plan is right when:
// - it plans every frame of a product that has the color, the albedo and the
//   normal, with the names of their layers and their time codes, in every run
//   directory, the run of the default time and products without a frame token
//   included;
// - --frames keeps the frames whose time codes it holds, across run
//   directories, and counts the frames within it that are not on disk;
// - it skips a frame that has the umbraDenoise layer, unless --overwrite, and
//   does not take a layer named denoised for it;
// - it marks a frame whose run holds its checkpoint as not finished;
// - it leaves out a product without a color var, and one that
//   --exclude-product names, and refuses a name that names no product;
// - it refuses a product with a color var and without a var of the albedo or
//   the normal before it reads a file, as CheckDenoiseProducts does, naming
//   the product, what it lacks and --exclude-product;
// - it refuses a product whose frames lack the color, the albedo or the
//   normal, naming the product, what it lacks and --exclude-product. It
//   reads the headers of the frames within --frames alone;
// - it refuses a frame that two run directories hold;
// - it refuses a product when it denoises some of its frames on one kind of
//   device, and keeps others with the layer of the other kind, outside
//   --frames or skipped. It plans the product on the kind of its frames, and
//   with --overwrite over all its frames.

#include "umbra/denoise/denoise_plan.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../coordinator/checkpoint/scratch_directory.h"
#include "frame_files.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::denoise {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;
using ::umbra::base::quantity::TimeCode;
using ::umbra::coordinator::checkpoint::ScratchDirectory;
using ::umbra::coordinator::directory::FoundRun;

// Tests with a settings' directory of their own.
class DenoisePlanTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto& initialized = InitializeOnce();
    ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
  }

  // The settings' directory.
  [[nodiscard]] const std::filesystem::path& settings() const {
    return scratch_.path();
  }

  // The request of `products` over `runs`, for the scene "shot010.usda".
  [[nodiscard]] DenoiseRequest RequestOf(
      std::span<const contract::product::PlannedProduct> products,
      std::span<const FoundRun> runs) const {
    return {
        .products = products,
        .scene = "scenes/shot010.usda",
        .settings = settings(),
        .runs = runs,
        .frames = std::nullopt,
        .excluded = {},
        .overwrite = Overwrite::kSkip,
        .device = contract::metric::DeviceKind::kCpu,
    };
  }

 private:
  // The settings' directory, removed with the test.
  ScratchDirectory scratch_;
};

// The files of `plan`'s frames below `settings`.
std::vector<std::string> FilesOf(const DenoisePlan& plan,
                                 const std::filesystem::path& settings) {
  std::vector<std::string> files;
  for (const PlannedFrame& frame : plan.frames) {
    files.push_back(frame.file.lexically_relative(settings).generic_string());
  }
  return files;
}

// Two runs of two frames each: all four frames are planned, with the layers
// of the product's vars.
TEST_F(DenoisePlanTest, PlansEveryFrameOfAProductInEveryRun) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0),
                                      RunOf(settings(), 3.0, 4.0)};
  for (const double frame : {1.0, 2.0}) {
    WriteFrame(settings() / std::format("1-2/beauty.000{}.exr", frame), frame);
  }
  for (const double frame : {3.0, 4.0}) {
    WriteFrame(settings() / std::format("3-4/beauty.000{}.exr", frame), frame);
  }
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_EQ(
      FilesOf(*plan, settings()),
      (std::vector<std::string>{"1-2/beauty.0001.exr", "1-2/beauty.0002.exr",
                                "3-4/beauty.0003.exr", "3-4/beauty.0004.exr"}));
  const PlannedFrame& first = plan->frames.front();
  EXPECT_EQ(first.product, "/Render/beauty");
  EXPECT_EQ(first.layers.color, "color");
  EXPECT_EQ(first.layers.albedo, "albedo");
  EXPECT_EQ(first.layers.normal, "normal");
  EXPECT_EQ(first.format, base::bridge::oiio::ChannelFormat::kFloat);
  EXPECT_EQ(first.state, FrameState::kFinished);
  EXPECT_EQ(first.time_code, base::quantity::TimeCode(1.0));
  EXPECT_EQ(plan->settings, settings());
  EXPECT_EQ(plan->skipped, FrameCount());
  EXPECT_EQ(plan->not_found, FrameCount());
  EXPECT_TRUE(plan->left_out.empty());
}

// A product without a frame token has one image in the run of the default
// time, as examples/cornell_box.usda renders it. It is planned too, without a
// time code.
TEST_F(DenoisePlanTest, PlansAStillInTheRunOfTheDefaultTime) {
  const std::vector<FoundRun> runs = {DefaultRunOf(settings())};
  WriteFrame(settings() / "default/cornell_box.exr", std::nullopt);
  const std::array products{ProductOf("/Render/beauty", "cornell_box.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_EQ(FilesOf(*plan, settings()),
            (std::vector<std::string>{"default/cornell_box.exr"}));
  EXPECT_EQ(plan->frames.front().time_code, std::nullopt);
}

// A product without a frame token in two runs of one frame each has two
// frames, one in each run, and no frame that both hold.
TEST_F(DenoisePlanTest, AProductWithoutATokenHasAFrameInEachRun) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 1.0),
                                      RunOf(settings(), 2.0, 2.0)};
  WriteFrame(settings() / "1-1/still.exr", 1.0);
  WriteFrame(settings() / "2-2/still.exr", 2.0);
  const std::array products{ProductOf("/Render/still", "still.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_EQ(FilesOf(*plan, settings()),
            (std::vector<std::string>{"1-1/still.exr", "2-2/still.exr"}));
}

// --frames=2..3 keeps frame 2 of the first run and frame 3 of the second. The
// second run lacks frame 4, which --frames leaves out, and the first lacks
// nothing within it. With --frames=3..4, frame 4 counts as not found.
TEST_F(DenoisePlanTest, FramesLimitsTheFramesAcrossRunDirectories) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0),
                                      RunOf(settings(), 3.0, 4.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0);
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  WriteFrame(settings() / "3-4/beauty.0003.exr", 3.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  DenoiseRequest request = RequestOf(products, runs);
  request.frames = {.start = TimeCode(2.0), .end = TimeCode(3.0)};

  const auto middle = PlanDenoise(request);
  request.frames = {.start = TimeCode(3.0), .end = TimeCode(4.0)};
  const auto last = PlanDenoise(request);

  ASSERT_TRUE(middle.has_value()) << middle.error().message();
  EXPECT_EQ(
      FilesOf(*middle, settings()),
      (std::vector<std::string>{"1-2/beauty.0002.exr", "3-4/beauty.0003.exr"}));
  EXPECT_EQ(middle->not_found, FrameCount());
  ASSERT_TRUE(last.has_value()) << last.error().message();
  EXPECT_EQ(FilesOf(*last, settings()),
            (std::vector<std::string>{"3-4/beauty.0003.exr"}));
  EXPECT_EQ(last->not_found, FrameCount(1));
}

// A frame with the umbraDenoise layer is skipped and counted. --overwrite
// plans it again. A layer named denoised, of a run's denoised var, is not the
// umbraDenoise layer.
TEST_F(DenoisePlanTest, SkipsAFrameWithTheLayerUnlessOverwrite) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0, {.other = kDenoiseLayer});
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0, {.other = "denoised"});
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  DenoiseRequest request = RequestOf(products, runs);

  const auto skipping = PlanDenoise(request);
  request.overwrite = Overwrite::kDenoiseAgain;
  const auto overwriting = PlanDenoise(request);

  ASSERT_TRUE(skipping.has_value()) << skipping.error().message();
  EXPECT_EQ(FilesOf(*skipping, settings()),
            (std::vector<std::string>{"1-2/beauty.0002.exr"}));
  EXPECT_EQ(skipping->skipped, FrameCount(1));
  ASSERT_TRUE(overwriting.has_value()) << overwriting.error().message();
  EXPECT_EQ(overwriting->frames.size(), 2U);
  EXPECT_EQ(overwriting->skipped, FrameCount());
}

// A run that holds the checkpoint of frame 2 has not finished it, as after
// --to-pass. Frame 1, without a checkpoint, is finished.
TEST_F(DenoisePlanTest, AFrameWithACheckpointIsNotFinished) {
  FoundRun run = RunOf(settings(), 1.0, 2.0);
  run.checkpoints = {run.directory /
                     coordinator::directory::CheckpointFileName(TimeCode(2.0))};
  const std::vector<FoundRun> runs = {run};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0);
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  ASSERT_EQ(plan->frames.size(), 2U);
  EXPECT_EQ(plan->frames.at(0).state, FrameState::kFinished);
  EXPECT_EQ(plan->frames.at(1).state, FrameState::kUnfinished);
}

// A product of depth alone has nothing to denoise. It is left out without an
// error, and the plan names it, as it names the product of --exclude-product.
TEST_F(DenoisePlanTest, LeavesOutAProductWithoutColorAndAnExcludedOne) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 1.0)};
  WriteFrame(settings() / "1-1/beauty.0001.exr", 1.0);
  const std::array<std::string_view, 3> inputs{"color", "albedo", "normal"};
  const std::array products{ProductOf("/Render/depth", "depth.$F4.exr", inputs),
                            ProductOf("/Render/beauty", "beauty.$F4.exr")};
  const std::array<std::string_view, 1> excluded{"beauty.$F4.exr"};
  DenoiseRequest request = RequestOf(products, runs);
  request.excluded = excluded;

  const auto plan = PlanDenoise(request);

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_TRUE(plan->frames.empty());
  ASSERT_EQ(plan->left_out.size(), 2U);
  EXPECT_EQ(plan->left_out.at(0).product, "/Render/depth");
  EXPECT_EQ(plan->left_out.at(0).reason, LeftOutReason::kWithoutColor);
  EXPECT_EQ(plan->left_out.at(1).product, "/Render/beauty");
  EXPECT_EQ(plan->left_out.at(1).reason, LeftOutReason::kExcluded);
}

// A name of --exclude-product that names no productName is refused, with the
// names that would do.
TEST_F(DenoisePlanTest, RefusesAnExclusionThatNamesNoProduct) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 1.0)};
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  const std::array<std::string_view, 1> excluded{"/Render/beauty"};
  DenoiseRequest request = RequestOf(products, runs);
  request.excluded = excluded;

  const auto plan = PlanDenoise(request);

  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(std::string(plan.error().message())
                  .contains("--exclude-product='/Render/beauty' names no "
                            "product"))
      << plan.error().message();
  EXPECT_TRUE(std::string(plan.error().message()).contains("'beauty.$F4.exr'"))
      << plan.error().message();
}

// A product with a color var and without a normal var is refused before any
// file is read: the plan refuses it with no frame on disk, and with the error
// of CheckDenoiseProducts. The error names the product, what it lacks, and the
// way to leave it out.
TEST_F(DenoisePlanTest, RefusesAProductWithoutTheNormalVar) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  const std::array<std::string_view, 1> normal{"normal"};
  const std::array products{
      ProductOf("/Render/beauty", "beauty.$F4.exr", normal)};

  const auto plan = PlanDenoise(RequestOf(products, runs));
  const auto checked = CheckDenoiseProducts(RequestOf(products, {}));

  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(plan.error().message());
  EXPECT_TRUE(message.contains("/Render/beauty has no var of the normal"))
      << message;
  EXPECT_TRUE(message.contains("--exclude-product='beauty.$F4.exr'"))
      << message;
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(checked.error().message(), plan.error().message());
}

// CheckDenoiseProducts passes a product with the three vars, leaves out an
// excluded one and one without a color var, and refuses a name of
// --exclude-product that names no product, as PlanDenoise does. It needs no
// run directory.
TEST_F(DenoisePlanTest, CheckDenoiseProductsNeedsNoFile) {
  const std::array<std::string_view, 1> color{"color"};
  const std::array<std::string_view, 1> normal{"normal"};
  const std::array products{
      ProductOf("/Render/beauty", "beauty.$F4.exr"),
      ProductOf("/Render/depth", "depth.$F4.exr", color),
      ProductOf("/Render/fx", "fx.$F4.exr", normal),
  };
  DenoiseRequest request = RequestOf(products, {});
  const std::array<std::string_view, 1> excluded{"fx.$F4.exr"};
  request.excluded = excluded;
  DenoiseRequest wrong = request;
  const std::array<std::string_view, 1> unknown{"/Render/fx"};
  wrong.excluded = unknown;

  const auto checked = CheckDenoiseProducts(request);
  const auto refused = CheckDenoiseProducts(wrong);

  ASSERT_TRUE(checked.has_value()) << checked.error().message();
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(std::string(refused.error().message())
                  .contains("--exclude-product='/Render/fx' names no product"))
      << refused.error().message();
}

// A product with a color var whose file of frame 2 lacks the color's layer is
// refused, and the error names the color.
TEST_F(DenoisePlanTest, RefusesAFrameWhoseFileLacksTheColor) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0);
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0, {.color = {}});
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(plan.error().message());
  EXPECT_TRUE(message.contains("/Render/beauty lacks the color in 1 frame,"))
      << message;
  EXPECT_FALSE(message.contains("lacks the albedo")) << message;
}

// A frame that lacks the albedo outside --frames is not read, and the frames
// within it are planned.
TEST_F(DenoisePlanTest, ReadsTheHeadersWithinTheFramesAlone) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0, {.albedo = {}});
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  DenoiseRequest request = RequestOf(products, runs);
  request.frames = {.start = TimeCode(2.0), .end = TimeCode(2.0)};

  const auto plan = PlanDenoise(request);

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_EQ(FilesOf(*plan, settings()),
            (std::vector<std::string>{"1-2/beauty.0002.exr"}));
}

// A product whose var of the albedo is in its settings, and whose file of
// frame 2 lacks the layer, is refused too: the header of every frame counts.
TEST_F(DenoisePlanTest, RefusesAFrameWhoseFileLacksTheAlbedo) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0);
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0, {.albedo = {}});
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_FALSE(plan.has_value());
  EXPECT_TRUE(std::string(plan.error().message())
                  .contains("lacks the albedo in 1 frame, the first '"))
      << plan.error().message();
}

// Settings without a product have the implicit product, which holds the color
// alone. It is refused, and the name of its files leaves it out.
TEST_F(DenoisePlanTest, TheImplicitProductIsLeftOutByTheNameOfItsFiles) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 1.0)};
  WriteFrame(settings() / "1-1/shot010.0001.exr", 1.0,
             {.albedo = {}, .normal = {}});
  DenoiseRequest request = RequestOf({}, runs);
  const auto refused = PlanDenoise(request);
  const std::array<std::string_view, 1> excluded{"shot010.$FF.exr"};
  request.excluded = excluded;

  const auto left_out = PlanDenoise(request);

  EXPECT_EQ(ImplicitProductName("scenes/shot010.usda"), "shot010.$FF.exr");
  ASSERT_FALSE(refused.has_value());
  EXPECT_TRUE(std::string(refused.error().message())
                  .contains("the implicit product has no var of the albedo "
                            "and normal"))
      << refused.error().message();
  ASSERT_TRUE(left_out.has_value()) << left_out.error().message();
  EXPECT_TRUE(left_out->frames.empty());
}

// A frame that two run directories hold is refused, with the frames and the
// directories, before anything is written.
TEST_F(DenoisePlanTest, RefusesAFrameThatTwoRunDirectoriesHold) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0),
                                      RunOf(settings(), 2.0, 3.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0);
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  WriteFrame(settings() / "2-3/beauty.0002.exr", 2.0);
  WriteFrame(settings() / "2-3/beauty.0003.exr", 3.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(plan.error().message());
  EXPECT_TRUE(
      message.contains("denoise: /Render/beauty has frames in two run "
                       "directories"))
      << message;
  EXPECT_TRUE(message.contains("'beauty.0002.exr'")) << message;
}

// Frame 1 was denoised on the GPU. A denoise on the CPU of frame 2 alone
// would leave the product with frames of both kinds: it is refused, and the
// error names the product, the GPU and both ways out. On the GPU, the plan
// holds frame 2.
TEST_F(DenoisePlanTest, RefusesFramesOfAnotherKindBesideAFrameOutsideFrames) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0, {.other = kDenoiseLayer},
             "gpu");
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  DenoiseRequest request = RequestOf(products, runs);
  request.frames = {.start = TimeCode(2.0), .end = TimeCode(2.0)};

  const auto on_cpu = PlanDenoise(request);
  request.device = contract::metric::DeviceKind::kGpu;
  const auto on_gpu = PlanDenoise(request);

  ASSERT_FALSE(on_cpu.has_value());
  EXPECT_EQ(on_cpu.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(on_cpu.error().message());
  EXPECT_TRUE(
      message.contains("/Render/beauty has 1 frame denoised on the GPU"))
      << message;
  EXPECT_TRUE(message.contains("--devices=all,gpu")) << message;
  EXPECT_TRUE(message.contains("--overwrite")) << message;
  ASSERT_TRUE(on_gpu.has_value()) << on_gpu.error().message();
  EXPECT_EQ(FilesOf(*on_gpu, settings()),
            (std::vector<std::string>{"1-2/beauty.0002.exr"}));
}

// Frame 1 was denoised on the CPU, and is skipped for its layer. A denoise of
// frame 2 on the GPU is refused. With --overwrite, both frames are denoised on
// the GPU, and the product holds one kind again.
TEST_F(DenoisePlanTest, AcceptsAnotherKindWithOverwriteOverAllTheFrames) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 2.0)};
  WriteFrame(settings() / "1-2/beauty.0001.exr", 1.0, {.other = kDenoiseLayer},
             "cpu");
  WriteFrame(settings() / "1-2/beauty.0002.exr", 2.0);
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};
  DenoiseRequest request = RequestOf(products, runs);
  request.device = contract::metric::DeviceKind::kGpu;

  const auto skipping = PlanDenoise(request);
  request.overwrite = Overwrite::kDenoiseAgain;
  const auto overwriting = PlanDenoise(request);
  request.frames = {.start = TimeCode(2.0), .end = TimeCode(2.0)};
  const auto overwriting_some = PlanDenoise(request);

  ASSERT_FALSE(skipping.has_value());
  EXPECT_EQ(skipping.error().code(), ErrorCode::kInvalidArgument);
  ASSERT_TRUE(overwriting.has_value()) << overwriting.error().message();
  EXPECT_EQ(overwriting->frames.size(), 2U);
  ASSERT_FALSE(overwriting_some.has_value());
  EXPECT_EQ(overwriting_some.error().code(), ErrorCode::kInvalidArgument);
}

// Every frame was denoised on the GPU, and none is planned again. A denoise on
// the CPU then writes nothing, and mixes nothing: it is no error.
TEST_F(DenoisePlanTest, AProductWithNothingToDenoiseMixesNothing) {
  const std::vector<FoundRun> runs = {RunOf(settings(), 1.0, 1.0)};
  WriteFrame(settings() / "1-1/beauty.0001.exr", 1.0, {.other = kDenoiseLayer},
             "gpu");
  const std::array products{ProductOf("/Render/beauty", "beauty.$F4.exr")};

  const auto plan = PlanDenoise(RequestOf(products, runs));

  ASSERT_TRUE(plan.has_value()) << plan.error().message();
  EXPECT_TRUE(plan->frames.empty());
  EXPECT_EQ(plan->skipped, FrameCount(1));
}

}  // namespace
}  // namespace umbra::denoise
