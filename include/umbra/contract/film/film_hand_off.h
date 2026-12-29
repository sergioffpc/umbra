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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// Decides when a device gives its film to the host, and tracks the passes that
// the device film holds, in each zone. CPU and GPU devices follow the same
// rules, so the rules are here once. The device gives its film when the host
// has asked through a new CopyRequest, and after its last pass.
//
// - On a render node, the frame has a FilmSchedule. The hand-off tells it of
//   the passes rendered, and gives the film by swap and zero. It also gives
//   the film before the device waits for a zone.
// - Without a FilmSchedule, as in the tests and benchmarks of a device, the
//   hand-off copies the film (HostFilm::Write), and the device keeps it.
//
// A device tells the hand-off of the zone it takes with Taking, of the passes
// its film holds with Add, asks the FilmSchedule with Schedule, and gives its
// film with Answer once IsAsked says that a request waits. All of that happens
// while no thread of the device writes the film.
//
// Here `copy` copies the device film into the span it receives, as in
// HostFilm::Write. Each copy goes with the passes it holds, in each zone.
//
// The passes of an image tile come in order. So the passes the host holds of
// an image tile come before those the device film holds of it, and those
// before the passes the device is rendering.
class FilmHandOff {
 public:
  // Hands `host` the film of a product rendered with `frame` and laid out
  // as `layout`. All three outlive the hand-off.
  FilmHandOff(const product::FrameParameters& frame
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
              HostFilm& host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(&frame), layout_(&layout), host_(&host) {}

  // The passes the device film holds, in each zone. A pixel's own count is
  // lower when the device dropped some of its samples.
  [[nodiscard]] const ZonePasses& held() const UMBRA_LIFETIMEBOUND {
    return held_;
  }

  // Whether the device film holds no pass.
  [[nodiscard]] bool IsEmpty() const { return held_.IsEmpty(); }

  // Records that the device took the passes of `passes` to render, in
  // pieces, each of which Add records once rendered. A device that fails
  // before loses those not recorded (Lost). Off the hot path: it allocates.
  void Taking(const ZonePasses& passes) { rendering_.Add(passes); }

  // Records that the device film now holds the passes of `passes` too, which
  // no copy holds yet. Off the hot path: it allocates.
  void Add(const ZonePasses& passes) {
    held_.Add(passes);
    rendering_ = Without(rendering_, passes);
    last_ = LastPasses::kKept;
  }

  // The passes lost with a device that fails: those of its device film, and
  // those it was rendering, less those the host has a copy of. Swap and zero
  // empties the device film as the host takes it in, so the host holds none
  // of the passes of the device film. A copy leaves the device film whole, so
  // the host holds the first passes of the device film. Off the hot path: it
  // allocates.
  [[nodiscard]] LostPasses Lost() const {
    ZonePasses taken = held_;
    taken.Add(rendering_);
    if (frame_->partial_films == nullptr) {
      host_->Read([&taken](const FilmView& view) {
        taken = view.zones != nullptr ? Without(taken, *view.zones) : taken;
      });
    }
    // The feed hears of passes once they are rendered. So it heard of every
    // lost pass but those the device was rendering.
    return {
        .passes = taken,
        .finished = ImageTilePasses(taken) - ImageTilePasses(rendering_),
    };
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
    last_ = LastPasses::kCopied;
    return frame_->partial_films != nullptr
               ? HandOver(copy)
               : host_->Write(*layout_, held_, copy);
  }

  // Hands the film over with `copy` when the device is about to wait for
  // a zone (FeedIdle), so that its passes can go meanwhile. It does nothing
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
    if (last_ == LastPasses::kCopied || held_.IsEmpty()) {
      return {};
    }
    last_ = LastPasses::kCopied;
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
  // The passes the device film holds, in each zone.
  ZonePasses held_;
  // The passes the device took and has not rendered yet: what Taking records
  // until Add does.
  ZonePasses rendering_;
  // The copy requests raised when the hand-off last answered.
  product::CopyRequestCount served_;
  // Whether the film after the latest passes added is copied to the host.
  enum class LastPasses : std::uint8_t { kKept, kCopied };
  LastPasses last_ = LastPasses::kKept;
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
