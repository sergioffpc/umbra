// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The device film: the film a device renders a product into, in the
// device's own memory (docs/adr/0013-devices-render-from-their-own-memory.md).
// The film holds one float32 plane per render var, each laid out as the
// var's render buffer. Each plane holds the running mean of the samples the
// device has rendered of each pixel
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the film's layout and the running mean. The devices, the host's
// merge and the coordinator node's fold all read them. Both are single-source,
// and neither allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
// The pixel module owns how a device takes a pixel's samples into its film
// (include/umbra/render/backend/pixel/accumulation.h).
//
// Layout. The film covers the product's data window, w × h pixels (see
// include/umbra/contract/product/image.h). It holds first its count plane, then
// one plane per render var, in the order of the product's vars
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A plane
// of c channels is w·h·c floats. It holds the pixels row by row from the
// window's top left, with each pixel's c channels together. Take a window
// whose top left is (x₀, y₀). The pixel at column x and row y has the index
//
//   i = (y − y₀)·w + (x − x₀)
//
// and its channels start at i·c. For example, in a window 100 pixels wide
// with its top left at (0, 0), the pixel (3, 2) has index 203. The planes
// follow one another, so the whole film is one array of floats. The render
// buffers are laid out the same way, plane for plane. So the merge of the
// device films into them (include/umbra/contract/film/host_film.h) reads and
// writes the same index in both, with no conversion.
//
// Counts. The count plane holds n for each pixel, one float per pixel: the
// number of samples the pixel's means average. Every fold and merge of two
// films weighs each pixel by its own n, not by one count for the whole film.
// So a pixel that took fewer samples than its neighbors weighs what it
// holds. Adaptive sampling leaves pixels with such counts
// (docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md). A count
// is a whole number held in a float32. It is exact up to 2²⁴
// (kMostSamplesCounted), which bounds the samples per pixel a film counts. A
// film that holds no pass has a count of 0 in every pixel, whatever its
// count plane holds. So a film needs no clear between products or after a
// hand-over.
//
// Fold kinds. Each plane says how it folds (FoldKind). Every fold dispatches
// on the kind, and no fold splits a pixel of a plane.
// - Running means. Every var a device renders folds this way.
// - Ranked entries. These fold per pixel, across several floats. They hold
//   the K pairs of an ID and its coverage of Cryptomatte
//   (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md). They
//   also hold the K surfaces of a deep pixel
//   (docs/adr/0051-deep-pixels-hold-ranked-surfaces.md).
//
// Accumulation. A pixel's value is the Monte Carlo estimate of the image
// filtered by the pixel filter (see
// include/umbra/render/backend/sampler/sampler.h and
// include/umbra/render/backend/pixel/pixel_filter.h). The filter is importance
// sampled, so every sample weighs 1. The estimate is then the plain mean of the
// pixel's N samples, (1/N) Σᵢ Lᵢ, with Lᵢ the value of sample i. A device
// renders a pixel's samples in batches of sample passes. The integrator sums
// the m samples of a batch in registers, and takes in their mean x once. The
// film already holds the mean μ of n samples. The update gives the mean of all
// n + m:
//
//   μ' = μ + (x − μ)·m / (n + m)
//
// For example, μ = 1 over n = 3 samples and x = 3 over m = 1 sample give
// μ' = 1 + 2·1/4 = 1.5. A running mean keeps the film as small as a mean. It
// stays as precise at a million samples as at ten. A float32 sum would lose
// the low bits of every sample added to a large total. The same update
// merges the films of several devices. Each film is then a batch of the
// passes its device rendered.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// The most render vars a film holds a plane for. The bound keeps
// FilmLayout plain data of a fixed size, which a GPU reads as the host
// writes it.
inline constexpr std::uint32_t kMaxFilmPlanes = 16;

// The most samples a pixel's count holds exactly. A float32 holds every
// whole number up to 2²⁴, and rounds 2²⁴ + 1 to 2²⁴.
inline constexpr base::quantity::SampleCount kMostSamplesCounted(
    std::uint32_t{1} << 24U);

