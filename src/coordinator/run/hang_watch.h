// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How long the coordinator node waits for a render node that it hears, and
// that sends nothing of what the run waits for: a render node that hangs.
//
// The problem. Two waits of a run end only when a render node sends
// something. A suspend waits for the films of each render node that it asked
// to stop, and a learning phase waits for the light samples of each round. A
// render node whose device hangs sends neither. And it is never silent, since
// its heartbeats go on (include/umbra/network/protocol/liveness.h). So
// neither wait would end.
//
// The solution. The coordinator node times each of the two waits by the parts
// that come: a film's announcement, header or chunk, and a chunk of a round's
// light samples or small images. Here render node 2 was asked to stop, and
// sends no part of its films:
//
//   clock, s    0          5                    15
//   kStop ──────┼──────────┼────────────────────┼──▶
//               the wait   a warning            the render node is held to
//               starts                          hang (kHang)
//
// Each part starts the wait anew. After 5 s without one, the coordinator node
// warns. After 15 s, a suspend loses the render node, as it loses a silent
// one, and a learning phase fails. HangWatch times the wait.
// src/coordinator/run/frame_run.h says what a suspend does with it,
// src/coordinator/run/frame_learning.h what a learning phase does, and
// docs/adr/0093-a-suspend-does-not-wait-for-a-render-node-that-hangs.md gives
// the reasons for the numbers.

#pragma once

#include <chrono>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// How long a render node that the coordinator node hears may send no part of
// what the run waits for, before the coordinator node holds that it hangs. It
// is three times kSilence. A device that works sends a part within seconds.
inline constexpr std::chrono::seconds kHang{15};

// Times the wait for the parts that a render node sends. It reads no clock:
// its caller gives it the coordinator node's.
class HangWatch {
 public:
  // What the watch holds of the render node, as Judge gives it.
  enum class Verdict : std::uint8_t {
    // A part is still awaited: the last one came within kSilence, or the
    // warning of this wait was given already.
    kAwaited,
    // No part has come for more than kSilence. Judge says so once for each
    // wait: the caller warns.
    kSlow,
    // No part has come for more than kHang.
    kHung,
  };

  // Starts the wait anew at `now`: the wait begins, or a part has just come.
  void Restart(std::chrono::steady_clock::time_point now) {
    since_ = now;
    warned_ = Warned::kNo;
  }

  // How long no part has come, as of `now`.
  [[nodiscard]] std::chrono::steady_clock::duration Still(
      std::chrono::steady_clock::time_point now) const {
    return now - since_;
  }

  // Judges the wait as of `now`.
  [[nodiscard]] Verdict Judge(std::chrono::steady_clock::time_point now) {
    if (Still(now) > kHang) {
      return Verdict::kHung;
    }
    if (Still(now) > network::protocol::kSilence && warned_ == Warned::kNo) {
      warned_ = Warned::kYes;
      return Verdict::kSlow;
    }
    return Verdict::kAwaited;
  }

 private:
  // When the wait started, or the last part came.
  std::chrono::steady_clock::time_point since_;
  // Whether Judge has given kSlow in this wait.
  enum class Warned : std::uint8_t { kNo, kYes };
  Warned warned_ = Warned::kNo;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
