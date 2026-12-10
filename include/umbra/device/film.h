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
// include/umbra/device/image.h), and holds first its count plane, then one
// plane per render var, in the order of the product's vars
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A
// plane of c channels is w·h·c floats: the pixels row by row from the
// window's top left, each pixel's c channels together. The pixel at column
// x and row y of a window whose top left is (x₀, y₀) is the pixel of index
// (y − y₀)·w + (x − x₀), and its channels start at that index times c. The
// planes follow one another, so the whole film is one array of floats. The
// render buffers are laid out the same way, plane for plane, so the merge
// of the devices' films into them (include/umbra/device/host_film.h) reads
// and writes the same index in both, with no conversion.
//
// Counts. The count plane holds, for each pixel, n, the number of samples
// its means average, one float per pixel: every fold and merge of two films
// weighs each pixel by its own n, not by one count for the whole film, so
// that a pixel that took fewer samples than its neighbours, as adaptive
// sampling will have
// (docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md), weighs
// what it holds. A count is a whole number held in a float32, exact up to
// 2²⁴ (kMostSamplesCounted), which bounds the samples per pixel a film
// counts. A film that holds no pass has a count of 0 in every pixel,
// whatever its count plane holds, so that a film need not be cleared
// between products or after a hand-over.
//
// Fold kinds. Each plane says how it folds (FoldKind): as running means,
// as every var a device renders does today, or as ranked entries, the K
// pairs of an ID and its coverage of Cryptomatte
// (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md) and
// the K surfaces of a deep pixel
// (docs/adr/0051-deep-pixels-hold-ranked-surfaces.md), which fold per
// pixel across several floats. Every fold dispatches on it, and none splits
// a pixel of a plane.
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
// hit and takes, rather than radiance (the flux a ray carries per unit
// projected area and solid angle, in W/(m²·sr); see src/delegate/light.h), the
// base color of what the ray meets, unlit: the base color of the material of
// the triangle it meets (include/umbra/device/base_color.h), or the color of
// the light whose shape it meets, and black where it meets nothing. It also
// takes that base color as the albedo, the distance to the first hit and the
// hit's geometric normal.

#pragma once

#include <Imath/ImathFun.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/image.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/sampler.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The frame parameters of a render product; see
// include/umbra/device/frame_parameters.h, host code only.
struct FrameParameters;

// The most render vars a film holds a plane for: FilmLayout is plain data
// of a fixed size, which a GPU reads as the host writes it.
inline constexpr std::uint32_t kMaxFilmPlanes = 16;

// The most samples a pixel's count holds exactly: a float32 holds every
// whole number up to 2²⁴, and rounds 2²⁴ + 1 to 2²⁴.
inline constexpr std::uint64_t kMostSamplesCounted = std::uint64_t{1} << 24U;

// Where a plane lies in the film, and what it holds.
struct FilmPlane {
  // Its first float in the film, an index, not a byte offset.
  std::uint64_t offset = 0;
  // The floats per pixel its render buffer takes, c: 4 for an RGBA color,
  // 1 for a depth or a count, and as the product asks otherwise.
  std::uint32_t channels = 1;
  // The quantity it holds; meaningless for the count plane.
  VarSource source = VarSource::kColor;
  // How it folds.
  FoldKind fold = FoldKind::kMean;
};

// The count plane and the planes of a film's vars, in the order of its
// product's vars, and the floats they take: plain data, which a GPU reads
// as the host writes it.
struct FilmLayout {
  // Room for kMaxFilmPlanes planes: the first `count` are the vars'.
  std::array<FilmPlane, kMaxFilmPlanes> storage{};
  // The number of var planes, one per var: at most kMaxFilmPlanes.
  std::uint32_t count = 0;
  // The pixels of the data window, w·h: the floats of the count plane,
  // which starts the film, so that the vars' planes start at this index.
  std::uint64_t pixels = 0;
  // The floats the whole film takes, the count plane's w·h and every var
  // plane's w·h·c: the size of the device's allocation.
  std::uint64_t floats = 0;

  // The vars' planes, the first `count` of storage. Cheap. Host code only:
  // device code walks the planes by index, for the reason AccumulatePixel
  // gives.
  [[nodiscard]] std::span<const FilmPlane> Planes() const UMBRA_NONBLOCKING {
    return std::span(storage).first(count);
  }

