// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Accumulation: how a device takes the samples of a pixel into its device
// film. The device film is the device's own memory of the image it renders. It
// holds, for each pixel, the mean of the samples the device has rendered so far
// (include/umbra/contract/film/film_layout.h).
//
// The problem. A pixel needs many samples, and a device renders them a few at a
// time, in batches. An image also holds more than colors. A render var is one
// quantity that the image holds for each pixel, such as the color, or the
// distance to the surface seen. Each var has its own part of the film, called a
// plane. So after each batch, a device has to bring every plane up to date. The
// planes also have to agree on how many samples they average.
//
// The solution. A device takes a batch into a pixel in three steps:
//
// 1. The integrator renders the pixel's samples of the batch, and sums them. It
//    drops a sample that is not finite, and keeps the other m
//    (include/umbra/render/backend/integrator/pixel_sums.h).
// 2. The integrator divides the sums by m. The result is a PixelValue: the
//    mean of the batch, for each quantity that a var can hold
//    (include/umbra/contract/product/image.h).
// 3. AccumulatePixel takes the PixelValue into every plane of the film at once,
//    and adds m to the pixel's count:
//
//   the batch                    the pixel, in the film
//     color and alpha  ───────▶    color plane
//     depth            ───────▶    depth plane
//     normal           ───────▶    normal plane
//     albedo           ───────▶    albedo plane
//     m samples kept   ───────▶    count plane
//
// The film holds only the planes of the vars that the image asks for.
//
// The running mean. A plane holds a mean, not a sum, and UpdateMean moves the
// mean toward each new batch
// (include/umbra/contract/film/film_layout.h). The more samples the pixel
// already holds, the less a batch moves it. For example, a pixel holds 3
// samples of mean depth 2 m. A batch of 1 sample of 6 m makes it 4 samples, and
// moves the mean a quarter of the way from 2 to 6, to 3 m.
//
// Each pixel is weighed by its own count, since a pixel that dropped samples
// holds fewer than its neighbors. All planes of a pixel share that count, and
// are updated together, so they always agree
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
//
// Values that are not finite. A NaN is the result of a calculation without an
// answer, such as 0/0. Any sum with a NaN in it is a NaN, so one such sample
// would spoil its pixel for good. An infinity stays in a mean in the same way.
// So the integrator drops such a sample, and AccumulatePixel expects finite
// values. The depth is the one exception. A ray that meets nothing has an
// infinite depth, and that is a true answer.
//
// The host's merge of the films and the coordinator node also use the film's
// layout and the running mean, so those lie with the film. This file holds what
// only a device renders with. The code is single-source
// (include/umbra/base/core/single_source.h), runs on the hot path and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <tuple>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::pixel {

// The values of a pixel over a batch. Each value is the mean of the batch's
// samples (include/umbra/render/backend/integrator/pixel_sums.h).
struct PixelValue {
  // The mean of the samples' light, as the observer, a standard eye, sees it
  // (include/umbra/render/backend/spectrum/observer.h).
  base::colorimetry::Xyz color;
  // The share of the pixel that is covered by what the camera sees, from 0 to
  // 1 (include/umbra/contract/product/render_vars.h).
  float alpha = 0.0F;
  // The albedo that the denoiser reads. It is the mean of the base colors of
  // the surfaces that the samples meet first. A sample whose ray meets nothing
  // counts as black.
  base::colorimetry::Color albedo;
  // The mean distance to the first hit, along the ray. It is infinite when
  // any sample's ray meets nothing.
  base::quantity::Meters<float> depth{0.0F};
  // The mean of the geometric normals of the surfaces that the samples meet
  // first. Each normal faces its ray, and a ray that meets nothing adds 0. The
  // mean is not brought back to length 1, so it is a vector and not a normal
  // (include/umbra/base/math/values.h). It is shorter than 1 where the normals
  // differ or some rays meet nothing, and 0 where all of them do.
  base::math::Vectorf<base::math::World> normal;
  // The mean of the main directions of the guiding field at the surfaces that
  // the samples meet first (include/umbra/contract/product/render_vars.h). A
  // sample without one adds 0. Like the normal, it is a vector, shorter than 1
  // where the directions differ.
  base::math::Vectorf<base::math::World> guiding;
};

// What a pixel's value gives one var, as the film holds it. The channels
// are plain numbers, in the unit that the var is documented in
// (include/umbra/contract/product/image.h).
struct PixelChannels {
  // The channels, `count` of them, then zeros.
  std::array<float, 4> values{};
  // How many channels the var has.
  base::quantity::ChannelCount count;
};

