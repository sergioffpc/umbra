// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a frame's learning phase on the devices of a render node
// (src/render/frontend/session/learning_render.h), through the public Session.
//
// A scripted guidance plays the coordinator node: it gives the devices a fixed
// list of steps, and keeps the samples that they send. The stage is a gray
// plane under a dome, seen by a pinhole camera, so that every path that leaves
// the plane carries light. The checks:
//
// - Each round is traced whole, and said to be traced once.
// - A round for a display sends each camera's small image, before it says
//   that it is traced, and a round for none sends no image.
// - The samples do not depend on how many devices share the round.
// - A round or a field that does not make sense fails the frame, and stops
//   the guidance.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::render::frontend::session {
namespace {

using contract::pass::GuidanceStep;
using contract::pass::LightSample;
using contract::pass::RoundIndex;
using contract::pass::StepCount;

// A gray plane that fills the view of a pinhole camera, under a dome, at
// 32 by 32 pixels and 2 samples per pixel. Its small image of a learning
// phase is 8 by 8 pixels.
constexpr std::string_view kDomeStage = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 0.01
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{
    def Camera "camera"
    {
        float focalLength = 50
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (1, 100000)
    }

    def Material "gray"
    {
        token outputs:surface.connect = </World/gray/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            float inputs:roughness = 1
            token outputs:surface
        }
    }

    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1000, -1000, -250), (1000, -1000, -250),
                            (1000, 1000, -250), (-1000, 1000, -250)]
    }

    def DomeLight "sky"
    {
        float inputs:intensity = 0.8
    }
}

def Scope "Render"
{
    def RenderSettings "settings"
    {
        rel camera = </World/camera>
        int2 resolution = (32, 32)
        int umbra:samplesPerPixel = 2
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        token productName = "product.exr"
        rel orderedVars = [</Render/color>]
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
    }
}
)";

// One step of a script, as the coordinator node would give it.
struct ScriptedStep {
  GuidanceStep::Kind kind = GuidanceStep::Kind::kStop;
  std::uint32_t round = 0;
  std::vector<base::quantity::ProductIndex> products;
  std::vector<std::byte> field;
  contract::pass::ImageUse images = contract::pass::ImageUse::kNone;
};

// A small image that the devices sent: its round, its product, its pixels,
// and how many rounds were said to be traced before it.
struct SentImage {
  RoundIndex round;
  base::quantity::ProductIndex product;
  std::vector<float> pixels;
  std::size_t traced_before = 0;
};

// A guidance that gives a fixed list of steps, and keeps what the devices
// send. Once the script is over, or once it is stopped, it gives kStop. As
// the coordinator node does, it gives round r only once r rounds are traced.
class ScriptedGuidance final : public contract::pass::FrameGuidance {
 public:
  explicit ScriptedGuidance(std::vector<ScriptedStep> script)
      : script_(std::move(script)) {}

  [[nodiscard]] GuidanceStep Await(StepCount done) override {
    std::unique_lock lock(mutex_);
    const std::size_t next = done.Value();
    traced_changed_.wait(lock, [&] {
      return stopped_ == Stopped::kYes || next >= script_.size() ||
             script_.at(next).kind != GuidanceStep::Kind::kTrace ||
             script_.at(next).round <= traced_.size();
    });
    if (stopped_ == Stopped::kYes || next >= script_.size()) {
      return {.kind = GuidanceStep::Kind::kStop,
              .number = StepCount(done.Value() + 1),
              .round = {},
              .products = {},
              .field = {}};
    }
    const ScriptedStep& step = script_.at(next);
    return {
        .kind = step.kind,
        .number = StepCount(done.Value() + 1),
        .round = RoundIndex(step.round),
        .products = step.products,
        .field = step.field,
        .images = step.images,
    };
  }
  void Send(RoundIndex round, std::vector<LightSample> samples,
            base::quantity::PassCount /*traced*/) override {
    const std::scoped_lock lock(mutex_);
    EXPECT_TRUE(traced_.empty() || traced_.back().first != round)
        << "samples of round " << round.Position() << " after it was traced";
    samples_.insert(samples_.end(), samples.begin(), samples.end());
  }
  void Show(RoundIndex round, base::quantity::ProductIndex product,
            std::vector<float> pixels) override {
    const std::scoped_lock lock(mutex_);
    images_.push_back({.round = round,
                       .product = product,
                       .pixels = std::move(pixels),
                       .traced_before = traced_.size()});
  }
  void Traced(RoundIndex round, base::quantity::PassCount passes) override {
    const std::scoped_lock lock(mutex_);
    traced_.emplace_back(round, passes);
    traced_changed_.notify_all();
  }
  void Stop() override {
    const std::scoped_lock lock(mutex_);
    stopped_ = Stopped::kYes;
    traced_changed_.notify_all();
  }

