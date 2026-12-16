// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a pixel adds up over the samples of one batch, and the mean it hands to
// the film. Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Each sample of a pixel is one path. A path gives the pixel the light it
// carries, and a few facts about the first surface it meets: how far it is, how
// it faces, and its base color. Every path weighs the same, so a pixel's value
// is the mean of its paths (include/umbra/film/pixel_filter.h says why).
//
// A path that meets nothing has no distance, so its distance is infinite. One
// such path makes the pixel's mean distance infinite. Its other values count
// as 0.

#pragma once

#include <array>
#include <cstdint>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"
#include "umbra/film/accumulation.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The distance of a camera ray that meets nothing. It is infinite, as the t of
// such a ray is (light::kNoHit).
inline constexpr core::Meters<float> kNoHitDistance(__builtin_huge_valf());

// The sums of one pixel over a batch's samples; 0 before the first.
class PixelSums {
 public:
  // Adds what a camera ray meets first: the distance to it along the ray, its
  // normal there, which faces the ray, and its base color.
  UMBRA_HOST_DEVICE void AddHit(
      core::Meters<float> distance, const math::Normalf<math::World>& normal,
      const device::Color& base_color) UMBRA_NONBLOCKING {
    depth_ += distance;
    normal_ = normal_ + normal.AsVector();
    Add(base_color.rgb, albedo_);
  }

  // Adds a camera ray that meets nothing.
  UMBRA_HOST_DEVICE void AddMiss() UMBRA_NONBLOCKING {
    // The sum stays infinite whatever finite distance is added to it, and so
    // does the mean.
    depth_ = kNoHitDistance;
  }

  // Adds the light of one path, as the observer sees it.
  UMBRA_HOST_DEVICE void AddLight(const device::Xyz& seen) UMBRA_NONBLOCKING {
    Add(seen.xyz, seen_);
  }

  // The mean over the `samples` added. All 0 when there are none, which the
  // film's running mean then ignores.
  UMBRA_HOST_DEVICE [[nodiscard]] film::PixelValue MeanOver(
      std::uint32_t samples) const UMBRA_NONBLOCKING {
    const float scale = samples > 0 ? 1.0F / static_cast<float>(samples) : 0.0F;
    return {
        .color = {.xyz = Scaled(seen_, scale)},
        .alpha = 1.0F,
        .albedo = Scaled(albedo_, scale),
        .depth = scale * depth_,
        .normal =
            {
                scale * normal_.x(),
                scale * normal_.y(),
                scale * normal_.z(),
            },
    };
  }

 private:
  // Adds `values` to `sums`, channel by channel.
  UMBRA_HOST_DEVICE static void Add(const std::array<float, 3>& values,
                                    std::array<float, 3>& sums)
      UMBRA_NONBLOCKING {
    std::get<0>(sums) += std::get<0>(values);
    std::get<1>(sums) += std::get<1>(values);
    std::get<2>(sums) += std::get<2>(values);
  }

  // `sums`, each times `scale`.
  UMBRA_HOST_DEVICE [[nodiscard]] static std::array<float, 3> Scaled(
      const std::array<float, 3>& sums, float scale) UMBRA_NONBLOCKING {
    return {
        scale * std::get<0>(sums),
        scale * std::get<1>(sums),
        scale * std::get<2>(sums),
    };
  }

  // The light seen, in CIE XYZ.
  std::array<float, 3> seen_{};
  // The base colors, in ACEScg.
  std::array<float, 3> albedo_{};
  // The normals. A sum of them is a vector, and not a normal.
  math::Vectorf<math::World> normal_;
  // The distances.
  core::Meters<float> depth_{0.0F};
};

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