// The channels that `value` gives a var of `source`. Here the quantities
// become the film's plain numbers. A depth becomes its meters, a color its
// three channels, and the normal and the guiding direction their three
// components.
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelChannels ChannelsOf(
    const PixelValue& value,
    contract::product::VarSource source) UMBRA_NONBLOCKING {
  const auto three = [](const std::array<float, 3>& values) {
    return PixelChannels{
        .values =
            {
                std::get<0>(values),
                std::get<1>(values),
                std::get<2>(values),
            },
        .count = base::quantity::ChannelCount(3),
    };
  };
  switch (source) {
    case contract::product::VarSource::kColor:
      return {
          .values =
              {
                  std::get<0>(value.color.xyz),
                  std::get<1>(value.color.xyz),
                  std::get<2>(value.color.xyz),
                  value.alpha,
              },
          .count = base::quantity::ChannelCount(4),
      };
    case contract::product::VarSource::kDepth:
      return {
          .values = {value.depth.Value()},
          .count = base::quantity::ChannelCount(1),
      };
    case contract::product::VarSource::kNormal:
      return three({value.normal.x(), value.normal.y(), value.normal.z()});
    case contract::product::VarSource::kAlbedo:
      return three(value.albedo.rgb);
    case contract::product::VarSource::kGuiding:
      return three({value.guiding.x(), value.guiding.y(), value.guiding.z()});
  }
  return {};
}

// `value` as a camera of exposure scale `exposure_scale` records it. The
// exposure says how much the camera brightens the light that reaches the film
// (include/umbra/render/frontend/delegate/light.h). It changes nothing else. So
// the function scales the color, the one quantity of a PixelValue that holds
// light. The alpha, the albedo, the depth and the normal describe the scene,
// and stay as they are. Every var of light then scales alike, so light vars
// that split the color still sum to it.
//
// The scale is finite and positive. The render delegate gives 1 for a
// camera whose exposure is not
// (include/umbra/render/frontend/delegate/camera_prim.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelValue Exposed(
    PixelValue value,
    // NOLINTNEXTLINE(custom-umbra-unit-parameter): a linear scale has no unit.
    float exposure_scale) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsFinite(exposure_scale) && exposure_scale > 0.0F,
                "the render delegate gives a camera of an invalid exposure a "
                "scale of 1");
  for (float& channel : value.color.xyz) {
    channel *= exposure_scale;
  }
  return value;
}

namespace accumulation_internal {

// Whether every one of `numbers` is finite.
template <std::size_t kCount>
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(
    const std::array<float, kCount>& numbers) UMBRA_NONBLOCKING {
  return std::apply(
      [](const auto... number) {
        return (base::math::IsFinite(number) && ...);
      },
      numbers);
}

// Whether `depth` is one a pixel may have: finite, or +∞ when a ray meets
// nothing. A depth is never NaN.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsDepth(
    base::quantity::Meters<float> depth) UMBRA_NONBLOCKING {
  return base::math::IsFinite(depth.Value()) ||
         depth > base::quantity::Meters<float>();
}

// Takes `channels`, the mean of a batch, into `pixel`, the floats a pixel
// has in a plane, weighted as `counts` says. The plane takes the first
// channels, as many as it has floats. It takes 0 into any float beyond them.
UMBRA_HOST_DEVICE inline void UpdatePixel(
    const PixelChannels& channels, const contract::film::PassCounts& counts,
    std::span<float> pixel) UMBRA_NONBLOCKING {
  const std::span<const float> given =
      std::span(channels.values).first(channels.count.Value());
  auto next = pixel.begin();
  for (const float channel :
       given.first(given.size() < pixel.size() ? given.size() : pixel.size())) {
    *next = contract::film::UpdateMean(*next, channel, counts);
    ++next;
  }
  for (; next != pixel.end(); ++next) {
    *next = contract::film::UpdateMean(*next, 0.0F, counts);
  }
}

// The samples a pixel holds before a batch. They are those its count
// `count` says, or none when the film holds no pass.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::SampleCount
SamplesBefore(const contract::film::PassCounts& counts,
              float count) UMBRA_NONBLOCKING {
  return counts.before == base::quantity::SampleCount()
             ? base::quantity::SampleCount()
             : contract::film::SamplesOf(count);
}

// The counts that weigh a pixel's update, from its `own` counts. A pixel with
// no sample at all, before or in the batch, takes the value whole, as the first
// batch of 1 sample would be taken.
UMBRA_HOST_DEVICE [[nodiscard]] inline contract::film::PassCounts WeightsOf(
    const contract::film::PassCounts& own) UMBRA_NONBLOCKING {
  return own.before + own.batch == base::quantity::SampleCount()
             ? contract::film::PassCounts{
                   .before = base::quantity::SampleCount(),
                   .batch = base::quantity::SampleCount(1),
               }
             : own;
}

