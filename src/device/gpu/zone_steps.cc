// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host thread of a GPU device steps through its zones.
// src/device/gpu/zone_steps.h explains zones and steps.
//
// 1. RenderZones sets the device film to zero: no pixel holds a sample of the
//    product yet.
// 2. It takes a zone from the counter (TakeZone), and may wait for it. Before
//    it waits, it has the film handed over. A zone of no pass ends the loop.
// 3. It renders the zone a step at a time. After each step, it records
//    the step's passes in the hand-off and in the counter, and asks the film
//    schedule whether a film is due.
// 4. When a copy is asked, the film goes. When it went by swap and zero, the
//    device film is set to zero again.
// 5. When the counter stops, it renders no step more.
// 6. Back to step 2. At the end, the film goes to the host a last time
//    (shared::film::FilmHandOff::AtTheEnd).

#include "zone_steps.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/shared/film/film_hand_off.h"
#include "umbra/shared/film/film_layout.h"
#include "umbra/shared/film/host_film.h"
#include "umbra/shared/film/zone_passes.h"
#include "umbra/shared/pass/batch_log.h"
#include "umbra/shared/pass/image_tile_counter.h"
#include "umbra/shared/pass/pass_feed.h"
#include "umbra/shared/product/frame_parameters.h"
#include "umbra/shared/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::internal {
namespace {

using Status = std::expected<void, base::core::Error>;

// Copies the device film of `gpu` into the span it is given, as a
// shared::film::FilmHandOff asks.
struct Copier {
  GpuSteps* gpu;
  [[nodiscard]] Status operator()(std::span<float> into) const {
    return gpu->CopyFilm(into);
  }
};

// The render of one product's zones on one GPU. It lives for one call of
// RenderZones.
class ZoneSteps {
 public:
  // The film's layout is the one that the module plans for `frame`.
  ZoneSteps(GpuSteps& gpu, const shared::product::FrameParameters& frame,
            shared::pass::ImageTileCounter& passes,
            shared::film::HostFilm& film, shared::pass::BatchLog& log)
      : gpu_(&gpu),
        passes_(&passes),
        log_(&log),
        image_(shared::product::WholeImageOf(frame.image.window)),
        layout_(
            shared::film::PlanFilm(frame).value_or(shared::film::FilmLayout())),
        hand_off_(frame, layout_, film) {}

  // Takes zones and renders them, steps 1 to 5. Fails when a step or a
  // hand-over fails.
  [[nodiscard]] Status Run() {
    if (Status cleared = gpu_->ClearFilm(); !cleared.has_value()) {
      return cleared;
    }
    while (true) {
      const shared::pass::TakenZone taken = Take();
      // A zone taken after a failed hand-over is lost with the film, as
      // every zone the device took.
      if (!taken.IsEmpty()) {
        hand_off_.Taking(Of(taken));
      }
      if (failed_.has_value()) {
        return std::unexpected(*failed_);
      }
      if (taken.IsEmpty()) {
        return {};
      }
      if (Status rendered = Render(taken); !rendered.has_value()) {
        return rendered;
      }
    }
  }

  // Gives the film to the host a last time. Called once Run returns.
  [[nodiscard]] Status End() { return hand_off_.AtTheEnd(Copy()); }

  // Tells the counter which passes the device lost. Called when Run or End
  // fails.
  void Lose() { passes_->Lose(hand_off_.Lost()); }

  // The passes of image tiles the device rendered.
  [[nodiscard]] base::quantity::ImageTilePassTotal rendered() const {
    return rendered_;
  }

 private:
  // What the host thread does before it waits for a zone: it has the film
  // handed over, and sets the device film to zero once it went.
  class Idle final : public shared::pass::FeedIdle {
   public:
    explicit Idle(ZoneSteps& steps) : steps_(&steps) {}
    void BeforeWait() override {
      began_ = std::chrono::steady_clock::now();
      steps_->log_->WaitBegan(*began_);
      if (Status handed =
              steps_->HandedOver(steps_->hand_off_.BeforeWait(steps_->Copy()));
          !handed.has_value()) {
        steps_->failed_ = handed.error();
      }
    }
    // When the thread began to wait, if it did.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> began()
        const {
      return began_;
    }

   private:
    ZoneSteps* steps_;
    std::optional<std::chrono::steady_clock::time_point> began_;
  };

