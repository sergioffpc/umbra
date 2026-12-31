// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A clock that a test moves by hand. Both ends of a connection read the time
// through a Clock, a function that says what time it is
// (include/umbra/network/protocol/liveness.h). A test gives them a ManualClock
// in its place. The 5 s of a silence then take no time, and the test decides
// the moment at which each thing happens.
//
// This file is test support. The tests of protocol, service and run reach it
// through the library umbra_network_protocol_test_support
// (tests/network/protocol/CMakeLists.txt).

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// A clock that moves only when the test moves it. The test may move it on one
// thread while other threads read it.
class ManualClock {
 public:
  // Returns a Clock that reads this ManualClock, which outlives it.
  [[nodiscard]] Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::milliseconds(now_.load()));
    };
  }

  // Moves the clock on by `step`.
  void Advance(std::chrono::milliseconds step) { now_ += step.count(); }

 private:
  // The clock's time, in milliseconds since its epoch.
  std::atomic<std::int64_t> now_{0};
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