// The floats of `film` that `plane` holds of pixel `pixel`: one for each of
// the plane's channels.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::span<float> PixelFloats(
    std::span<float> film, const contract::film::FilmPlane& plane,
    base::quantity::PixelIndex pixel) UMBRA_NONBLOCKING {
  // The pixels before `pixel` in the plane, each of its channels.
  const base::quantity::PixelCount before =
      pixel - base::quantity::PixelIndex();
  const contract::film::FilmFloatIndex first =
      plane.offset + contract::film::FloatsOf(before, plane.channels);
  return film.subspan(first.Position(), plane.channels.Value());
}

}  // namespace accumulation_internal

// Takes `value`, the mean of a batch, into each plane of `layout` in
// `film`, by UpdateMean. `pixel` is the pixel's index in the data window
// (PixelIndexOf).
//
// Each plane takes the first channels of its source, as many as the plane
// has. It takes 0 into the channels it has beyond them. So a plane of three
// channels drops a color's alpha, and a depth plane of two channels holds 0
// in its second.
//
// The two counts of `counts` differ in what they count:
// - `counts.before` is the passes that the whole film holds before the batch;
// - `counts.batch` is m, the batch's samples of this pixel that the integrator
//   kept.
//
// The pixel's own n, the samples it holds before the batch, is its count in the
// film. When the film holds no pass, n is 0, whatever the film's memory holds
// from an earlier product. The pixel's count becomes n + m, at most
// kMostSamplesCounted. A pixel of n + m = 0 takes the value as it is, so that
// it too holds nothing of an earlier product.
//
// Preconditions:
// - `value` is finite, except a depth of +∞;
// - the pixel lies in the film;
// - `film` holds at least the floats of `layout`.
UMBRA_HOST_DEVICE inline void AccumulatePixel(
    const PixelValue& value, const contract::film::PassCounts& counts,
    base::quantity::PixelIndex pixel, const contract::film::FilmLayout& layout,
    std::span<float> film) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(accumulation_internal::IsFinite(value.color.xyz) &&
                    base::math::IsFinite(value.alpha) &&
                    accumulation_internal::IsFinite(value.albedo.rgb) &&
                    base::math::IsFinite(value.normal) &&
                    accumulation_internal::IsDepth(value.depth),
                "a pixel's values are finite, but for the depth of a ray that "
                "meets nothing");
  UMBRA_EXPECTS(
      pixel - base::quantity::PixelIndex() < layout.pixels &&
          film.size() >= layout.floats.Value(),
      "a device renders the pixels of the film it plans and allocates");
  UMBRA_EXPECTS(layout.count.Value() <= contract::film::kMaxFilmPlanes,
                "PlanFilm refuses more vars than a layout has room for");
  // The count plane starts the film: the pixel's count lies at its index.
  float& count = film.subspan(pixel.Position(), 1).front();
  const contract::film::PassCounts own{
      .before = accumulation_internal::SamplesBefore(counts, count),
      .batch = counts.batch,
  };
  UMBRA_EXPECTS(own.before + own.batch <= contract::film::kMostSamplesCounted,
                "PlanFilm refuses more samples per pixel than a film counts");
  // The loop runs by index up to `count`. On a GPU, `layout` lies in
  // constant memory (src/device/gpu/backend/wavefront.cu). OptiX
  // miscompiles a loop that ends when a pointer reaches the end of the
  // planes, as a range-for over Planes() does. The PTX of nvcc runs over
  // every plane, but the program OptiX makes stops after the first one.
  // Every other var stays at zero. A loop that ends on a count works.
  for (std::uint32_t index = 0; index < layout.count.Value(); ++index) {
    // Device code has no at(). The index stays below `count`, which is at
    // most kMaxFilmPlanes, the size of storage.
    const contract::film::FilmPlane& plane =
        *std::next(layout.storage.begin(), index);
    // Every plane that a device renders holds means. PlanFilm refuses a
    // plane of ranked entries.
    accumulation_internal::UpdatePixel(
        ChannelsOf(value, plane.source), accumulation_internal::WeightsOf(own),
        accumulation_internal::PixelFloats(film, plane, pixel));
  }
  count = contract::film::CountOf(own.before + own.batch);
}

}  // namespace umbra::render::backend::pixel

UMBRA_ASSUME_NONNULL_END
