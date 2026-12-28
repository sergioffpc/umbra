// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device computes what it wants to know of the others from their times.
// include/umbra/contract/pass/other_devices.h says what the numbers are for.
//
// CanFinishBefore goes through the other devices one by one, and adds up the
// passes that each finishes before the time. It counts at most the passes asked
// for from each device. That keeps the numbers small, whatever the time. It
// looks at every device even after it has enough passes, because any of them
// may render a batch that ends too late.

#include "umbra/contract/pass/other_devices.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <span>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {

namespace {

// A thousandth of a pass. A pass that ends this close to a time counts as
// ending with it. The rounding errors of the times are far smaller.
constexpr double kRounding = 1e-3;

}  // namespace

void OtherDevices::Add(std::chrono::duration<double> pass_time,
                       std::chrono::duration<double> busy) {
  if (pass_time <= std::chrono::duration<double>::zero() ||
      timed_ >= kMostTimedTakers) {
    return;
  }
  pass_times_.at(timed_.Value()) = pass_time;
  busy_.at(timed_.Value()) = std::max(busy, std::chrono::duration<double>{});
  timed_ = timed_ + base::quantity::DeviceCount(1);
}

std::chrono::duration<double> OtherDevices::Fastest() const {
  const std::span<const std::chrono::duration<double>> times =
      std::span(pass_times_).first(timed_.Value());
  if (times.empty()) {
    return {};
  }
  return *std::ranges::min_element(times);
}

std::chrono::duration<double> OtherDevices::PassTimeTogether() const {
  // The rate, in passes per second.
  double rate = 0.0;
  for (const std::chrono::duration<double> time :
       std::span(pass_times_).first(timed_.Value())) {
    rate += 1.0 / time.count();
  }
  if (rate == 0.0) {
    return {};
  }
  return std::chrono::duration<double>(1.0 / rate);
}

bool OtherDevices::CanFinishBefore(base::quantity::PassCount passes,
                                   std::chrono::duration<double> time) const {
  return CanFinish(base::quantity::ImageTilePassTotal(passes.Value()), time);
}

bool OtherDevices::CanFinishBefore(base::quantity::ImageTilePassTotal work,
                                   std::chrono::duration<double> time) const {
  return CanFinish(work, time);
}

bool OtherDevices::CanFinish(base::quantity::ImageTilePassTotal work,
                             std::chrono::duration<double> time) const {
  const auto wanted = static_cast<double>(work.Value());
  double finished = 0.0;
  for (std::size_t device = 0; device < timed_.Value(); ++device) {
    // (T − e) / t: how many passes long the time is that the device has left
    // once its batch has ended. It stops at one more than the passes wanted,
    // which is enough to finish them all.
    const double ends = std::min(
        (time - busy_.at(device)) / pass_times_.at(device), wanted + 1.0);
    if (ends <= kRounding) {
      // The device's batch ends with `time` or after it.
      return false;
    }
    finished += std::ceil(ends - kRounding) - 1.0;
  }
  return finished >= wanted;
}

}  // namespace umbra::contract::pass