  // The count plane: one float per pixel, at the film's start. FilmPlane's
  // defaults are its offset 0, its one channel and its mean; the CUDA
  // translation units that include this header take no designators.
  [[nodiscard]] static constexpr FilmPlane CountPlane() UMBRA_NONBLOCKING {
    return FilmPlane{};
  }
};

// The film's layout for the vars of `frame`, over its data window: its
// count plane, then one plane per var. None when it has more than
// kMaxFilmPlanes vars, a var that folds as ranked entries, which no fold
// takes yet, or more samples per pixel than a count holds
// (kMostSamplesCounted). An empty window takes no floats. Host code, once
// per product.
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

// The samples a pixel's count holds, n, from its float in a count plane:
// a whole number from 0 to kMostSamplesCounted, to which a count read from
// elsewhere, such as the network, is clamped, a NaN counting 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint64_t SamplesOf(float count)
    UMBRA_NONBLOCKING {
  constexpr auto kMost = static_cast<float>(kMostSamplesCounted);
  if (count > 0.0F) {
    return count < kMost ? static_cast<std::uint64_t>(count)
                         : kMostSamplesCounted;
  }
  return 0U;
}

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
  // The mean of the base colors of the samples' first hits, 0 for a sample
  // whose ray meets nothing, linear RGB in ACEScg, then an alpha of 1.
  std::array<float, 4> color{};
  // The same mean, as the albedo the denoiser reads: RGB alone.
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
// UpdateMean does: the first channels of its source, as many as the plane
// takes, and 0 in those it has beyond them, so that RGB drops the alpha of
// a color and a 2-channel depth holds 0 in its second. `counts` gives the
// passes the whole film holds before the batch and the batch's, m: the
// pixel's own n is its count's, or 0 when the film holds no pass, and its
// count becomes n + m.
UMBRA_HOST_DEVICE inline void AccumulatePixel(
    const PixelValue& value, const PassCounts& counts, std::uint64_t pixel,
    const FilmLayout& layout, std::span<float> film) UMBRA_NONBLOCKING {
  // The count plane starts the film: the pixel's count is its index.
  float& count = film.subspan(pixel, 1).front();
  const PassCounts own{
      .before = counts.before == 0 ? 0U : SamplesOf(count),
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
    const FilmPlane& plane = *std::next(layout.storage.begin(), index);
    const std::span<float> out =
        film.subspan(plane.offset + (pixel * plane.channels), plane.channels);
    const std::span<const float> given = ChannelsOf(value, plane.source);
    // Every plane a device renders holds means: PlanFilm refuses one of
    // ranked entries.
    auto next = out.begin();
    for (const float channel :
         given.first(given.size() < out.size() ? given.size() : out.size())) {
      *next = UpdateMean(*next, channel, own);
      ++next;
    }
    for (; next != out.end(); ++next) {
      *next = UpdateMean(*next, 0.0F, own);
    }
  }
  count = static_cast<float>(own.before + own.batch);
}

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // Along the ray, in meters; kNoHit when it meets nothing.
  float distance = kNoHit;
  // The geometric normal, facing the ray: its dot product with the ray's
  // direction is not positive. When it meets nothing, which the distance
  // tells, a placeholder nothing reads: +Z, of unit length as every normal
  // is.
  math::Normalf<math::World> normal =
      math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
  // The base color of what it meets, linear RGB in ACEScg: its material's,
  // or a light's own color; 0 when it meets nothing.
  Imath::V3f base_color{0.0F};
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

// The placeholder integrator's value of the pixel at `column` and `row` over
// the passes of `sampling`, whose camera rays `trace`, callable as
// FirstHit(const CameraRay&), finds the first hits of: the mean of the
// batch's samples, summed in registers. Pass s draws from the sampler of
// (column, row, frame 0, index s), so a pixel gets the same samples on
// every device, whichever renders the pass. An empty batch gives zeros,
// which UpdateMean then ignores.
template <typename Trace>
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelValue PlaceholderPixel(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    const Trace& trace) UMBRA_NONBLOCKING {
  Imath::V3f color(0.0F);
  // A sum of normals, not one.
  math::Vectorf<math::World> normal;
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
    if (hit.distance != kNoHit) {
      color += hit.base_color;
      depth += hit.distance;
      normal = normal + hit.normal.AsVector();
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
      .albedo = {scale * color.x, scale * color.y, scale * color.z},
      .depth = scale * depth,
      .normal = {scale * normal.x(), scale * normal.y(), scale * normal.z()},
  };
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
