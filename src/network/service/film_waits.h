// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How long the devices of a render node wait for passes while one of its
// partial films goes out. This file owns the film wait and the aside wait.
//
// The problem. The devices of a render node wait now and then, and a user wants
// to know what to do about it. A slow network is one cause. A partial film is
// large, and while it is on its way, the coordinator node cannot finish adding
// it up, nor take another film of the same product. The end of the frame may
// wait for it (include/umbra/contract/metric/hints.h). But devices wait for
// other reasons too, such as another render node that has not finished. The
// whole time that they wait does not say how much of it has to do with films.
//
// The solution. Count only the part of a wait in which a film was going out. A
// film goes out from the moment the render node starts to merge it until its
// last piece is handed to the network. Here a device waits from 10 ms to 50 ms,
// and a film goes out from 20 ms to 35 ms:
//
//   time, ms         0   10  20  30  40  50  60
//   device waits         ░░░░░░░░░░░░░░░░
//   film goes out            ▒▒▒▒▒▒
//   counted                  ██████              15 ms of the 40
//
// How it is counted. The films' clock is the time that films have spent going
// out so far. It runs while a film goes out, and stands still otherwise:
//
//   time, ms         0   10  20  30  40  50  60
//   films' clock     0   0   0   10  15  15  15
//
// A device notes the films' clock as its wait begins, its mark. As the wait
// ends, the overlap is the films' clock now less the mark: here 15 − 0 = 15 ms.
// So nobody has to keep a list of when each film went.
//
// Two sums. A device waits for one of two reasons, and each has a sum of its
// own over the frame. If two devices wait at once, both waits count.
//
// - The film wait. The device has no pass at hand. The film going out may be
//   what holds up the frame.
// - The aside wait. The device stepped aside: passes are left, and it leaves
//   them to faster devices, which render them sooner
//   (include/umbra/contract/pass/takers.h,
//   docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
//   The frame goes on, so this wait blames no film.
//
// FrameFeeds (src/network/service/frame_feeds.h) keeps one FilmWaits, under its
// lock.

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

// The films' clock, and the two sums of the devices' waits. It reads no clock
// of its own: each call says when it happens. Not thread-safe.
class FilmWaits {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  using Duration = std::chrono::steady_clock::duration;

  // A reading of the films' clock: the time that films had spent going out by
  // some instant, since the render node began.
  struct Mark {
    Duration sending{};
  };

  // Records that a film goes out from `now`. The films' clock runs from here.
  // One film goes out at a time.
  void StartSending(TimePoint now);

  // Records that the film going out is out at `now`. The films' clock stands
  // still from here.
  void EndSending(TimePoint now);

  // The films' clock at `when`. `when` is no earlier than the last start or end
  // of a send, or a wait would count a negative time.
  [[nodiscard]] Mark MarkAt(TimePoint when) const;

  // Records that a device waited, for `kind`, from `start` until `now`. Adds to
  // that kind's sum how far the films' clock went on meanwhile.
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
