// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film a device renders a product into, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md): one plane per
// render var, float32, each laid out as the var's render buffer, holding the
// running mean of the samples the device has rendered of each pixel
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the film's layout and the running mean, which the devices, the
// host's merge and the coordinator's fold all read; both are single-source,
// and never allocate (docs/adr/0003-no-allocations-on-the-hot-path.md). How
// a device takes a pixel's samples into its film is the film module's
// (include/umbra/film/accumulation.h).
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
// Counts. The count plane holds, for each pixel, n, the number of samples its
// means average, one float per pixel: every fold and merge of two films weighs
// each pixel by its own n, not by one count for the whole film, so that a pixel
// that took fewer samples than its neighbors, as adaptive sampling will have
// (docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md), weighs what
// it holds. A count is a whole number held in a float32, exact up to 2²⁴
// (kMostSamplesCounted), which bounds the samples per pixel a film counts. A
// film that holds no pass has a count of 0 in every pixel, whatever its count
// plane holds, so that a film need not be cleared between products or after a
// hand-over.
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
// filtered by the pixel filter (see include/umbra/sampling/sampler.h and
// include/umbra/film/pixel_filter.h): since the filter is importance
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

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/image.h"
#include "umbra/math/scalar.h"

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
inline constexpr std::uint32_t kMostSamplesCounted = std::uint32_t{1} << 24U;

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
// include/umbra/integrator/camera_samples.h), so a batch is the same work on
// any device.
//
// Every pass number, every count of a product's passes and every product's
// samples per pixel, which are its passes, is a std::uint32_t: a film
// counts at most kMostSamplesCounted samples per pixel, and a block of
// passes crosses the network as two 32-bit numbers
// (include/umbra/remote/protocol.h). A message that holds a count in 64
// bits has it checked as it is read (src/remote/wire.h). What adds passes
// up over several products or frames is a total, and takes 64 bits.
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
// m, those of the batch it takes in: each at most kMostSamplesCounted, so
// that n + m fits 32 bits.
struct PassCounts {
  // The samples averaged so far, n.
  std::uint32_t before = 0;
  // The samples of the batch, m.
  std::uint32_t batch = 0;
};

// The samples a pixel's count holds, n, from its float in a count plane:
// a whole number from 0 to kMostSamplesCounted, to which a count read from
// elsewhere, such as the network, is clamped, a NaN counting 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint32_t SamplesOf(float count)
    UMBRA_NONBLOCKING {
  constexpr auto kMost = static_cast<float>(kMostSamplesCounted);
  if (count > 0.0F) {
    return count < kMost ? static_cast<std::uint32_t>(count)
                         : kMostSamplesCounted;
  }
  return 0U;
}

// The mean of n + m samples, from `mean`, μ, the mean of the first n, and
// `batch`, x, the mean of the other m, as `counts` gives n and m:
// μ + (x − μ)·m / (n + m). With n = 0 it is x, whatever μ held before, so a
// film need not be cleared between products; with m = 0 it is μ. An
// infinite mean stays infinite, as the mean of samples one of which is
// infinite is: a depth is infinite once any sample's ray meets nothing.
UMBRA_HOST_DEVICE [[nodiscard]] inline float UpdateMean(
    float mean, float batch, const PassCounts& counts) UMBRA_NONBLOCKING {
  if (counts.batch == 0) {
    return mean;
  }
  if (counts.before == 0 || !math::IsFinite(batch)) {
    return batch;
  }
  if (!math::IsFinite(mean)) {
    return mean;
  }
  const float weight = static_cast<float>(counts.batch) /
                       static_cast<float>(counts.before + counts.batch);
  return mean + ((batch - mean) * weight);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
