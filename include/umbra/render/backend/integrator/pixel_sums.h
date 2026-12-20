// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a pixel adds up over the samples of one batch, and the mean it hands
// to the film. The code is single-source, on the hot path, and does not
// allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Each sample of a pixel is one path. A path gives the pixel the light it
// carries. It also gives three facts about the first surface it meets: the
// surface's distance, its normal and its base color. Every path weighs the
// same, so a pixel's value is the mean of its paths. The pixel filter says
// why (include/umbra/render/backend/pixel/pixel_filter.h).
//
// A path that meets nothing has no distance, so its distance is infinite.
// One such path makes the pixel's mean distance infinite. The path's normal
// and base color count as 0.
//
// A sample that is not finite is dropped whole, before it reaches the sums.
// A NaN or an infinity comes from a fault, in a shader or in the scene. The
// film cannot take one in (include/umbra/render/backend/pixel/accumulation.h).
// So a sample with one such value in any of its quantities leaves every
// quantity, and the count, as they were. The infinite distance of a path that
// meets nothing is a value, and is kept.
//
// Dropping a sample keeps the pixel unbiased. The samples of a pixel are
// independent, and each is an unbiased estimate of the pixel. So the mean of
// the N − k samples kept is as unbiased as the mean of all N. Only its
// variance grows, a little, as for a pixel of fewer samples. The film counts
// the samples each pixel kept, and weighs its folds by those counts
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). So no
// fold needs to know of the drop. A device counts the samples it drops, and
// the run reports them per frame.

#pragma once

#include <array>
#include <cstdint>
#include <tuple>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The distance of a camera ray that meets nothing. It is infinite, as the
// ray parameter t of such a ray is (light::kNoHit).
inline constexpr base::quantity::Meters<float> kNoHitDistance(
    __builtin_huge_valf());

// What a camera ray meets first, as a pixel sums it. Its default is what a
// ray that meets nothing gives: an infinite distance, and zeros.
struct FirstSurface {
  // The surface's distance along the ray.
  base::quantity::Meters<float> distance = kNoHitDistance;
  // The surface's geometric normal, which faces the ray. It is 0 for a miss,
  // so that a miss adds nothing to the pixel's sum of normals.
  base::math::Vectorf<base::math::World> normal;
  // The surface's base color. It is black for a miss.
  base::colorimetry::Color base_color;
};

// What one path gives its pixel.
struct PathSample {
  // The light the path carries, as the observer sees it.
  base::colorimetry::Xyz seen;
  // What the path's camera ray meets first.
  FirstSurface first;
};

// The sample of a path that ends with `light` at `wavelengths`, and whose
// camera ray met `first`. The observer sees the light in CIE XYZ.
UMBRA_HOST_DEVICE [[nodiscard]] inline PathSample PathSampleOf(
    const spectrum::SampledSpectrum& light,
    const spectrum::PathWavelengths& wavelengths, const FirstSurface& first,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  return {
      .seen = spectrum::ToXyz(light, wavelengths, tables),
      .first = first,
  };
}

namespace pixel_sums_internal {

// Whether each of `numbers`, the channels of a color, is finite.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(
    const std::array<float, 3>& numbers) UMBRA_NONBLOCKING {
  return base::math::IsFinite(std::get<0>(numbers)) &&
         base::math::IsFinite(std::get<1>(numbers)) &&
         base::math::IsFinite(std::get<2>(numbers));
}

// Whether `sample` can be summed: each of its values is finite, but for the
// +∞ distance of a ray that meets nothing.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsSummable(const PathSample& sample)
    UMBRA_NONBLOCKING {
  return IsFinite(sample.seen.xyz) && IsFinite(sample.first.base_color.rgb) &&
         base::math::IsFinite(sample.first.normal) &&
         (base::math::IsFinite(sample.first.distance.Value()) ||
          sample.first.distance == kNoHitDistance);
}

}  // namespace pixel_sums_internal

// The sums of one pixel over a batch's samples. Each sum is 0 before the
// first sample.
class PixelSums {
 public:
  // Adds `sample` to the sums, unless it is not finite. A sample dropped
  // leaves every sum and the count of samples as they were, and counts as
  // dropped. See the file's description.
  UMBRA_HOST_DEVICE void Add(const PathSample& sample) UMBRA_NONBLOCKING {
    if (!pixel_sums_internal::IsSummable(sample)) {
      dropped_ += base::quantity::SampleCount(1);
      return;
    }
    samples_ += base::quantity::SampleCount(1);
    // A sum that holds an infinite distance stays infinite whatever finite
    // distance is added to it. So the mean stays infinite too.
    depth_ += sample.first.distance;
    normal_ = normal_ + sample.first.normal;
    Add(sample.first.base_color.rgb, albedo_.rgb);
    Add(sample.seen.xyz, seen_.xyz);
  }

  // The mean over the samples kept. Alpha is always 1. When none was kept,
  // every other value is 0. The film weighs the mean by samples().
  UMBRA_HOST_DEVICE [[nodiscard]] pixel::PixelValue Mean() const
      UMBRA_NONBLOCKING {
    // The samples kept, as the number the sums divide by.
    const std::uint32_t kept = samples_.Value();
    const float scale = kept > 0 ? 1.0F / static_cast<float>(kept) : 0.0F;
    return {
        .color = {.xyz = Scaled(seen_.xyz, scale)},
        .alpha = 1.0F,
        .albedo = {.rgb = Scaled(albedo_.rgb, scale)},
        .depth = scale * depth_,
        .normal = scale * normal_,
    };
  }

  // The samples kept, which the mean averages.
  UMBRA_HOST_DEVICE [[nodiscard]] base::quantity::SampleCount samples() const
      UMBRA_NONBLOCKING {
    return samples_;
  }

  // The samples dropped as not finite.
  UMBRA_HOST_DEVICE [[nodiscard]] base::quantity::SampleCount dropped() const
      UMBRA_NONBLOCKING {
    return dropped_;
  }

 private:
  // Adds `values`, the channels of a color, to `sums`, channel by channel.
  UMBRA_HOST_DEVICE static void Add(const std::array<float, 3>& values,
                                    std::array<float, 3>& sums)
      UMBRA_NONBLOCKING {
    std::get<0>(sums) += std::get<0>(values);
    std::get<1>(sums) += std::get<1>(values);
    std::get<2>(sums) += std::get<2>(values);
  }

  // `sums`, the channels of a color, each times `scale`.
  UMBRA_HOST_DEVICE [[nodiscard]] static std::array<float, 3> Scaled(
      const std::array<float, 3>& sums, float scale) UMBRA_NONBLOCKING {
    return {
        scale * std::get<0>(sums),
        scale * std::get<1>(sums),
        scale * std::get<2>(sums),
    };
  }

  // The sum of the light seen.
  base::colorimetry::Xyz seen_;
  // The sum of the base colors.
  base::colorimetry::Color albedo_;
  // The sum of the normals. A sum of normals is a vector, and not a normal.
  base::math::Vectorf<base::math::World> normal_;
  // The sum of the distances, in meters.
  base::quantity::Meters<float> depth_{0.0F};
  // The samples kept.
  base::quantity::SampleCount samples_;
  // The samples dropped.
  base::quantity::SampleCount dropped_;
};

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
