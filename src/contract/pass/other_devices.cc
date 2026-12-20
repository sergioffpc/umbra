// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures a device reads of the other devices' times. See
// include/umbra/contract/pass/other_devices.h.
//
// CanFinishBefore adds up the passes each other device ends before the time,
// at most those asked from each. It reads every other device once, since
// any of them may render a batch that ends after the time.

#include "umbra/contract/pass/other_devices.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <span>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {

namespace {

// A thousandth of a pass. A pass that ends this close to a time ends with
// it: the rounding of the times is far below.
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
  const auto wanted = static_cast<double>(passes.Value());
  double finished = 0.0;
  for (std::size_t device = 0; device < timed_.Value(); ++device) {
    // The passes that end strictly before `time`, at most those wanted: the
    // m-th pass ends at e_j + m·t_j.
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
