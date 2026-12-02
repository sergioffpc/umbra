// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render of several frames end to end, on two CPU devices that
// move to the next frame as soon as they find no pass left in their own
// (docs/adr/0027-devices-run-one-frame-ahead.md; see
// src/delegate/frame_render.h), through the public Session
// (tests/delegate/stage_render.h). Pass s of a product computes the same on
// any device, and the merge weighs each device's film by its passes, so a
// frame's image is the mean of every sample whichever device rendered it
// and whenever: the frames rendered with the devices on two frames at once
// must match the frames rendered one at a time, every device on one frame,
// up to the rounding of the merge, which weighs the films differently as
// the devices split the passes differently. So must a run resumed from a
// checkpoint taken while two frames render: its products start from the
// checkpoint's films and render only the passes those lack
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
//
// The scene moves, so that each frame's image is its own: a device that
// rendered a frame from the render data of another would show it. A gray
// plane, seen in perspective, covers part of the view, its left edge moving
// across it from frame to frame, so that the pixels along the edge average
// samples on and off the plane.
//
// The overlap must happen whatever the scheduling: a gate, a device of the
// render that renders no pass and answers no copy request
// (device::Device::IsRenderer, device::Device::CanCopyOnRequest),
// holds the first frame's product open until a CPU device has started the
// second frame's, so the first frame is finished only after the CPU devices
// have moved ahead.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "stage_render.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"

namespace umbra::delegate {
namespace {

using ::umbra::core::Error;

// The pixels across and down.
constexpr int kResolution = 16;
// The samples per pixel: enough batches that a device is still rendering a
// frame when a checkpoint is taken.
constexpr int kSamples = 256;
// The frames rendered, at these time codes.
constexpr std::array<double, 3> kFrames{1.0, 2.0, 3.0};
// How long a gate waits before it gives up and lets the render on, and a
// test then fails: long enough never to fail a correct render.
constexpr std::chrono::seconds kPatience{30};
// The rounding the merge may add to a value of a pixel, relative to it: a
// float32 mean of means weighted by counts.
constexpr float kRounding = 1e-4F;

// A flag one thread raises and others wait for.
class Signal {
 public:
  // Raises it, waking whoever waits.
  void Raise() {
    {
      const std::scoped_lock lock(mutex_);
      raised_ = true;
    }
    changed_.notify_all();
  }

  // Waits until it is raised, at most kPatience: whether it was in time.
  bool IsRaisedInTime() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kPatience, [this] { return raised_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool raised_ = false;
};

// A CPU device of node 0 under a name of its own, which raises `started`,
// if set, as it starts the render of its `nth` product, counted from 0 in
// the order it renders them: one product per frame, so the product's frame.
class NamedCpu final : public device::Device {
 public:
  explicit NamedCpu(std::string name) : name_(std::move(name)) {}

  // Raises `started`, which outlives it, as it starts its `nth` render.
  void RaiseOnRender(std::size_t nth, Signal& started) {
    nth_ = nth;
    started_ = &started;
  }

  [[nodiscard]] std::string_view name() const override { return name_; }
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& changes) override {
    return cpu_.Commit(changes);
  }
  [[nodiscard]] device::CommitFigures last_commit() const override {
    return cpu_.last_commit();
  }
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    if (started_ != nullptr && renders_++ == nth_) {
      started_->Raise();
    }
    return cpu_.Render(frame, passes, film, batches);
  }

 private:
  std::string name_;
  device::cpu::CpuDevice cpu_{0};
  std::size_t renders_ = 0;
  std::size_t nth_ = 0;
  Signal* UMBRA_NULLABLE started_ = nullptr;
};

// A device that renders no pass, so that a frame's figures leave it out,
// and answers no copy request, so that a checkpoint waits for no copy of
// its film, and that holds its first render until `release` is raised: the
// first frame's product stays unfinished until then, whatever the other
// devices do.
class Gate final : public device::Device {
 public:
  explicit Gate(Signal& release) : release_(&release) {}

  [[nodiscard]] std::string_view name() const override { return "gate"; }
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    return {};
  }
  [[nodiscard]] bool IsRenderer() const override { return false; }
  [[nodiscard]] bool CanCopyOnRequest() const override { return false; }
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& /*passes*/,
      device::HostFilm& /*film*/, device::BatchLog& /*batches*/) override {
    if (!held_.exchange(true)) {
      EXPECT_TRUE(release_->IsRaisedInTime());
    }
    return {};
  }

 private:
  Signal* release_;
  std::atomic<bool> held_{false};
};

