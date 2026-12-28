// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices of a render node take part in a frame's learning phase
// (include/umbra/contract/pass/learning.h explains the phase), between their
// commit of the frame and its first product.
//
// The problem. A round of the learning phase traces a small image through
// each camera that the coordinator node names, kLearningPasses passes each.
// A render node may have several devices, which should share the work, and
// the samples must be the same whichever device traces which part.
//
// The solution. LearningRender cuts each round into units: one pass of a band
// of rows of one camera's small image, of at most kBandPixels pixels. The
// devices take the units from one counter, each on its own thread, and trace
// them (Device::Learn). A unit's samples depend on its pixels and its pass
// alone, so the round's samples are the same with one device or many:
//
//   round 1, 2 cameras:  camera 0: band 0 pass 0 │ band 0 pass 1 │ ...
//                        camera 1: band 0 pass 0 │ ...
//                                  ▲ the next unit that no device has taken
//
// Each device's thread runs this loop:
//
// 1. It asks the frame's guidance for the next step (FrameGuidance::Await).
// 2. To trace a round, it takes the round's field, and traces units until
//    none is left. It sends the samples of each unit as it traces them. The
//    device that finishes the round's last unit says that the round is
//    traced. Then it asks again.
//
//    In a round for a display, each unit also gives the colors of its band,
//    which add up into the small image of its camera. The device that
//    finishes the round's last unit sends each small image, the mean of
//    every round so far, before it says that the round is traced.
// 3. To render, it takes the field of the render, or none, and the frame's
//    products start.
// 4. To stop, it takes no field. The render node leaves, or its render halts.
//
// A field arrives as the bytes that Open PGL exported. The first device that
// needs it reads it (render::backend::guiding::FieldArrays::Read), and every
// device then copies it into its own memory (Device::Guide).

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/backend/guiding/field_arrays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// The most pixels of one unit of a round: a band of whole rows of a small
// image. A CPU device makes room for kMostSampledBounces samples of each of
// them before it traces, about 19 MB.
inline constexpr std::uint32_t kBandPixels = 65'536;