// Is the tag of a film's floats: its count plane's, then its var planes'.
struct FilmFloat {
  using Rep = std::uint64_t;
};

// Is the tag of a film's var planes, one per render var.
struct Plane {
  using Rep = std::uint32_t;
};

// A float's position in a film, from its first: an index, not a byte
// offset.
using FilmFloatIndex = base::quantity::Index<FilmFloat>;
// How many floats a film, or a part of it, takes.
using FilmFloatCount = base::quantity::Count<FilmFloat>;
// How many var planes a film holds.
using PlaneCount = base::quantity::Count<Plane>;

// The floats that `pixels` take in a plane of `channels` floats per pixel:
// w·h·c. The count plane has one channel.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr FilmFloatCount FloatsOf(
    base::quantity::PixelCount pixels,
    base::quantity::ChannelCount channels) UMBRA_NONBLOCKING {
  return FilmFloatCount(pixels.Value() * channels.Value());
}

// Where a plane lies in the film, and what it holds.
struct FilmPlane {
  // The plane's first float in the film.
  FilmFloatIndex offset;
  // c, the floats per pixel the plane's render buffer takes: 4 for an RGBA
  // color, 1 for a depth or a count, and what the product asks otherwise.
  base::quantity::ChannelCount channels{1};
  // The quantity the plane holds. It is meaningless for the count plane.
  product::VarSource source = product::VarSource::kColor;
  // How the plane folds with the same plane of another film.
  product::FoldKind fold = product::FoldKind::kMean;
};

// A film's layout: the count plane, the planes of the vars in the order of
// the product's vars, and the floats they take. It is plain data, which a
// GPU reads as the host writes it.
struct FilmLayout {
  // Room for kMaxFilmPlanes planes. The first `count` are the vars' planes.
  std::array<FilmPlane, kMaxFilmPlanes> storage{};
  // The number of var planes, one per var, at most kMaxFilmPlanes.
  PlaneCount count;
  // The pixels of the data window, w·h. This is also the floats of the
  // count plane, which starts the film. So the vars' planes start at this
  // index.
  base::quantity::PixelCount pixels;
  // The floats the whole film takes: the count plane's w·h and every var
  // plane's w·h·c. This is the size of the device's allocation.
  FilmFloatCount floats;

  // The vars' planes, the first `count` of storage. Cheap. Host code only.
  // Device code walks the planes by index, for the reason AccumulatePixel
  // gives.
  [[nodiscard]] std::span<const FilmPlane> Planes() const UMBRA_NONBLOCKING {
    return std::span(storage).first(count.Value());
  }

  // The count plane: one float per pixel, at the film's start. FilmPlane's
  // defaults give it: offset 0, one channel, and a fold as a mean. The
  // defaults serve because the CUDA translation units that include this
  // header take no designators.
  [[nodiscard]] static constexpr FilmPlane CountPlane() UMBRA_NONBLOCKING {
    return FilmPlane{};
  }
};

// Plans the film's layout for the vars of `frame`, over its data window:
// the count plane, then one plane per var. It returns none when `frame`
// has:
// - more than kMaxFilmPlanes vars;
// - a var that folds as ranked entries, which no fold takes;
// - more samples per pixel than a count holds (kMostSamplesCounted).
// An empty window takes no floats. Host code, once per product.
[[nodiscard]] std::optional<FilmLayout> PlanFilm(
    const product::FrameParameters& frame);

// The index of `pixel` in a plane over `window`. A plane holds the pixels
// row by row from the window's top left, so the index is
// (row − y₀)·w + (column − x₀). The pixel must lie in the window.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::PixelIndex PixelIndexOf(
    const product::PixelWindow& window,
    const base::math::Point2i<base::math::Raster>& pixel) UMBRA_NONBLOCKING {
  const base::math::Vector2i<base::math::Raster> offset = pixel - window.first;
  return base::quantity::PixelIndex(
      (static_cast<std::uint64_t>(offset.y()) *
       static_cast<std::uint64_t>(window.width())) +
      static_cast<std::uint64_t>(offset.x()));
}

