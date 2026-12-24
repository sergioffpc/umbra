// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The count and the times of motion samples.
// include/umbra/render/frontend/delegate/motion_samples.h explains both, and
// holds the templates that resample.
//
// 1. CountMotionSamples counts the keys strictly inside the shutter, and adds
//    the shutter's two ends. It compares the times as floats, as Hydra holds
//    them. Otherwise a key at an end could seem to lie inside, by a rounding.
// 2. It caps the count at kMaxMotionSamples, and the outcome says so.
// 3. UniformTime gives the time of sample i of n.

#include "umbra/render/frontend/delegate/motion_samples.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {

bool IsMotionBlurred(const scene::Shutter& shutter) {
  return shutter.open < shutter.close;
}

MotionSampleCount CountMotionSamples(
    std::span<const base::quantity::FrameOffset> times,
    const scene::Shutter& shutter) {
  if (!IsMotionBlurred(shutter) || times.size() < 2) {
    return {};
  }
  const auto within = static_cast<std::size_t>(
      std::ranges::count_if(times, [&](base::quantity::FrameOffset time) {
        // Hydra's times are floats, so the shutter's ends are compared in
        // float too.
        return HydraTimeOf(time) > HydraTimeOf(shutter.open) &&
               HydraTimeOf(time) < HydraTimeOf(shutter.close);
      }));
  // The count is the shutter's two ends plus the times between them.
  const std::size_t count = within + 2;
  if (count > kMaxMotionSamples.Value()) {
    return {
        .count = kMaxMotionSamples,
        .outcome = MotionOutcome::kResampledDown,
    };
  }
  return {
      .count = MotionSamples(static_cast<std::uint32_t>(count)),
      .outcome = MotionOutcome::kSampled,
  };
}

MotionSampleCount Merge(const MotionSampleCount& lhs,
                        const MotionSampleCount& rhs) {
  return {
      .count = std::max(lhs.count, rhs.count),
      .outcome = std::max(lhs.outcome, rhs.outcome),
  };
}

base::quantity::FrameOffset UniformTime(const scene::Shutter& shutter,
                                        MotionSampleIndex index,
                                        MotionSamples count) {
  if (count < MotionSamples(2)) {
    return {};
  }
  const double fraction = static_cast<double>(index.Value()) /
                          static_cast<double>(count.Value() - 1);
  return shutter.open + ((shutter.close - shutter.open) * fraction);
}

}  // namespace umbra::render::frontend::delegate
