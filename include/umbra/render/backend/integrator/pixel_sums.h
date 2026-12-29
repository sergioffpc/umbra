// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a pixel adds up over the samples of one batch, and the mean that it
// hands to the film. It is the last step from a light path to a color.
//
// One sample of a pixel is one path. The path gives its pixel:
//
// - the light that it found, as the color that an eye sees (CIE XYZ,
//   include/umbra/base/colorimetry/colorimetry.h);
// - the distance, the normal and the base color of the first surface that it
//   met, and the main direction of the guiding field there.
//
// The pixel's value is the mean of its samples, and every sample counts the
// same. The pixel filter says why
// (include/umbra/render/backend/pixel/pixel_filter.h). For example, three
// samples of luminance 1, 3 and 2 nits give a pixel of 2 nits.
//
// A path that meets nothing has no distance, so its distance is infinite. One
// such path makes the mean distance of the pixel infinite too. Its normal, its
// base color and its guiding direction count as 0.
//
// Faulty samples. A fault in a shader or in the scene may give a value that is
// not a number (NaN), or one that is infinite. Such a value never goes away: a
// sum that holds one NaN stays NaN, whatever adds to it. The pixel would show a
// hole for the rest of the render. So a faulty sample is dropped before it
// reaches the sums. It is dropped whole: one faulty value in any of its
// quantities leaves every quantity, and the count of samples, as they were. The
// infinite distance of a path that meets nothing is not a fault, and is kept.
//
// A dropped sample is left out of the mean, and does not count as 0. Take four
// samples of 1, 3, NaN and 2 nits. The pixel keeps three, and their mean is
// (1 + 3 + 2) / 3 = 2 nits. Counting the faulty one as 0 would divide by 4, and
// darken the pixel to 1.5 nits.
//
// The mean of the samples kept is right on average, or unbiased, when a fault
// strikes bright and dark paths alike. The pixel is then only a little noisier,
// as a pixel of fewer samples is. When the fault strikes only the paths that
// find a certain light, that light is missing from the mean. So a device also
// counts the samples that it drops, and the run reports them per frame.
//
// The film counts the samples that each pixel kept, and gives each part of a
// render its weight by those counts
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/render/backend/pixel/accumulation.h says how the mean goes into
// the film.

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

// The distance of a camera ray that meets nothing. It is infinite, as the ray
// parameter t of such a ray is (light::kNoHit).
inline constexpr base::quantity::Meters<float> kNoHitDistance(
    __builtin_huge_valf());

// What a camera ray meets first, as a pixel sums it. Its default is what a
// ray that meets nothing gives: an infinite distance, and zeros.
struct FirstSurface {
  // The surface's distance along the ray.
  base::quantity::Meters<float> distance = kNoHitDistance;
  // The normal of the surface's shape, on the side that the ray comes from.
  // It is 0 when the ray meets nothing, so that such a ray adds nothing to
  // the pixel's sum of normals.
  base::math::Vectorf<base::math::World> normal;
  // The surface's base color. It is black when the ray meets nothing.
  base::colorimetry::Color base_color;
  // The main direction of the guiding field at the surface
  // (GuidingField::MainDirection in
  // include/umbra/render/backend/guiding/guiding_field.h), read only when a
  // product asks for the guiding var. It is 0 when the ray meets nothing, when
  // the field has no answer there or the frame no field, and when no product
  // asks for it.
  base::math::Vectorf<base::math::World> guiding;
};

// What one path gives its pixel.
struct PathSample {
  // The light that the path found, as the color that an eye sees.
  base::colorimetry::Xyz seen;
  // What the path's camera ray meets first.
  FirstSurface first;
};

// The sample of a path that has found `light` at its four `wavelengths`, and
// whose camera ray met `first`. The function turns the four amounts of light
// into the color that an eye sees, in CIE XYZ
// (include/umbra/render/backend/spectrum/observer.h).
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
         base::math::IsFinite(sample.first.guiding) &&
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
    guiding_ = guiding_ + sample.first.guiding;
    Add(sample.first.base_color.rgb, albedo_.rgb);
    Add(sample.seen.xyz, seen_.xyz);
  }

  // The mean over the samples kept. Alpha, how much of the pixel is covered,
  // is always 1. When no sample was kept, every other value is 0. The film
  // weighs the mean by samples(), so it then takes nothing from it.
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
        .guiding = scale * guiding_,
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
  // The sum of the normals. Its length is not 1, so it is a vector and not a
  // normal.
  base::math::Vectorf<base::math::World> normal_;
  // The sum of the guiding directions, a vector too.
  base::math::Vectorf<base::math::World> guiding_;
  // The sum of the distances, in meters.
  base::quantity::Meters<float> depth_{0.0F};
  // The samples kept.
  base::quantity::SampleCount samples_;
  // The samples dropped.
  base::quantity::SampleCount dropped_;
};

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