// The stage: a perspective camera at the origin looking down -Z, and a gray
// plane 250 cm in front of it whose left edge moves from x = -60 cm at
// frame 1 to x = 60 cm at frame 3, across the 16 × 16 pixels of the view.
// The settings render the color, normal and depth vars.
std::string StageText() {
  return std::format(R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 0.01
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 3
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{{
    def Camera "camera"
    {{
        token projection = "perspective"
        float focalLength = 50
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (1, 100000)
    }}

    def Material "gray"
    {{
        token outputs:surface.connect = </World/gray/surface.outputs:surface>
        def Shader "surface"
        {{
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            token outputs:surface
        }}
    }}

    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -1000, -250), (1000, -1000, -250),
                            (1000, 1000, -250), (0, 1000, -250)]
        double3 xformOp:translate.timeSamples = {{
            1: (-60, 0, 0),
            2: (0, 0, 0),
            3: (60, 0, 0),
        }}
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}
}}

def Scope "Render"
{{
    def RenderSettings "settings"
    {{
        rel camera = </World/camera>
        int2 resolution = ({0}, {0})
        int umbra:samplesPerPixel = {1}
        rel products = </Render/product>
    }}

    def RenderProduct "product"
    {{
        token productName = "product.$F4.exr"
        rel orderedVars = [</Render/color>, </Render/normal>, </Render/depth>]
    }}

    def RenderVar "color"
    {{
        uniform string sourceName = "color"
    }}
    def RenderVar "normal"
    {{
        uniform string sourceName = "normal"
    }}
    def RenderVar "depth"
    {{
        uniform string sourceName = "depth"
    }}
}}
)",
                     kResolution, kSamples);
}

// The vars every frame's image is compared by.
constexpr std::array<std::string_view, 3> kVars{"color", "normal", "depth"};

// One frame's image: the pixels of each var of kVars, in that order.
using Image = std::array<std::vector<float>, kVars.size()>;

// A copy of the image of the frame `render` finished last.
Image ImageOf(const StageRender& render) {
  Image image;
  for (std::size_t var = 0; var < kVars.size(); ++var) {
    const std::span<const float> pixels = render.Pixels(kVars.at(var));
    image.at(var).assign(pixels.begin(), pixels.end());
  }
  return image;
}

// Finishes the oldest frame of `render`, expecting it rendered whole, and
// gives its image, then ends it.
Image FinishFrame(StageRender& render) {
  const auto finished = render.session().FinishFrame();
  EXPECT_TRUE(finished.has_value())
      << (finished.has_value() ? "" : finished.error().message());
  EXPECT_EQ(finished.value_or(FrameEnd::kStopped), FrameEnd::kRendered);
  Image image = ImageOf(render);
  render.session().EndFrame();
  return image;
}

// Starts frame `frame` of `render`, expecting it to start.
void StartFrame(StageRender& render, double frame) {
  const auto started = render.session().StartFrame(frame);
  EXPECT_TRUE(started.has_value())
      << (started.has_value() ? "" : started.error().message());
}

// The images of kFrames rendered one frame at a time, every device on one
// frame, on two CPU devices.
std::vector<Image> RenderedOneAtATime() {
  if (auto initialized = StageRender::Initialize(); !initialized.has_value()) {
    ADD_FAILURE() << initialized.error().message();
    return {};
  }
  NamedCpu cpu0("cpu0");
  NamedCpu cpu1("cpu1");
  const std::array<device::Device*, 2> devices{&cpu0, &cpu1};
  auto render = StageRender::Open(StageText(), devices);
  if (!render.has_value()) {
    ADD_FAILURE() << render.error().message();
    return {};
  }
  std::vector<Image> images;
  for (const double frame : kFrames) {
    StartFrame(**render, frame);
    images.push_back(FinishFrame(**render));
  }
  return images;
}

// Expects `actual`, frame `frame`'s image, to be `expected` up to the
// rounding of the merge.
void ExpectSameImage(const Image& actual, const Image& expected, double frame) {
  for (std::size_t var = 0; var < kVars.size(); ++var) {
    SCOPED_TRACE(std::format("frame {}, var {}", frame, kVars.at(var)));
    const std::vector<float>& got = actual.at(var);
    const std::vector<float>& want = expected.at(var);
    ASSERT_EQ(got.size(), want.size());
    ASSERT_FALSE(got.empty());
    for (std::size_t value = 0; value < got.size(); ++value) {
      EXPECT_NEAR(got.at(value), want.at(value),
                  (std::abs(want.at(value)) * kRounding) + kRounding)
          << "value " << value;
    }
  }
}

// The frames are told apart: the plane's edge moves, so frames 1 and 3
// differ, and a mix-up of frames would not go unseen.
TEST(FramesAheadTest, EachFrameShowsItsOwnPlane) {
  const std::vector<Image> images = RenderedOneAtATime();
  ASSERT_EQ(images.size(), kFrames.size());
  EXPECT_NE(images.front().at(0), images.back().at(0));
}

