// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film a device renders a product into, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md): one plane per
// render var, float32, each laid out as the var's render buffer, holding the
// running mean of the samples the device has rendered of each pixel
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). The
// film's layout, the running mean and the placeholder integrator's pixel are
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
// same way, plane for plane, so the merge of the devices' films into them
// (include/umbra/device/device.h) reads and writes the same index in both,
// with no conversion.
//
// Accumulation. A pixel's value is the Monte Carlo estimate of the image
// filtered by the pixel filter (see include/umbra/device/sampler.h and
// include/umbra/device/pixel_filter.h): since the filter is importance
// sampled, every sample weighs 1, and the estimate is the plain mean of
// the pixel's N samples, (1/N) Σᵢ Lᵢ. A device renders a pixel's samples in
// batches of sample passes: the integrator sums the m samples of a batch in
// registers and takes in their mean x once, updating the mean μ of the n
// samples the film already holds to
//
//   μ' = μ + (x − μ)·m / (n + m),
//
// the mean of all n + m. A running mean keeps the film as small as a mean
// and as precise at a million samples as at ten, where a float32 sum would
// lose the low bits of every sample added to a large total. The same update
// merges the films of several devices, each film a batch of the passes its
// device rendered.
//
// The integrator is a placeholder: it traces each camera ray to its first
// hit and takes the radiance (the flux a ray carries per unit projected area
// and solid angle, in W/(m²·sr); see src/delegate/light.h) that reaches the
// camera along it after at most one bounce. A triangle reflects the direct
// light of every light, diffusely, by the base color of its material
// (include/umbra/device/direct_light.h, include/umbra/device/base_color.h);
// a light's shape shows what it emits towards the camera; and a ray that
// meets nothing sees the domes and distant lights it points at. It also
// takes the base color of what the ray meets as the albedo (a light's own
// color for its shape, black where it meets nothing), the distance to the
// first hit and the hit's geometric normal.

#ifndef UMBRA_DEVICE_FILM_H_
#define UMBRA_DEVICE_FILM_H_

#include <Imath/ImathFun.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/direct_light.h"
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

  // The film's planes, the first `count` of storage. Cheap. Host code only:
  // device code walks the planes by index, for the reason AccumulatePixel
  // gives.
  [[nodiscard]] std::span<const FilmPlane> Planes() const UMBRA_NONBLOCKING {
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

// A batch of sample passes: the half-open range [first, end) of pass
// numbers. Pass s draws sample s of every pixel's sequence (see
// PlaceholderPixel), so a batch is the same work on any device.
struct PassBatch {
  // The number of its first pass.
  std::uint32_t first;
  // The number after its last pass.
  std::uint32_t end;

  // Whether it holds no pass.
  UMBRA_HOST_DEVICE [[nodiscard]] bool IsEmpty() const UMBRA_NONBLOCKING {
    return end <= first;
  }
  // The passes it holds, m.
  UMBRA_HOST_DEVICE [[nodiscard]] std::uint32_t size() const UMBRA_NONBLOCKING {
    return IsEmpty() ? 0U : end - first;
  }
};

// The counts of a running mean's update: n, the samples the mean holds, and
// m, those of the batch it takes in.
struct PassCounts {
  // The samples averaged so far, n.
  std::uint64_t before = 0;
  // The samples of the batch, m.
  std::uint64_t batch = 0;
};

// The mean of n + m samples, from `mean`, μ, the mean of the first n, and
// `batch`, x, the mean of the other m, as `counts` gives n and m:
// μ + (x − μ)·m / (n + m). With n = 0 it is x, whatever μ held before, so a
// film need not be cleared between products; with m = 0 it is μ. An
// infinite mean stays infinite, as the mean of samples one of which is
// infinite is: a depth is kNoHit once any sample's ray meets nothing.
UMBRA_HOST_DEVICE [[nodiscard]] inline float UpdateMean(
    float mean, float batch, const PassCounts& counts) UMBRA_NONBLOCKING {
  if (counts.batch == 0) {
    return mean;
  }
  if (counts.before == 0 || !Imath::finitef(batch)) {
    return batch;
  }
  if (!Imath::finitef(mean)) {
    return mean;
  }
  const float weight = static_cast<float>(counts.batch) /
                       static_cast<float>(counts.before + counts.batch);
  return mean + ((batch - mean) * weight);
}

// The values of a pixel the placeholder integrator renders over a batch,
// each the mean of the batch's samples.
struct PixelValue {
  // The mean radiance of the samples, linear RGB in ACEScg, then an alpha of
  // 1.
  std::array<float, 4> color{};
  // The mean of the base colors of the samples' first hits, 0 for a sample
  // whose ray meets nothing: the albedo the denoiser reads, RGB.
  std::array<float, 3> albedo{};
  // The mean distance to the first hit, in meters along the ray; kNoHit,
  // infinite, when any sample's ray meets nothing.
  float depth = 0.0F;
  // The sum of the hits' geometric normals, in world space, each facing its
  // ray, over the number of samples: not renormalized, so shorter than 1
  // where the normals differ or some rays miss, and 0 where all miss.
  std::array<float, 3> normal{};
};

// The channels a pixel's value gives a var of `source`, viewing `value`.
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
      return value.albedo;
  }
  return {};
}

