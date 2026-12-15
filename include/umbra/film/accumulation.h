// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device takes the samples of a pixel into its film: the value a
// batch of a pixel's samples gives each render var, and its accumulation
// into the film's planes, single-source, on the hot path, without
// allocating (docs/adr/0003-no-allocations-on-the-hot-path.md). Where the
// planes lie in the film, and the running mean each pixel holds, are the
// film's layout (include/umbra/device/film_layout.h), which the host's merge
// and the coordinator's fold read too; this file is what only a device
// renders with.
//
// Accumulation. The integrator renders a pixel over a batch of m sample
// passes, sums its m samples in registers and hands their mean over as a
// PixelValue, one value per quantity a render var can hold
// (include/umbra/device/image.h). AccumulatePixel takes it into every plane
// of the film at once, each plane taking the channels its var holds, by the
// running mean's update (UpdateMean), weighted by the pixel's own count, so
// that a pixel's planes and its count always agree
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).

#pragma once

#include <array>
#include <cstdint>
#include <iterator>
#include <span>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::film {

// The values of a pixel the placeholder integrator renders over a batch,
// each the mean of the batch's samples.
struct PixelValue {
  // The mean of the base colors of the samples' first hits, 0 for a sample
  // whose ray meets nothing, linear RGB in ACEScg, then an alpha of 1.
  std::array<float, 4> color{};
  // The same mean, as the albedo the denoiser reads: RGB alone.
  std::array<float, 3> albedo{};
  // The mean distance to the first hit, along the ray; infinite when any
  // sample's ray meets nothing.
  core::Meters<float> depth{0.0F};
  // The sum of the hits' geometric normals, in world space, each facing its
  // ray, over the number of samples: not renormalized, so shorter than 1
  // where the normals differ or some rays miss, and 0 where all miss.
  std::array<float, 3> normal{};
};

// What a pixel's value gives one var, as the film holds it: plain numbers,
// a channel each, in the unit its var is documented in
// (include/umbra/device/image.h).
struct PixelChannels {
  // The channels, `count` of them, then zeros.
  std::array<float, 4> values{};
  // How many the var has.
  std::uint32_t count = 0;
};

// The channels `value` gives a var of `source`: where its quantities become
// the numbers of the film, a depth its meters.
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelChannels ChannelsOf(
    const PixelValue& value, device::VarSource source) UMBRA_NONBLOCKING {
  const auto three = [](const std::array<float, 3>& values) {
    return PixelChannels{
        .values =
            {
                std::get<0>(values),
                std::get<1>(values),
                std::get<2>(values),
            },
        .count = 3,
    };
  };
  switch (source) {
    case device::VarSource::kColor:
      return {.values = value.color, .count = 4};
    case device::VarSource::kDepth:
      return {.values = {value.depth.Value()}, .count = 1};
    case device::VarSource::kNormal:
      return three(value.normal);
    case device::VarSource::kAlbedo:
      return three(value.albedo);
  }
  return {};
}

// Takes `value`, the mean of a batch of the pixel of index `pixel` in the
// data window (see PixelIndex), into each plane of `layout` in `film`, as
// UpdateMean does: the first channels of its source, as many as the plane
// takes, and 0 in those it has beyond them, so that RGB drops the alpha of
// a color and a 2-channel depth holds 0 in its second. `counts` gives the
// passes the whole film holds before the batch and the batch's, m: the
// pixel's own n is its count's, or 0 when the film holds no pass, and its
// count becomes n + m.
UMBRA_HOST_DEVICE inline void AccumulatePixel(
    const PixelValue& value, const device::PassCounts& counts,
    std::uint64_t pixel, const device::FilmLayout& layout,
    std::span<float> film) UMBRA_NONBLOCKING {
  // The count plane starts the film: the pixel's count is its index.
  float& count = film.subspan(pixel, 1).front();
  const device::PassCounts own{
      .before = counts.before == 0 ? 0U : device::SamplesOf(count),
      .batch = counts.batch,
  };
  // By index up to `count`: on a GPU, `layout` lies in the launch
  // parameters, in constant memory (src/device/gpu/backend/placeholder.cu),
  // and OptiX miscompiles a loop over them that ends when a pointer into
  // `layout` reaches the end of its planes, as a range-for over Planes()
  // does. The PTX nvcc emits for such a loop runs over every plane, but the
  // program OptiX makes from it stops after the first, and leaves every
  // other var at zero. A loop that ends on a count compiles correctly.
  for (std::uint32_t index = 0; index < layout.count; ++index) {
    // Device code has no at(); the index stays below `count`, which is at
    // most kMaxFilmPlanes, the size of storage.
    const device::FilmPlane& plane = *std::next(layout.storage.begin(), index);
    const std::span<float> out =
        film.subspan(plane.offset + (pixel * plane.channels), plane.channels);
    const PixelChannels channels = ChannelsOf(value, plane.source);
    const std::span<const float> given =
        std::span(channels.values).first(channels.count);
    // Every plane a device renders holds means: PlanFilm refuses one of
    // ranked entries.
    auto next = out.begin();
    for (const float channel :
         given.first(given.size() < out.size() ? given.size() : out.size())) {
      *next = device::UpdateMean(*next, channel, own);
      ++next;
    }
    for (; next != out.end(); ++next) {
      *next = device::UpdateMean(*next, 0.0F, own);
    }
  }
  count = static_cast<float>(own.before + own.batch);
}

}  // namespace umbra::film

UMBRA_ASSUME_NONNULL_END
