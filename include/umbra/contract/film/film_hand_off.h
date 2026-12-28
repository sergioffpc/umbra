// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// When a device gives its device film to the host, and which passes the film
// holds then. include/umbra/contract/film/host_film.h owns the device film, the
// HostFilm it goes to, and swap and zero.
//
// The problem. A device renders into its film without a pause, and the host
// asks for a copy at any time. The device has to know when a copy is due, which
// passes the copy holds, and which passes it loses if it fails before the next
// copy.
//
// The solution. A FilmHandOff follows the device's passes, in each image tile:
// those the film holds, and those it is rendering. It gives the film when the
// host asks, before the device waits for passes, and at the end.

#pragma once

#include <cstdint>
#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// Decides when a device gives its film to the host, and tracks the passes that
// the device film holds, in each zone. CPU and GPU devices follow the same
// rules, so the rules are here once. The device gives its film when the host
// has asked through a new CopyRequest, and after its last pass.
//
// - On a render node, the frame has a FilmSchedule. The hand-off tells it of
//   each batch, and gives the film by swap and zero. It also gives the film
//   before the device waits for passes.
// - Without a FilmSchedule, as in the tests and benchmarks of a device, the
//   hand-off copies the film (HostFilm::Write), and the device keeps it.
//
// A device that renders batches of passes of the whole image, as a GPU does,
// drives the hand-off like this:
//
//   FilmHandOff hand_off(frame, layout, host);
//   passes.ForEachBatch(size, log, [&](PassBatch batch) {
//     hand_off.Rendering(batch);
//     render batch into the film, a running mean over hand_off.passes();
//     return hand_off.AfterBatch(batch, copy);
//   }, [&] { return hand_off.BeforeWait(copy); });
//   hand_off.AtTheEnd(copy);
//   on a failure: passes.Lose(hand_off.Lost());
//
// A device that renders image tiles, as a CPU device does, tells the hand-off
// of the passes its film holds with Add, asks the FilmSchedule with Schedule,
// and gives its film with Answer once IsAsked says that a request waits. All
// of that happens while no thread of the device writes the film.
//
// Here `copy` copies the device film into the span it receives, as in
// HostFilm::Write. Each copy goes with the passes it holds, in each zone.
class FilmHandOff {
 public:
  // Hands `host` the film of a product rendered with `frame` and laid out
  // as `layout`. All three outlive the hand-off. A batch of passes is of the
  // whole image of the frame's data window.
  FilmHandOff(const product::FrameParameters& frame
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
              HostFilm& host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(&frame),
        layout_(&layout),
        host_(&host),
        image_(product::WholeImageOf(frame.image.window)) {}

  // The passes the device film holds in the whole image, 0 when it holds
  // none. A pixel's own count is lower when the device dropped some of its
  // samples.
  [[nodiscard]] base::quantity::PassCount passes() const {
    return held_.In(image_).passes();
  }

  // Whether the device film holds no pass.
  [[nodiscard]] bool IsEmpty() const { return held_.IsEmpty(); }

  // Records that the device renders `batch` now, before AfterBatch records
  // it. A device that fails before AfterBatch returns loses the batch
  // (Lost).
  void Rendering(PassBatch batch) { rendering_ = ZonePasses(image_, {batch}); }

  // Records that the device took the passes of `passes` to render, in
  // pieces, each of which Add records once rendered. A device that fails
  // before loses those not recorded (Lost). Off the hot path: it allocates.
  void Taking(const ZonePasses& passes) { rendering_.Add(passes); }

  // Records that the device film now holds the passes of `passes` too, which
  // no copy holds yet. Off the hot path: it allocates.
  void Add(const ZonePasses& passes) {
    held_.Add(passes);
    rendering_ = Without(rendering_, passes);
    last_ = LastBatch::kKept;
  }

  // The passes lost with a device that fails: those of its device film, and
  // of the batch it was rendering, less those the host has a copy of. Off the
  // hot path: it allocates.
  [[nodiscard]] LostPasses Lost() const {
    ZonePasses taken = held_;
    taken.Add(rendering_);
    ZonePasses kept;
    host_->Read([&kept](const FilmView& view) {
      if (view.ranges != nullptr) {
        kept = *view.ranges;
      }
    });
    LostPasses lost{.ranges = Without(taken, kept), .finished = {}};
    // The feed hears of a batch once it is rendered and handed off whole.
    // So it heard of every lost pass but those of the batch in flight.
    lost.finished = ImageTilePasses(lost.ranges) -
                    ImageTilePasses(Without(rendering_, kept));
    return lost;
  }

  // Tells the frame's FilmSchedule, if the frame has one, that the device
  // rendered some passes, so that it may ask for the films.
  void Schedule() const {
    if (frame_->partial_films != nullptr) {
      frame_->partial_films->AfterBatch();
    }
  }

  // Whether a copy request was raised since the hand-off last answered one.
  [[nodiscard]] bool IsAsked() const { return Request() != served_; }

  // Answers the copy request: copies the film with `copy`, or hands it over,
  // with the passes it holds. Off the hot path.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> Answer(
      const Copier& copy) {
    served_ = Request();
    last_ = LastBatch::kCopied;
    return frame_->partial_films != nullptr
               ? HandOver(copy)
               : host_->Write(*layout_, held_, copy);
  }