// Frames 1 to 3, frame N+1 started while N renders, as umbra render runs
// them: the CPU devices move to frame 2 while the gate holds frame 1, and
// to frame 3 once frame 1 is written, while frame 2 may still render.
TEST(FramesAheadTest, DevicesOnTwoFramesGiveTheImagesOfOneFrameAtATime) {
  const std::vector<Image> expected = RenderedOneAtATime();
  ASSERT_EQ(expected.size(), kFrames.size());
  Signal moved_ahead;
  NamedCpu cpu0("cpu0");
  NamedCpu cpu1("cpu1");
  cpu0.RaiseOnRender(1, moved_ahead);
  cpu1.RaiseOnRender(1, moved_ahead);
  Gate gate(moved_ahead);
  const std::array<device::Device*, 3> devices{&cpu0, &cpu1, &gate};
  auto render = StageRender::Open(StageText(), devices);
  ASSERT_TRUE(render.has_value()) << render.error().message();

  StartFrame(**render, kFrames.at(0));
  StartFrame(**render, kFrames.at(1));
  const Image first = FinishFrame(**render);
  StartFrame(**render, kFrames.at(2));
  const Image second = FinishFrame(**render);
  const Image third = FinishFrame(**render);

  ExpectSameImage(first, expected.at(0), kFrames.at(0));
  ExpectSameImage(second, expected.at(1), kFrames.at(1));
  ExpectSameImage(third, expected.at(2), kFrames.at(2));
}

// A checkpoint taken while frame 1, held open by the gate, and frame 2,
// which the CPU device has moved to, are both in progress holds both; a run
// resumed from it renders only the passes it lacks, and gives the images of
// a render with no checkpoint.
TEST(FramesAheadTest, ACheckpointOfTwoFramesResumesIntoTheSameImages) {
  const std::vector<Image> expected = RenderedOneAtATime();
  ASSERT_EQ(expected.size(), kFrames.size());
  std::vector<CheckpointFrame> checkpoint;
  std::string directory;
  {
    Signal moved_ahead;
    Signal taken;
    NamedCpu cpu0("cpu0");
    cpu0.RaiseOnRender(1, moved_ahead);
    Gate gate(taken);
    const std::array<device::Device*, 2> devices{&cpu0, &gate};
    auto render = StageRender::Open(StageText(), devices);
    ASSERT_TRUE(render.has_value()) << render.error().message();
    directory = (*render)->directory().string();
    StartFrame(**render, kFrames.at(0));
    StartFrame(**render, kFrames.at(1));
    ASSERT_TRUE(moved_ahead.IsRaisedInTime());
    checkpoint = (*render)->session().Checkpoint(kFrames.at(0), {});
    taken.Raise();
    // The run goes on, and could be written, but a crash would leave the
    // checkpoint.
    static_cast<void>(FinishFrame(**render));
    static_cast<void>(FinishFrame(**render));
  }
  ASSERT_EQ(checkpoint.size(), 2U);
  EXPECT_EQ(checkpoint.at(0).frame, kFrames.at(0));
  EXPECT_EQ(checkpoint.at(1).frame, kFrames.at(1));
  ASSERT_EQ(checkpoint.at(0).products.size(), 1U);
  ASSERT_EQ(checkpoint.at(1).products.size(), 1U);
  // Frame 1's every pass is rendered, by the device that moved ahead.
  EXPECT_EQ(checkpoint.at(0).products.front().ranges.passes(),
            static_cast<std::uint64_t>(kSamples));

  NamedCpu cpu0("cpu0");
  NamedCpu cpu1("cpu1");
  const std::array<device::Device*, 2> devices{&cpu0, &cpu1};
  auto resumed = StageRender::Open(StageText(), devices);
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message();
  // The run resumes in the same directory, here another scratch one.
  for (CheckpointFrame& frame : checkpoint) {
    for (CheckpointProduct& product : frame.products) {
      product.file.replace(0, directory.size(),
                           (*resumed)->directory().string());
    }
  }
  (*resumed)->session().Resume(std::move(checkpoint));
  StartFrame(**resumed, kFrames.at(0));
  StartFrame(**resumed, kFrames.at(1));
  const Image first = FinishFrame(**resumed);
  StartFrame(**resumed, kFrames.at(2));
  const Image second = FinishFrame(**resumed);
  const Image third = FinishFrame(**resumed);

  ExpectSameImage(first, expected.at(0), kFrames.at(0));
  ExpectSameImage(second, expected.at(1), kFrames.at(1));
  ExpectSameImage(third, expected.at(2), kFrames.at(2));
}

}  // namespace
}  // namespace umbra::delegate
