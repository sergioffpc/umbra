// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film a device renders a product into, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md): one plane per
// render var, float32, each laid out as the var's render buffer, which the
// device copies each tile into once it is rendered
// (docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md). The
// film's layout, its pixels and the placeholder integrator's pixel are
// single-source, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The film covers the product's data window, w × h pixels (see
// include/umbra/device/image.h), and holds one plane per render var, in
// the order of the product's vars. A plane of c channels is w·h·c floats:
// the pixels row by row from the window's top left, each pixel's c
// channels together. The pixel at column x and row y of a window whose top
// left is (x₀, y₀) is the pixel of index (y − y₀)·w + (x − x₀), and its
// channels start at that index times c. The planes follow one another, so
// the whole film is one array of floats. The render buffers are laid out the
// same way, plane for plane, so a tile's row in a plane is one run of
// contiguous floats in both, and finishing a tile copies one run per row
// and per plane with no conversion.
//
// Accumulation. A pixel's value is the Monte Carlo estimate of the image
// filtered by the pixel filter (see include/umbra/device/sampler.h and
// include/umbra/device/pixel_filter.h): since the filter is importance
// sampled, every sample weighs 1, and the estimate is the plain mean of
// the pixel's N samples, (1/N) Σᵢ Lᵢ. The integrator sums its samples as it
// takes them, all N in one go, and writes the mean into the film once:
// the film holds finished pixels, never running sums.
//
// The integrator is a placeholder: it traces each camera ray to its first
// hit and writes, rather than radiance (the flux a ray carries per unit
// projected area and solid angle, in W/(m²·sr); see src/delegate/light.h), the
// color 0.5·ω + 0.5 of the ray's unit direction ω, each channel in [0, 1], the
// distance to the first hit and the hit's geometric normal.

#ifndef UMBRA_DEVICE_FILM_H_
#define UMBRA_DEVICE_FILM_H_

#include <Imath/ImathVec.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/image.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/sampler.h"
#include "umbra/device/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// device.h: host code only.
struct FrameParameters;

// The most render vars a film holds a plane for: FilmLayout is plain data
// of a fixed size, which a GPU reads as the host writes it.
inline constexpr std::uint32_t kMaxFilmPlanes = 16;

// Where a render var's plane lies in the film, and what it holds.
struct FilmPlane {
  // Its first float in the film, an index, not a byte offset.
  std::uint64_t offset = 0;
  // The floats per pixel its render buffer takes, c: 4 for an RGBA color,
  // 1 for a depth, and as the product asks otherwise.
  std::uint32_t channels = 1;
  // The quantity it holds.
  VarSource source = VarSource::kColor;
};

// The planes of a film, in the order of its product's vars, and the floats
// they take: plain data, which a GPU reads as the host writes it.
struct FilmLayout {
  // Room for kMaxFilmPlanes planes: the first `count` are the film's.
  std::array<FilmPlane, kMaxFilmPlanes> storage{};
  // The number of planes, one per var: at most kMaxFilmPlanes.
  std::uint32_t count = 0;
  // The floats the whole film takes, every plane's w·h·c: the size of the
  // device's allocation.
  std::uint64_t floats = 0;

  // The film's planes, the first `count` of storage. Cheap.
  UMBRA_HOST_DEVICE [[nodiscard]] std::span<const FilmPlane> Planes() const
      UMBRA_NONBLOCKING {
    return std::span(storage).first(count);
  }
};

// The film's layout for the vars of `frame`, over its data window; none
// when it has more than kMaxFilmPlanes vars. An empty window takes no
// floats. Host code, once per product.
[[nodiscard]] std::optional<FilmLayout> PlanFilm(const FrameParameters& frame);

// The index of the pixel at `column` and `row` in a plane over `window`:
// the pixels row by row from its top left, (row − y₀)·w + (column − x₀).
// The pixel must lie in the window.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint64_t PixelIndex(
    const PixelWindow& window, std::int32_t column,
    std::int32_t row) UMBRA_NONBLOCKING {
  return (static_cast<std::uint64_t>(row - window.y_min) *
          static_cast<std::uint64_t>(window.width())) +
         static_cast<std::uint64_t>(column - window.x_min);
}

// The first float of `tile`'s pixels on `row`, in a plane of `channels`
// over `window`, and in its var's render buffer, which is laid out alike.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint64_t TileRowOffset(
    const PixelWindow& window, const PixelWindow& tile, std::int32_t row,
    std::uint32_t channels) UMBRA_NONBLOCKING {
  return PixelIndex(window, tile.x_min, row) * channels;
}