  // The next zone, which may wait, and the wait in the log.
  [[nodiscard]] shared::pass::TakenZone Take() {
    Idle idle(*this);
    const shared::pass::TakenZone taken = passes_->TakeZone(
        image_, {.image_tiles = shared::product::kGpuZoneImageTiles}, idle);
    if (const auto began = idle.began(); began.has_value()) {
      log_->Waited(std::chrono::steady_clock::now() - *began);
    }
    return taken;
  }

  // Renders `taken` a step at a time, until its last pass or until the
  // counter stops.
  [[nodiscard]] Status Render(const shared::pass::TakenZone& taken) {
    for (base::quantity::PassIndex pass = taken.passes.first;
         pass < taken.passes.end && !passes_->IsStopping();) {
      const shared::pass::TakenZone step{
          .zone = taken.zone,
          .passes =
              {
                  .first = pass,
                  .end = shared::pass::StepEnd(pass, taken.passes.end),
              },
      };
      if (Status rendered = RenderStep(step); !rendered.has_value()) {
        return rendered;
      }
      pass = step.passes.end;
    }
    return {};
  }

  // Renders `step`, records it, and hands the film over when a copy is asked.
  [[nodiscard]] Status RenderStep(const shared::pass::TakenZone& step) {
    const auto counted = gpu_->RenderStep(step);
    if (!counted.has_value()) {
      return std::unexpected(counted.error());
    }
    log_->Dropped(counted->dropped);
    log_->Traced(counted->rays);
    hand_off_.Add(Of(step));
    rendered_ += step.ImageTilePasses();
    passes_->Rendered(step, image_.size());
    hand_off_.Schedule();
    if (!hand_off_.IsAsked()) {
      return {};
    }
    return HandedOver(hand_off_.Answer(Copy()));
  }

  // `handed`, the result of a hand-over. When the hand-over emptied the
  // film, the device film is set to zero, so that its next steps start
  // every pixel's mean again.
  [[nodiscard]] Status HandedOver(Status handed) {
    if (!handed.has_value() || !hand_off_.IsEmpty()) {
      return handed;
    }
    return gpu_->ClearFilm();
  }

  // Copies the device film into the span it is given.
  [[nodiscard]] Copier Copy() const { return {.gpu = gpu_}; }

  // The passes of `taken`, as the hand-off counts them.
  [[nodiscard]] static shared::film::ZonePasses Of(
      const shared::pass::TakenZone& taken) {
    return {taken.zone, taken.passes.size()};
  }

  GpuSteps* gpu_;
  shared::pass::ImageTileCounter* passes_;
  shared::pass::BatchLog* log_;
  // The zone of the whole image.
  shared::product::Zone image_;
  // The layout of the device film, which hand_off_ reads.
  shared::film::FilmLayout layout_;
  shared::film::FilmHandOff hand_off_;
  // See rendered().
  base::quantity::ImageTilePassTotal rendered_;
  // The failure of a hand-over before a wait, if one failed.
  std::optional<base::core::Error> failed_;
};

}  // namespace

std::expected<void, base::core::Error> RenderZones(
    GpuSteps& gpu, const shared::product::FrameParameters& frame,
    shared::pass::ImageTileCounter& passes, shared::film::HostFilm& film,
    shared::pass::BatchLog& log) {
  log.Allocate();
  const auto start = std::chrono::steady_clock::now();
  ZoneSteps steps(gpu, frame, passes, film, log);
  Status result = steps.Run();
  const std::uint64_t image_tiles =
      shared::product::WholeImageOf(frame.image.window).size().Value();
  // The device's passes, as passes of the whole image, rounded.
  const std::uint64_t rendered =
      image_tiles == 0
          ? 0
          : (steps.rendered().Value() + (image_tiles / 2)) / image_tiles;
  log.Record({
      .first = base::quantity::PassIndex(),
      .passes = base::quantity::PassCount(static_cast<std::uint32_t>(rendered)),
      .time = std::chrono::steady_clock::now() - start,
  });
  if (result.has_value()) {
    result = steps.End();
  }
  if (!result.has_value()) {
    steps.Lose();
  }
  return result;
}

}  // namespace umbra::device::gpu::internal

UMBRA_ASSUME_NONNULL_END