  // The samples sent, sorted by where they start, then by the rest.
  [[nodiscard]] std::vector<LightSample> SortedSamples() {
    const std::scoped_lock lock(mutex_);
    std::vector<LightSample> sorted = samples_;
    std::ranges::sort(sorted, [](const LightSample& left,
                                 const LightSample& right) {
      return std::tuple(left.position.x(), left.position.y(), left.position.z(),
                        left.direction.x(), left.direction.y(), left.light) <
             std::tuple(right.position.x(), right.position.y(),
                        right.position.z(), right.direction.x(),
                        right.direction.y(), right.light);
    });
    return sorted;
  }
  // Each round said to be traced, with its passes, in order.
  [[nodiscard]] std::vector<std::pair<RoundIndex, base::quantity::PassCount>>
  traced() {
    const std::scoped_lock lock(mutex_);
    return traced_;
  }
  // Each small image sent, in order.
  [[nodiscard]] std::vector<SentImage> images() {
    const std::scoped_lock lock(mutex_);
    return images_;
  }
  [[nodiscard]] bool IsStopped() {
    const std::scoped_lock lock(mutex_);
    return stopped_ == Stopped::kYes;
  }

 private:
  std::mutex mutex_;
  // Woken as a round is traced, or the guidance stops.
  std::condition_variable traced_changed_;
  std::vector<ScriptedStep> script_;
  std::vector<LightSample> samples_;
  std::vector<std::pair<RoundIndex, base::quantity::PassCount>> traced_;
  std::vector<SentImage> images_;
  // Whether Stop was called.
  enum class Stopped : std::uint8_t { kNo, kYes };
  Stopped stopped_ = Stopped::kNo;
};

// A script of one round, round 0 of the first product, then the render with
// no field.
std::vector<ScriptedStep> OneRound() {
  return {
      {.kind = GuidanceStep::Kind::kTrace,
       .round = 0,
       .products = {base::quantity::ProductIndex(0)},
       .field = {}},
      {.kind = GuidanceStep::Kind::kRender,
       .round = 0,
       .products = {},
       .field = {}},
  };
}

// Renders kDomeStage once on `devices`, its learning phase directed by
// `guidance`. Returns how the frame ended.
std::expected<void, base::core::Error> RenderGuided(
    ScriptedGuidance& guidance,
    std::span<device::pipeline::Device* const> devices) {
  auto render = StageRender::Open(kDomeStage, devices);
  if (!render.has_value()) {
    return std::unexpected(render.error());
  }
  (*render)->Guide(&guidance);
  return (*render)->RenderFrame();
}

// Inserts `text` into `stage` before the first `at`.
void InsertBefore(std::string& stage, std::string_view at,
                  std::string_view text) {
  stage.insert(stage.find(at), text);
}

// kDomeStage with a second camera, which looks the other way, at a second
// plane, through a second product. The first plane lies at z = -250 cm, and
// the second at z = +250 cm.
std::string TwoCameraStage() {
  std::string stage(kDomeStage);
  InsertBefore(stage, "    def DomeLight \"sky\"", R"(    def Camera "back"
    {
        float focalLength = 50
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (1, 100000)
        float3 xformOp:rotateXYZ = (0, 180, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }

    def Mesh "wall" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1000, -1000, 250), (1000, -1000, 250),
                            (1000, 1000, 250), (-1000, 1000, 250)]
    }

)");
  stage.replace(stage.find("rel products = </Render/product>"),
                std::string_view("rel products = </Render/product>").size(),
                "rel products = [</Render/product>, </Render/back>]");
  InsertBefore(stage, "    def RenderVar \"color\"",
               R"(    def RenderProduct "back"
    {
        rel camera = </World/back>
        token productName = "back.exr"
        rel orderedVars = [</Render/color>]
    }

)");
  return stage;
}

class LearningRenderTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A round traces the small image of the product's camera, kLearningPasses
// passes, and says it is traced once, after its last samples. The plane under
// the dome gives light samples, each by the rules of a light sample. The frame
// then renders.
TEST_F(LearningRenderTest, TracesARoundWholeAndSaysItIsTracedOnce) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  ScriptedGuidance guidance(OneRound());

  const auto rendered = RenderGuided(guidance, devices);

  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
  const auto traced = guidance.traced();
  ASSERT_EQ(traced.size(), 1U);
  EXPECT_EQ(traced.front().first, RoundIndex(0));
  EXPECT_EQ(traced.front().second, contract::pass::kLearningPasses);
  const std::vector<LightSample> samples = guidance.SortedSamples();
  // 8 by 8 pixels, 4 passes: every path leaves the plane toward the dome.
  EXPECT_GE(samples.size(), 8U * 8U * 4U);
  EXPECT_TRUE(std::ranges::all_of(samples, [](const LightSample& sample) {
    return contract::pass::IsLightSample(sample);
  }));
  EXPECT_FALSE(guidance.IsStopped());
}

