// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How many rays a device traces as it renders, by kind. This file owns the
// three kinds of rays that umbra counts.
//
// The kinds. A ray is a straight line along which umbra looks for the nearest
// surface. A path of light starts at the camera, and goes from surface to
// surface (include/umbra/render/backend/integrator/indirect_light.h). It is
// made of rays:
//
// - One camera ray, from the camera into the scene.
// - A bounce ray each time the path goes on from a surface.
// - A shadow ray at a surface, toward a point of a light. It tells whether
//   something blocks that light
//   (include/umbra/render/backend/integrator/direct_light.h). When the point
//   would send the camera no light anyway, no shadow ray is traced.
//
//   camera ──camera ray──▶ floor ──bounce ray──▶ wall
//                            │                     │
//                        shadow ray            shadow ray
//                            ▼                     ▼
//                          light                 light
//
// Why umbra counts them. Say that a render gets slower, in samples per second.
// Two causes look the same: the device is slower, or the paths of this scene
// are longer. The rays tell them apart. The path above is one sample of 4 rays.
// In a scene where a sample takes 8 rays, a device renders about half as many
// samples per second, at the same number of rays per second.
//
// Where the counts go. A device counts the rays of each batch, and adds them to
// its BatchLog (include/umbra/contract/pass/batch_log.h). The stats report
// gives them for each device and product, and `umbra stats` shows them
// (apps/umbra/diagnostics.md). The benchmark BM_Render reports them per second
// (benchmarks/device/pipeline/render_throughput.h).

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The tag of the rays a device traces. A 4K frame of 256 passes has 2.1 billion
// camera rays alone, so rays are counted in 64 bits.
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
  // The rays from a surface to a point of a light. The light reaches the
  // surface only when nothing blocks its ray.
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