// The learning phase of one frame on the devices of a render node (see the
// file's description). It is thread-safe: each device's thread calls Guide.
class LearningRender {
 public:
  // The phase of the frame whose products `renders` describe, as `guidance`
  // directs it. Both outlive it.
  LearningRender(contract::pass::FrameGuidance& guidance
                     UMBRA_LIFETIME_CAPTURE_BY_THIS,
                 std::span<const device::pipeline::ProductRender> renders
                     UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : guidance_(&guidance), renders_(renders) {}

  // Has `device` take part in the phase, on the device's thread, until the
  // phase says to render or to stop. Then hands the device the field of the
  // render, or none (Device::Guide). Fails as Device::Learn fails, and with
  // kInvalidArgument when a field's bytes do not read. The phase then stops
  // for every device.
  [[nodiscard]] std::expected<void, base::core::Error> Guide(
      device::pipeline::Device& device) UMBRA_EXCLUDES(mutex_);

  // Stops the phase for every device: the frame's render halts.
  void Halt() { guidance_->Stop(); }

 private:
  // One unit of a round: one pass of a band of a camera's small image.
  struct Unit {
    // What the device traces: the small image, with the band as its data
    // window. It has the color as its one var in a round for a display, and
    // no var otherwise.
    contract::product::FrameParameters frame;
    // The pass, within the round.
    base::quantity::PassIndex pass;
    // The product whose camera the small image is of.
    base::quantity::ProductIndex product;
  };

  // The colors of one camera's small image, added up over the passes traced.
  struct SmallImage {
    // The small image's data window.
    contract::product::PixelWindow window;
    // The sum of each pixel's colors over the passes, kSmallImageChannels
    // floats per pixel of the window, row by row.
    std::vector<float> sums;
    // The passes of each pixel in the sums, once sent.
    base::quantity::PassCount passes;
  };

  // The work of one round, made by the first device that traces it.
  struct Round {
    // The units, in the order the devices take them.
    std::vector<Unit> units;
    // The next unit that no device has taken.
    std::atomic<std::size_t> next{0};
    // The units traced, and their samples sent.
    std::atomic<std::size_t> done{0};
    // The passes of the round, kLearningPasses for each camera.
    base::quantity::PassCount passes;
  };

  // Traces units of the round of `step` on `device` until none is left.
  [[nodiscard]] std::expected<void, base::core::Error> Trace(
      device::pipeline::Device& device,
      const contract::pass::GuidanceStep& step) UMBRA_EXCLUDES(mutex_);
  // Traces `unit` of `round` on `device`, and sends its samples. Adds its
  // colors to the small image of its camera, in a round for a display. Says
  // that the round is traced when the unit is the last one traced.
  [[nodiscard]] std::expected<void, base::core::Error> TraceUnit(
      device::pipeline::Device& device,
      const contract::pass::GuidanceStep& step, Round& round, const Unit& unit);
  // Has `device` trace `unit` of the round of `step`, and returns its
  // samples. Adds the colors of the unit's band to the small image of its
  // camera, when the unit has a var.
  [[nodiscard]] std::expected<std::vector<contract::pass::LightSample>,
                              base::core::Error>
  TraceAndAdd(device::pipeline::Device& device,
              const contract::pass::GuidanceStep& step, const Unit& unit)
      UMBRA_EXCLUDES(mutex_);
  // Sends the small image of each product of `step`, in a round for a
  // display, once every unit of the round is traced.
  void SendImages(const contract::pass::GuidanceStep& step)
      UMBRA_EXCLUDES(mutex_);
  // The mean colors of the small image of `product`'s camera, once a round
  // has added kLearningPasses passes to it.
  [[nodiscard]] std::vector<float> MeansAfterRound(
      base::quantity::ProductIndex product) UMBRA_EXCLUDES(mutex_);
  // The round of `step`, made if no device has made it yet.
  [[nodiscard]] Round& RoundOf(const contract::pass::GuidanceStep& step)
      UMBRA_EXCLUDES(mutex_);
  // The units of the round of `step`: for each of its products, the bands of
  // the small image of the product's camera, kLearningPasses passes of each.
  // Makes the small image of each product that has none yet, in a round for
  // a display.
  [[nodiscard]] std::unique_ptr<Round> MakeRound(
      const contract::pass::GuidanceStep& step) UMBRA_REQUIRES(mutex_);
  // Adds a unit of `frame`, a band of the small image of `product`'s camera,
  // for each pass of a round.
  static void AddPasses(Round& round,
                        const contract::product::FrameParameters& frame,
                        base::quantity::ProductIndex product);
  // Hands `device` the field that `field` holds, or none, unless it holds
  // it already: `held`, the bytes of the field it was last handed, if any.
  [[nodiscard]] std::expected<void, base::core::Error> HandIfOther(
      device::pipeline::Device& device, std::span<const std::byte> field,
      std::optional<const std::byte*>& held);
  // The field that `bytes` hold, read the first time, or null for no bytes.
  // Fails with kInvalidArgument when the bytes do not read.
  [[nodiscard]] std::expected<
      const backend::guiding::FieldArrays * UMBRA_NULLABLE, base::core::Error>
  FieldOf(std::span<const std::byte> bytes) UMBRA_EXCLUDES(mutex_);
  // Hands `device` the field that `bytes` hold, or none, as FieldOf reads
  // it. Stops the phase when the bytes do not read.
  [[nodiscard]] std::expected<void, base::core::Error> HandField(
      device::pipeline::Device& device, std::span<const std::byte> bytes);

  // See the constructor.
  contract::pass::FrameGuidance* guidance_;
  std::span<const device::pipeline::ProductRender> renders_;
  // Guards everything below.
  std::mutex mutex_;
  // Each round, by the number of its step.
  std::map<std::uint32_t, std::unique_ptr<Round>> rounds_
      UMBRA_GUARDED_BY(mutex_);
  // The small image of each product's camera, by the product's index, in a
  // phase for a display.
  std::map<std::uint32_t, SmallImage> images_ UMBRA_GUARDED_BY(mutex_);
  // Each field read, by the address of its bytes, which stay where they are
  // until the frame ends.
  std::map<const std::byte*, backend::guiding::FieldArrays> fields_
      UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