// Takes `value`, the mean of a batch of the pixel of index `pixel` in the
// data window (see PixelIndex), into each plane of `layout` in `film`, as
// UpdateMean does with `counts`: the first channels of its source, as many
// as the plane takes, and 0 in those it has beyond them, so that RGB drops
// the alpha of a color and a 2-channel depth holds 0 in its second.
UMBRA_HOST_DEVICE inline void AccumulatePixel(
    const PixelValue& value, const PassCounts& counts, std::uint64_t pixel,
    const FilmLayout& layout, std::span<float> film) UMBRA_NONBLOCKING {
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
    const FilmPlane& plane = *std::next(layout.storage.begin(), index);
    const std::span<float> out =
        film.subspan(plane.offset + (pixel * plane.channels), plane.channels);
    const std::span<const float> given = ChannelsOf(value, plane.source);
    auto next = out.begin();
    for (const float channel :
         given.first(given.size() < out.size() ? given.size() : out.size())) {
      *next = UpdateMean(*next, channel, counts);
      ++next;
    }
    for (; next != out.end(); ++next) {
      *next = UpdateMean(*next, 0.0F, counts);
    }
  }
}

// What a camera ray meets first.
enum class HitSurface : std::uint8_t {
  // A prototype's triangle, which the lights light.
  kTriangle,
  // A light's shape, which emits but is not lit.
  kLight,
};

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // Along the ray, in meters; kNoHit when it meets nothing.
  float distance = kNoHit;
  // The geometric normal, in world space, of unit length, facing the ray:
  // its dot product with the ray's direction is not positive.
  Imath::V3f normal{0.0F};
  // The base color of what it meets, linear RGB in ACEScg: its material's,
  // or a light's own color; 0 when it meets nothing.
  Imath::V3f base_color{0.0F};
  // What it meets; read only when it meets something.
  HitSurface surface = HitSurface::kTriangle;
  // What that light emits back along the ray, linear RGB in ACEScg
  // (EmittedRadiance); 0 for anything else.
  Imath::V3f emitted{0.0F};
};

// What the pixels of a batch are sampled with. It points into the device's
// own memory, and lives for the batch's render.
struct PixelSampling {
  // The product's camera model.
  const CameraModel* camera;
  // The device's sampler cache, initialized (see
  // include/umbra/device/sampler.h).
  const void* sampler_cache;
  // The passes of the batch: each pixel draws one sample per pass.
  PassBatch passes;
};

// The radiance that reaches the camera along `ray`, whose first hit is
// `hit`, drawn with `sampler`, that of its sample: what a light it meets
// emits back along it, the direct light of `lights` a triangle it meets
// reflects, through shadow rays `occluded` tests, or the background where
// it meets nothing.
template <typename Occluded>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f SampleRadiance(
    const SceneLights& lights, const CameraRay& ray, const FirstHit& hit,
    const Sampler& sampler, const Occluded& occluded) UMBRA_NONBLOCKING {
  if (hit.distance == kNoHit) {
    return BackgroundRadiance(lights, ray.direction, ray.time);
  }
  if (hit.surface == HitSurface::kLight) {
    return hit.emitted;
  }
  // The camera ray's direction is of unit length: the distance is in meters
  // along it.
  const ShadingPoint point{
      .position = ray.origin + (hit.distance * ray.direction),
      .normal = hit.normal,
      .albedo = hit.base_color,
      .time = ray.time,
  };
  return DirectLight(lights, point, sampler, occluded);
}

// The placeholder integrator's value of the pixel at `pixel`, its column
// and row, over the passes of `sampling`, lit by `lights`, whose camera rays
// `trace`, callable as FirstHit(const CameraRay&), finds the first hits of, and
// whose shadow rays `occluded`, callable as bool(const ShadowRay&), tests: the
// mean of the batch's samples, summed in registers. Pass s draws from the
// sampler of (column, row, frame 0, index s), so a pixel gets the same samples
// on every device, whichever renders the pass. An empty batch gives zeros,
// which UpdateMean then ignores.
template <typename Trace, typename Occluded>
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelValue PlaceholderPixel(
    const PixelSampling& sampling, const SceneLights& lights,
    const Imath::V2i& pixel, const Trace& trace,
    const Occluded& occluded) UMBRA_NONBLOCKING {
  const std::int32_t column = pixel.x;
  const std::int32_t row = pixel.y;
  Imath::V3f color(0.0F);
  Imath::V3f albedo(0.0F);
  Imath::V3f normal(0.0F);
  float depth = 0.0F;
  for (std::uint32_t index = sampling.passes.first; index < sampling.passes.end;
       ++index) {
    // The sampler of sample `index` of this pixel: the PMJ02 sequence's
    // index-th point, randomized for this pixel.
    const Sampler sampler(column, row, 0, static_cast<int>(index),
                          sampling.sampler_cache);
    const CameraRay ray =
        GenerateRay(*sampling.camera, column, row, DrawCameraSamples(sampler));
    const FirstHit hit = trace(ray);
    color += SampleRadiance(lights, ray, hit, sampler, occluded);
    if (hit.distance != kNoHit) {
      albedo += hit.base_color;
      depth += hit.distance;
      normal += hit.normal;
    } else {
      // Infinite from now on: a later finite distance added to it leaves
      // it infinite, and so does the mean.
      depth = kNoHit;
    }
  }
  // Every sample weighs 1 (filter importance sampling): the mean.
  const std::uint32_t samples = sampling.passes.size();
  const float scale = samples > 0 ? 1.0F / static_cast<float>(samples) : 0.0F;
  return {
      .color = {scale * color.x, scale * color.y, scale * color.z, 1.0F},
      .albedo = {scale * albedo.x, scale * albedo.y, scale * albedo.z},
      .depth = scale * depth,
      .normal = {scale * normal.x, scale * normal.y, scale * normal.z},
  };
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_FILM_H_
