// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device sizes its zones. include/umbra/contract/pass/zone_size.h says
// what the rules are for, and include/umbra/contract/pass/batch_size.h how the
// share and the limit in time come about, for passes.
//
// InTime finds the largest work in time by bisection. With more work, the
// device ends later, and the others have less to do, so they end no later. So
// if some work is late, more work is late too, and the bisection halves the
// range where the largest work in time may lie until one number is left.

#include "umbra/contract/pass/zone_size.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/other_devices.h"

namespace umbra::contract::pass {

namespace {

// A thousandth of a pass of an image tile. A share that ends this close above
// a whole number rounds down, since the excess is a rounding error.
constexpr double kRounding = 1e-3;

}  // namespace

ZoneLimit ZoneSize::Next(const SharedWork& shared) const {
  const std::optional<std::chrono::duration<double>> time = ImageTilePassTime();
  // A device that starts a product before the others have joined cannot tell
  // how fast they will render the rest: it takes its first zone.
  if (!time.has_value() || (product_ == Product::kStarting &&
                            shared.others.company() == Company::kToCome)) {
    return {.image_tiles = first_, .work = kAllWork};
  }
  return {
      .image_tiles = kAllImageTiles,
      .work = std::min(ShareOf(shared, *time), InTime(shared, *time)),
  };
}

void ZoneSize::Rendered(base::quantity::SampleTotal samples,
                        std::chrono::duration<double> time) {
  if (samples == base::quantity::SampleTotal()) {
    return;
  }
  const std::chrono::duration<double> newest =
      time / static_cast<double>(samples.Value());
  product_ = Product::kStarted;
  if (!sample_time_.has_value()) {
    sample_time_ = newest;
    return;
  }
  *sample_time_ += kPassTimeWeight * (newest - *sample_time_);
}

base::quantity::ImageTilePassTotal ZoneSize::ShareOf(
    const SharedWork& shared, std::chrono::duration<double> time) {
  if (shared.devices <= base::quantity::DeviceCount(1) ||
      shared.left == base::quantity::ImageTilePassTotal()) {
    return kAllWork;
  }
  const auto left = static_cast<double>(shared.left.Value());
  double part = 0.0;
  if (shared.others.timed() + base::quantity::DeviceCount(1) ==
      shared.devices) {
    // L · r / (r + R), with times T = 1/R and t = 1/r: L · T / (T + t).
    const std::chrono::duration<double> together =
        shared.others.PassTimeTogether();
    part = left * (together / (together + time));
  } else {
    part = left / (2.0 * static_cast<double>(shared.devices.Value()));
  }
  return base::quantity::ImageTilePassTotal(std::max<std::uint64_t>(
      static_cast<std::uint64_t>(std::max(std::ceil(part - kRounding), 0.0)),
      1));
}

base::quantity::ImageTilePassTotal ZoneSize::InTime(
    const SharedWork& shared, std::chrono::duration<double> time) {
  const OtherDevices& others = shared.others;
  if (shared.left == base::quantity::ImageTilePassTotal() ||
      others.timed() == base::quantity::DeviceCount() ||
      time <= others.Fastest()) {
    return kAllWork;
  }
  const std::uint64_t left = shared.left.Value();
  // No work is always in time. The bisection keeps `in_time` in time, and
  // `late` and all work above it late.
  std::uint64_t in_time = 0;
  std::uint64_t late = left + 1;
  while (late - in_time > 1) {
    const std::uint64_t work = in_time + ((late - in_time) / 2);
    if (others.CanFinishBefore(base::quantity::ImageTilePassTotal(left - work),
                               time * static_cast<double>(work))) {
      late = work;
    } else {
      in_time = work;
    }
  }
  return base::quantity::ImageTilePassTotal(in_time);
}

}  // namespace umbra::contract::pass
