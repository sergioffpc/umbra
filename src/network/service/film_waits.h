// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node counts its devices' waits for passes against its partial
// films' sends. A device that waits while a film of its render node goes out
// may wait on that film. Only the part of the wait that a film spent going
// out counts. The count keeps two sums apart, by why the device waits:
//
// - The film wait: the device has no pass at hand. A film's send may then
//   hold the frame open.
// - The aside wait: the device stepped aside, and leaves the product's tail
//   to faster devices
//   (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
//   The other devices still render, so the frame goes on.
//
// FrameFeeds (src/network/service/frame_feeds.h) keeps one, under its lock.

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// Why a device waits for passes.
enum class WaitKind : std::uint8_t {
  // It has no pass at hand.
  kForPasses,
  // It stepped aside: the passes at hand are left to the other devices.
  kAside,
};

// The films' sends over time, and the devices' waits that overlapped them,
// summed by WaitKind. It reads no clock: each call says when it happens. Not
// thread-safe.
class FilmWaits {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  using Duration = std::chrono::steady_clock::duration;

  // An instant on the clock of the films' sends: the time films had spent
  // going out by then, since the render node began.
  struct Mark {
    Duration sending{};
  };

  // Records that a film goes out from `now`.
  void StartSending(TimePoint now);

  // Records that the film going out is out at `now`. Its time counts into
  // the films' clock.
  void EndSending(TimePoint now);

  // The mark of `when`. `when` is no earlier than the last send's start or
  // end, or a wait would count a negative time.
  [[nodiscard]] Mark MarkAt(TimePoint when) const;

  // Records that a device waited, for `kind`, from `start` until `now`. The
  // time a film went out meanwhile counts into that kind's sum.
  void Waited(const Mark& start, TimePoint now, WaitKind kind);

  // Begins a frame: both sums restart from zero. The films' clock goes on,
  // as a film may still go out.
  void NewFrame();

  // The film wait since the frame began, summed over the devices.
  [[nodiscard]] Duration film_wait() const { return film_wait_; }

  // The aside wait since the frame began, summed over the devices.
  [[nodiscard]] Duration aside_wait() const { return aside_wait_; }

 private:
  // The time the films sent whole spent going out.
  Duration sent_time_{};
  // When the film going out, if any, began to go.
  std::optional<TimePoint> sending_since_;
  // See film_wait().
  Duration film_wait_{};
  // See aside_wait().
  Duration aside_wait_{};
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
