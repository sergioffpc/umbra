// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render shown on a display end to end, through the public
// Session (tests/delegate/stage_render.h): the display's thread asks the
// devices for copies of their films every few hundred milliseconds, and
// shows the merge of the copies they hold while the passes go
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). A
// device copies its film to the host when the display asks, between two
// batches, and once after its last batch for the merge: never after every
// batch (include/umbra/device/host_film.h).
//
// The render runs on a device of the test's own, which renders nothing,
// takes one pass per batch, and counts the copies of its film it hands the
// host, as every device of a machine hands them (device::FilmHandOff).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "stage_render.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"

namespace umbra::delegate {
namespace {

using ::umbra::core::Error;

// The samples per pixel: one batch each, many more than a display asks for
// copies while a device takes them.
constexpr int kSamples = 64;
// How long a test waits for another thread before it gives up: long enough
// never to fail a correct render, short enough that a wrong one fails
// rather than hangs.
constexpr std::chrono::seconds kPatience{10};

// A stage of a camera and nothing to see, whose settings render the color
// var of 8 × 8 pixels at kSamples samples per pixel.
std::string StageText() {
  return std::format(R"(#usda 1.0
(
    defaultPrim = "World"
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{{
    def Camera "camera"
    {{
    }}
}}

def Scope "Render"
{{
    def RenderSettings "settings"
    {{
        rel camera = </World/camera>
        int2 resolution = (8, 8)
        int umbra:samplesPerPixel = {}
        rel products = </Render/product>
    }}

    def RenderProduct "product"
    {{
        token productName = "product.exr"
        rel orderedVars = [</Render/color>]
    }}

    def RenderVar "color"
    {{
        uniform string sourceName = "color"
    }}
}}
)",
                     kSamples);
}

// A display that counts the times it was told its pixels changed, and lets
// a device wait for the first.
class CountingDisplay final : public Display {
 public:
  void Begin(const RenderProduct& /*product*/,
             std::span<const RenderedVar> /*vars*/) override {}

  void Update(const device::PixelWindow& /*region*/) override {
    {
      const std::scoped_lock lock(mutex_);
      ++updates_;
    }
    updated_.notify_all();
  }

  void End() override {}

  // Waits, at most kPatience, until it has been updated: whether it was in
  // time.
  bool IsUpdatedInTime() {
    std::unique_lock lock(mutex_);
    return updated_.wait_for(lock, kPatience, [this] { return updates_ > 0; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable updated_;
  // The calls of Update so far.
  std::uint64_t updates_ = 0;
};

// A device that renders nothing: it takes one pass per batch into a film of
// zeros, hands its film to the host through a device::FilmHandOff, and
// counts the copies it makes. Halfway through its passes it waits for the
// host to ask for a copy, then for `display` to show it, so that the
// display shows the product while it renders.
class CopyCountingDevice final : public device::Device {
 public:
  explicit CopyCountingDevice(CountingDisplay& display) : display_(&display) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return "counter0";
  }

  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    return {};
  }

  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    const std::uint64_t floats =
        device::PlanFilm(frame).value_or(device::FilmLayout()).floats;
    const std::uint32_t half = frame.samples_per_pixel / 2;
    device::FilmHandOff hand_off(frame, film);
    const auto copy = [this](std::span<float> into) {
      std::ranges::fill(into, 0.0F);
      ++copies_;
      return std::expected<void, Error>();
    };
    auto rendered = passes.ForEachBatch(
        1, batches, [&](device::PassBatch batch) -> std::expected<void, Error> {
          ++batches_;
          if (batch.first == half) {
            asked_ = IsAskedInTime(frame);
          } else if (batch.first == half + 1) {
            shown_ = display_->IsUpdatedInTime();
          }
          return hand_off.AfterBatch(batch, floats, copy);
        });
    asks_ = frame.copies != nullptr ? frame.copies->generation() : 0;
    if (!rendered.has_value()) {
      return rendered;
    }
    return hand_off.AtTheEnd(floats, copy);
  }

  // See batches_, copies_, asks_, asked_ and shown_.
  [[nodiscard]] std::uint64_t batches() const { return batches_; }
  [[nodiscard]] std::uint64_t copies() const { return copies_; }
  [[nodiscard]] std::uint64_t asks() const { return asks_; }
  [[nodiscard]] bool asked() const { return asked_; }
  [[nodiscard]] bool shown() const { return shown_; }

 private:
  // Waits, at most kPatience, until the host has asked for a copy of the
  // film of `frame`: whether it did in time.
  static bool IsAskedInTime(const device::FrameParameters& frame) {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (frame.copies == nullptr || frame.copies->generation() == 0) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  // The display it waits for, which outlives it.
  CountingDisplay* display_;
  // The batches it rendered of the last product.
  std::uint64_t batches_ = 0;
  // The copies of its film it handed the host, the last one included.
  std::uint64_t copies_ = 0;
  // The requests for a copy the host had raised once its last batch was
  // rendered.
  std::uint64_t asks_ = 0;
  // Whether the host asked for a copy while it rendered.
  bool asked_ = false;
  // Whether the display then showed a copy while it rendered.
  bool shown_ = false;
};

// A product rendered with a display costs a copy of the device's film only
// when the display asks for one, and once after its last batch for the
// merge: never one per batch. Each copy before the last batch answers a
// request of its own, so there are at most as many as requests, plus the
// last. The display still shows the product while it renders.
TEST(DisplayTest, ADeviceCopiesItsFilmOnlyWhenTheDisplayAsks) {
  CountingDisplay display;
  CopyCountingDevice device(display);
  const std::array<device::Device*, 1> devices{&device};
  auto render = StageRender::Open(StageText(), devices, &display);
  ASSERT_TRUE(render.has_value()) << render.error().message();

  const auto frame = (*render)->RenderFrame();

  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_EQ(*frame, FrameEnd::kRendered);
  EXPECT_EQ(device.batches(), static_cast<std::uint64_t>(kSamples));
  EXPECT_TRUE(device.asked());
  EXPECT_TRUE(device.shown());
  EXPECT_LE(device.copies(), device.asks() + 1);
  EXPECT_LT(device.copies(), device.batches());
}

}  // namespace
}  // namespace umbra::delegate
