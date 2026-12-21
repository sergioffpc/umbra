// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rays a device traces as it renders, by kind. A path starts with one
// camera ray. Each bounce casts the ray it goes on along, and each light it
// samples casts a shadow ray
// (include/umbra/render/backend/integrator/direct_light.h). So the rays of a
// sample tell how deep its path went, which samples per second hide. A scene
// whose paths bounce more costs more per sample, on any device. So rays per
// second set against samples per second tell a deeper scene from a slower
// device.
//
// A device counts the rays of a batch as its own execution strategy allows.
// It adds them to its BatchLog once the batch ends
// (include/umbra/contract/pass/batch_log.h). BM_Render reports them as rays
// per second (benchmarks/device/pipeline/render_throughput.h). The stats
// report holds them for each device and product, and `umbra stats` shows
// them (apps/umbra/diagnostics.md).

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// Is the tag of the rays a device traces. A product of a 4K frame at 256
// passes traces billions, so they are counted in 64 bits.
struct TracedRay {
  using Rep = std::uint64_t;
};

// How many rays a device traced.
using RayCount = base::quantity::Count<TracedRay>;

// The rays a device traced, by kind.
struct RayCounts {
  // The rays from the camera: one per sample.
  RayCount camera;
  // The rays that paths go on along after they meet a surface.
  RayCount bounce;
  // The rays from a surface to a point of a light, which reach the light
  // only when nothing blocks them.
  RayCount shadow;

  // The rays of every kind.
  [[nodiscard]] constexpr RayCount Total() const {
    return camera + bounce + shadow;
  }

  // Adds the rays of `other`, kind by kind.
  constexpr RayCounts& operator+=(const RayCounts& other) {
    camera += other.camera;
    bounce += other.bounce;
    shadow += other.shadow;
    return *this;
  }

  // Two counts are equal when each kind's rays are.
  [[nodiscard]] friend constexpr bool operator==(
      const RayCounts& lhs, const RayCounts& rhs) = default;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