  // Records `batch`, just rendered into the device film:
  // 1. Counts the batch's passes.
  // 2. Asks the frame's FilmSchedule, if the frame has one.
  // 3. When a new copy request has been raised, copies the film with
  //    `copy`, or hands it over. The copy answers the request.
  // It runs between two batches, off the hot path. It allocates.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> AfterBatch(
      PassBatch batch, const Copier& copy) {
    held_.Add(image_, {batch});
    Schedule();
    if (!IsAsked()) {
      last_ = LastBatch::kKept;
      rendering_ = ZonePasses();
      return {};
    }
    // A batch whose film fails to go stays the batch rendering: its feed
    // never heard of it.
    std::expected<void, base::core::Error> answered = Answer(copy);
    if (answered.has_value()) {
      rendering_ = ZonePasses();
    }
    return answered;
  }

  // Hands the film over with `copy` when the device is about to wait for
  // passes (FeedIdle), so that its passes can go meanwhile. It does nothing
  // when the film holds no pass, or without a FilmSchedule.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> BeforeWait(
      const Copier& copy) {
    if (frame_->partial_films == nullptr || held_.IsEmpty()) {
      return {};
    }
    return HandOver(copy);
  }

  // Gives the film to the host with `copy` once the device has rendered its
  // last pass. It does nothing when the film holds no pass, or when the host
  // has a copy that includes the last one.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> AtTheEnd(
      const Copier& copy) {
    if (frame_->partial_films != nullptr) {
      return held_.IsEmpty() ? std::expected<void, base::core::Error>()
                             : HandOver(copy);
    }
    if (last_ == LastBatch::kCopied || held_.IsEmpty()) {
      return {};
    }
    last_ = LastBatch::kCopied;
    return host_->Write(*layout_, held_, copy);
  }

 private:
  // The copy requests raised so far.
  [[nodiscard]] product::CopyRequestCount Request() const {
    return frame_->copies != nullptr ? frame_->copies->generation()
                                     : product::CopyRequestCount();
  }

  // Hands the film over to the host with `copy`, and restarts it at zero
  // passes: swap and zero.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> HandOver(
      const Copier& copy) {
    std::expected<void, base::core::Error> added =
        host_->Add(*layout_, held_, copy);
    // A hand-over that failed leaves the passes in the device film alone,
    // and lost with it.
    if (!added.has_value()) {
      return added;
    }
    held_ = ZonePasses();
    if (frame_->partial_films != nullptr) {
      frame_->partial_films->AfterHandOver();
    }
    return added;
  }

  // What the device renders, how its film is laid out, and the host's
  // copy of the film.
  const product::FrameParameters* frame_;
  const FilmLayout* layout_;
  HostFilm* host_;
  // The zone of the whole image, of every batch of passes.
  product::Zone image_;
  // The passes the device film holds, in each zone.
  ZonePasses held_;
  // The passes the device took and has not rendered yet: the batch from
  // Rendering until AfterBatch records it, or what Taking records until Add
  // does.
  ZonePasses rendering_;
  // The copy requests raised when the hand-off last answered.
  product::CopyRequestCount served_;
  // Whether the film after the latest batch is copied to the host.
  enum class LastBatch : std::uint8_t { kKept, kCopied };
  LastBatch last_ = LastBatch::kKept;
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