// A batch of sample passes: the half-open range [first, end) of pass
// numbers. Pass s draws sample s of every pixel's sequence (see
// include/umbra/render/backend/integrator/camera_samples.h). So a batch is the
// same work on any device.
//
// A pass number is a base::quantity::PassIndex, and a count of a product's
// passes a base::quantity::PassCount
// (include/umbra/base/quantity/numbered.h). Both are 32 bits wide. This
// covers every pass number, every count of a product's passes and every
// product's samples per pixel, which are its passes. 32 bits suffice for
// two reasons:
// - a film counts at most kMostSamplesCounted samples per pixel;
// - a block of passes crosses the network as two 32-bit numbers
//   (include/umbra/network/protocol/protocol.h).
// A message that holds a count in 64 bits has the count checked as it is
// read (src/network/protocol/wire.h). A sum of passes over several products or
// frames is a total, a base::quantity::PassTotal, and takes 64 bits.
struct PassBatch {
  // The batch's first pass.
  base::quantity::PassIndex first;
  // The pass after the batch's last.
  base::quantity::PassIndex end;

  // Whether the batch holds no pass.
  UMBRA_HOST_DEVICE [[nodiscard]] bool IsEmpty() const UMBRA_NONBLOCKING {
    return end <= first;
  }
  // m, the passes the batch holds.
  UMBRA_HOST_DEVICE [[nodiscard]] base::quantity::PassCount size() const
      UMBRA_NONBLOCKING {
    return IsEmpty() ? base::quantity::PassCount() : end - first;
  }
};

// The counts of a running mean's update: n, the samples the mean holds,
// and m, the samples of the batch it takes in. Each is at most
// kMostSamplesCounted, so n + m fits 32 bits.
struct PassCounts {
  // n, the samples the mean averages before the update.
  base::quantity::SampleCount before;
  // m, the samples of the batch.
  base::quantity::SampleCount batch;
};

// n, the samples a pixel's count holds, from its float in a count plane.
// The result is a whole number from 0 to kMostSamplesCounted. A count read
// from elsewhere, such as the network, is clamped to that range. A NaN
// counts 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::SampleCount SamplesOf(
    float count) UMBRA_NONBLOCKING {
  constexpr auto kMost = static_cast<float>(kMostSamplesCounted.Value());
  if (count > 0.0F) {
    return count < kMost
               ? base::quantity::SampleCount(static_cast<std::uint32_t>(count))
               : kMostSamplesCounted;
  }
  return {};
}

// The float a count plane holds for n, `samples`. It is exact, since a count
// is at most kMostSamplesCounted.
UMBRA_HOST_DEVICE [[nodiscard]] inline float CountOf(
    base::quantity::SampleCount samples) UMBRA_NONBLOCKING {
  return static_cast<float>(samples.Value());
}

// The mean of n + m samples, μ + (x − μ)·m / (n + m). `mean`, μ, is the
// mean of the first n. `batch`, x, is the mean of the other m. `counts`
// gives n and m.
// - With n = 0 it is x, whatever μ held before. So a film needs no clear
//   between products.
// - With m = 0 it is μ.
// - An infinite mean stays infinite, as the mean of samples is when one of
//   them is infinite. A depth is infinite once any sample's ray meets
//   nothing.
UMBRA_HOST_DEVICE [[nodiscard]] inline float UpdateMean(
    float mean, float batch, const PassCounts& counts) UMBRA_NONBLOCKING {
  // n and m, as the numbers the weight divides.
  const std::uint32_t held = counts.before.Value();
  const std::uint32_t taken = counts.batch.Value();
  if (taken == 0) {
    return mean;
  }
  if (held == 0 || !base::math::IsFinite(batch)) {
    return batch;
  }
  if (!base::math::IsFinite(mean)) {
    return mean;
  }
  const float weight =
      static_cast<float>(taken) / static_cast<float>(held + taken);
  return mean + ((batch - mean) * weight);
}

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
