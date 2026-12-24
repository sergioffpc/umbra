// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversions between Embree's types and umbra's that no ray calls. See
// include/umbra/base/bridge/embree/conversions.h for what each one means. The
// CPU device uses them in src/device/cpu/trace.h.
//
// How:
// 1. A box is copied corner by corner, number by number.
// 2. The lanes of a packet are a span over Embree's valid mask, an array that
//    says which lanes hold a ray.

#include "umbra/base/bridge/embree/conversions.h"

#include <embree4/rtcore_common.h>

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"

namespace umbra::base::bridge::embree {

RTCBounds EmbreeBounds(const math::Boxf<math::Light>& bounds) {
  return {
      .lower_x = bounds.Min().x(),
      .lower_y = bounds.Min().y(),
      .lower_z = bounds.Min().z(),
      .align0 = 0.0F,
      .upper_x = bounds.Max().x(),
      .upper_y = bounds.Max().y(),
      .upper_z = bounds.Max().z(),
      .align1 = 0.0F,
  };
}

math::Boxf<math::World> WorldBox(const RTCBounds& bounds) {
  return {
      {bounds.lower_x, bounds.lower_y, bounds.lower_z},
      {bounds.upper_x, bounds.upper_y, bounds.upper_z},
  };
}

std::span<const int> Lanes(const int* valid, unsigned int count)
    [[clang::nonblocking]] {
  // SAFETY: Embree passes a valid mask of one int per ray of the packet.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {valid, count};
  UMBRA_UNSAFE_BUFFER_END
}

}  // namespace umbra::base::bridge::embree