// A round for a display sends the small image of the product's camera once
// it is traced, before it says so: 8 by 8 pixels of X, Y, Z and alpha, the
// mean of the passes traced so far. The plane under the dome sends light to
// every pixel, and every pixel's alpha is 1, after one round and after two.
TEST_F(LearningRenderTest, ARoundForADisplaySendsTheSmallImage) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  device::cpu::CpuDevice cpu1(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 2> devices{&cpu0, &cpu1};
  std::vector<ScriptedStep> script = OneRound();
  script.front().images = contract::pass::ImageUse::kDisplay;
  script.insert(script.begin() + 1, script.front());
  script.at(1).round = 1;
  ScriptedGuidance guidance(std::move(script));

  ASSERT_TRUE(RenderGuided(guidance, devices).has_value());

  const std::vector<SentImage> images = guidance.images();
  ASSERT_EQ(images.size(), 2U);
  for (std::size_t round = 0; round < images.size(); ++round) {
    const SentImage& image = images.at(round);
    EXPECT_EQ(image.round, RoundIndex(static_cast<std::uint32_t>(round)));
    EXPECT_EQ(image.product, base::quantity::ProductIndex(0));
    EXPECT_EQ(image.traced_before, round);
    ASSERT_EQ(image.pixels.size(), 8U * 8U * 4U);
    for (std::size_t pixel = 0; pixel < 8U * 8U; ++pixel) {
      EXPECT_GT(image.pixels.at((pixel * 4) + 1), 0.0F) << pixel;
      EXPECT_FLOAT_EQ(image.pixels.at((pixel * 4) + 3), 1.0F) << pixel;
    }
  }
}

// A round for no display sends no small image.
TEST_F(LearningRenderTest, ARoundForNoDisplaySendsNoImage) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  ScriptedGuidance guidance(OneRound());

  ASSERT_TRUE(RenderGuided(guidance, devices).has_value());

  EXPECT_EQ(guidance.traced().size(), 1U);
  EXPECT_TRUE(guidance.images().empty());
}

// Two devices share a round, and send the same samples as one device alone.
TEST_F(LearningRenderTest, TheSamplesAreTheSameWhateverTheNumberOfDevices) {
  device::cpu::CpuDevice alone(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> one{&alone};
  ScriptedGuidance by_one(OneRound());
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  device::cpu::CpuDevice cpu1(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 2> two{&cpu0, &cpu1};
  ScriptedGuidance by_two(OneRound());

  ASSERT_TRUE(RenderGuided(by_one, one).has_value());
  ASSERT_TRUE(RenderGuided(by_two, two).has_value());

  const std::vector<LightSample> samples = by_one.SortedSamples();
  ASSERT_FALSE(samples.empty());
  EXPECT_EQ(samples, by_two.SortedSamples());
}

// A round that names a product the frame does not have fails the frame, and
// stops the guidance for every device.
TEST_F(LearningRenderTest, ARoundOfAnUnknownProductFailsTheFrame) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  std::vector<ScriptedStep> script = OneRound();
  script.front().products = {base::quantity::ProductIndex(5)};
  ScriptedGuidance guidance(std::move(script));

  const auto rendered = RenderGuided(guidance, devices);

  ASSERT_FALSE(rendered.has_value());
  EXPECT_NE(rendered.error().message().find("names product 5, of 1"),
            std::string::npos)
      << rendered.error().message();
  EXPECT_TRUE(guidance.IsStopped());
  EXPECT_TRUE(guidance.traced().empty());
}

// A field whose bytes do not read fails the frame, and stops the guidance.
TEST_F(LearningRenderTest, AFieldThatDoesNotReadFailsTheFrame) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  ScriptedGuidance guidance({
      {.kind = GuidanceStep::Kind::kRender,
       .round = 0,
       .products = {},
       .field = std::vector<std::byte>(16, std::byte{0xFF})},
  });

  const auto rendered = RenderGuided(guidance, devices);

  ASSERT_FALSE(rendered.has_value());
  EXPECT_NE(rendered.error().message().find("the guiding field does not read"),
            std::string::npos)
      << rendered.error().message();
  EXPECT_TRUE(guidance.IsStopped());
}

// A round through two products of different cameras traces the small image
// of each: its samples lie on the plane that each camera sees.
TEST_F(LearningRenderTest, ARoundTracesEachCamera) {
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  ScriptedGuidance guidance({
      {.kind = GuidanceStep::Kind::kTrace,
       .round = 0,
       .products = {base::quantity::ProductIndex(0),
                    base::quantity::ProductIndex(1)},
       .field = {}},
      {.kind = GuidanceStep::Kind::kRender,
       .round = 0,
       .products = {},
       .field = {}},
  });
  auto render = StageRender::Open(TwoCameraStage(), devices);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  (*render)->Guide(&guidance);

  ASSERT_TRUE((*render)->RenderFrame().has_value());

  const std::vector<LightSample> samples = guidance.SortedSamples();
  const auto on_plane = [&samples](float sign) {
    return std::ranges::count_if(samples, [sign](const LightSample& sample) {
      return sign * sample.position.z() > 0.0F;
    });
  };
  EXPECT_GE(on_plane(-1.0F), 8 * 8 * 4);
  EXPECT_GE(on_plane(1.0F), 8 * 8 * 4);
}

}  // namespace
}  // namespace umbra::render::frontend::session