// The values of a pixel the placeholder integrator renders, each the mean
// of its samples.
struct PixelValue {
  // The mean of 0.5·ω + 0.5 over the samples' unit world directions ω, RGB
  // each in [0, 1], then an alpha of 1.
  std::array<float, 4> color{};
  // The mean distance to the first hit, in meters along the ray; kNoHit,
  // infinite, when any sample's ray meets nothing.
  float depth = 0.0F;
  // The sum of the hits' geometric normals, in world space, each facing its
  // ray, over the number of samples: not renormalized, so shorter than 1
  // where the normals differ or some rays miss, and 0 where all miss.
  std::array<float, 3> normal{};
};

// The channels a pixel's value gives a var of `source`, viewing `value`:
// none for those the placeholder integrator leaves at 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::span<const float> ChannelsOf(
    const PixelValue& value, VarSource source) UMBRA_NONBLOCKING {
  switch (source) {
    case VarSource::kColor:
      return value.color;
    case VarSource::kDepth:
      return {&value.depth, 1};
    case VarSource::kNormal:
      return value.normal;
    case VarSource::kAlbedo:
      break;
  }
  return {};
}

// Writes `value`, the pixel of index `pixel` in the data window (see
// PixelIndex), into each plane of `layout` in `film`: the first channels
// of its source, as many as the plane takes, and 0 in those it has beyond
// them, so that RGB drops the alpha of a color and a 2-channel depth
// gets 0 in its second.
UMBRA_HOST_DEVICE inline void WritePixel(
    const PixelValue& value, std::uint64_t pixel, const FilmLayout& layout,
    std::span<float> film) UMBRA_NONBLOCKING {
  for (const FilmPlane& plane : layout.Planes()) {
    const std::span<float> out =
        film.subspan(plane.offset + (pixel * plane.channels), plane.channels);
    const std::span<const float> given = ChannelsOf(value, plane.source);
    auto next = out.begin();
    for (const float channel :
         given.first(given.size() < out.size() ? given.size() : out.size())) {
      *next = channel;
      ++next;
    }
    for (; next != out.end(); ++next) {
      *next = 0.0F;
    }
  }
}

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // Along the ray, in meters; kNoHit when it meets nothing.
  float distance = kNoHit;
  // The geometric normal, in world space, of unit length, facing the ray:
  // its dot product with the ray's direction is not positive.
  Imath::V3f normal{0.0F};
};

// What the pixels of a product are sampled with. It points into the
// device's own memory, and lives for the product's render.
struct PixelSampling {
  // The product's camera model.
  const CameraModel* camera;
  // The device's sampler cache, initialized (see
  // include/umbra/device/sampler.h).
  const void* sampler_cache;
  // The samples each pixel takes, N; 0 is taken as 1.
  std::uint32_t samples_per_pixel;
};

// The placeholder integrator's value of the pixel at `column` and `row`,
// whose camera rays `trace`, callable as FirstHit(const CameraRay&), finds
// the first hits of; at least one sample, whatever `sampling` asks. Sample
// i draws from the sampler of (column, row, frame 0, index i), so a pixel
// gets the same samples on every device.
template <typename Trace>
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelValue PlaceholderPixel(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    const Trace& trace) UMBRA_NONBLOCKING {
  const std::uint32_t samples =
      sampling.samples_per_pixel > 0 ? sampling.samples_per_pixel : 1U;
  Imath::V3f color(0.0F);
  Imath::V3f normal(0.0F);
  float depth = 0.0F;
  for (std::uint32_t index = 0; index < samples; ++index) {
    // The sampler of sample `index` of this pixel: the PMJ02 sequence's
    // index-th point, randomized for this pixel.
    const Sampler sampler(column, row, 0, static_cast<int>(index),
                          sampling.sampler_cache);
    const CameraRay ray =
        GenerateRay(*sampling.camera, column, row, DrawCameraSamples(sampler));
    color += (0.5F * ray.direction) + Imath::V3f(0.5F);
    const FirstHit hit = trace(ray);
    if (hit.distance != kNoHit) {
      depth += hit.distance;
      normal += hit.normal;
    } else {
      // Infinite from now on: a later finite distance added to it leaves
      // it infinite, and so does the mean.
      depth = kNoHit;
    }
  }
  // Every sample weighs 1 (filter importance sampling): the mean.
  const float scale = 1.0F / static_cast<float>(samples);
  return {
      .color = {scale * color.x, scale * color.y, scale * color.z, 1.0F},
      .depth = scale * depth,
      .normal = {scale * normal.x, scale * normal.y, scale * normal.z},
  };
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_FILM_H_
