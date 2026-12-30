// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film: the memory in which umbra gathers an image while it renders. This
// file owns what a film is, how its numbers lie in memory, the running mean,
// and the ways in which two films become one.
//
// The problem. A pixel's value is the mean of many samples. A sample is one try
// at the light that the pixel receives
// (include/umbra/render/backend/sampler/sampler.h). The samples of one image
// are split among devices, which are groups of CPU cores or GPUs, and those
// devices may be in several machines. Each device renders some samples of every
// pixel, and none renders them all. So each has to keep what it has so far, in
// a form that can be joined with what the others have.
//
// The solution. A film holds two things for each pixel: the mean of its samples
// so far, and how many they are. It keeps no sample by itself. The two are
// enough to join films, because a mean of 3 samples can count three times as
// much as a mean of 1 sample. There are three films, and all have the layout
// that this file gives:
//
//   render node A
//     device film ──┐
//                   ├──▶ partial film ──┐
//     device film ──┘                   │   coordinator node
//                                       ├──▶ product film ──▶ image file
//   render node B                       │
//     device film ─────▶ partial film ──┘
//
// - A device film is what one device rendered since it last gave its film away
//   (include/umbra/contract/film/host_film.h).
// - A partial film joins the device films of one render node, a machine that
//   renders. The render node sends it to the coordinator node, the machine that
//   leads the render (include/umbra/contract/pass/product_passes.h). It crosses
//   the network as the pixels of the zones that the render node rendered, laid
//   out as this file says (include/umbra/contract/film/zone_pixels.h).
// - The product film joins all the partial films
//   (include/umbra/contract/film/product_film.h).
//
// If two of them laid their numbers out differently, the depth of a pixel could
// be averaged with the color of another. So both sides plan the layout with the
// one function PlanFilm.
//
// Layout. An image file, or render product, holds several quantities per pixel,
// such as a color and a depth. Each is a render var
// (include/umbra/contract/product/render_vars.h). A var has one or more
// channels, the numbers that it needs per pixel: 4 for a color with its alpha,
// 1 for a depth. The film covers the product's data window, the rectangle of
// pixels that is rendered (include/umbra/contract/product/image.h). It is one
// array of float32 numbers, cut into planes:
//
// 1. The count plane comes first. It holds one number per pixel: how many
//    samples the pixel's means average.
// 2. One plane per var follows, in the order of the product's vars. It holds
//    the var's means.
//
// Inside a plane, the pixels go row by row from the window's top left. The
// channels of one pixel lie together. For example, take a window 3 pixels wide
// and 2 high, with a color of 4 channels and a depth of 1:
//
//   index of each pixel      the film, 36 floats
//     ┌───┬───┬───┐            ┌────────┬─────────────────┬─────────┐
//     │ 0 │ 1 │ 2 │            │ counts │ color           │ depth   │
//     ├───┼───┼───┤            │ 0 to 5 │ 6 to 29         │ 30 to 35│
//     │ 3 │ 4 │ 5 │            └────────┴─────────────────┴─────────┘
//     └───┴───┴───┘
//
// Pixel 4 has its count in float 4. The color plane starts at float 6, and the
// 4 pixels before it take 4 floats each, so its color is in floats 22 to 25.
// Its depth is in float 34.
//
// In general, let the window be w pixels wide, with its top left at (x₀, y₀).
// The pixel at column x and row y has the index
//
//   i = (y − y₀)·w + (x − x₀)
//
// and its channels start at i·c in a plane of c channels. A render buffer, the
// memory that holds one var's image on the host, is laid out like the var's
// plane. So a film merges into render buffers with no conversion.
//
// The running mean. Samples arrive in batches, and the film has to stay a mean
// after each one. Adding up all samples again is impossible, since the film did
// not keep them. It is also not needed. The mean moves toward the mean of the
// new batch, by the share that the batch has of all the samples:
//
// 1. A pixel holds 3 samples of mean 1.
// 2. A batch brings 1 sample of value 3. Now there are 4 samples, and the batch
//    is 1/4 of them.
// 3. The distance from 1 to 3 is 2. The mean moves a quarter of it, to 1.5.
//
// That is the mean of all four: (1 + 1 + 1 + 3) / 4 = 1.5. With μ the mean of
// the n samples held, and x the mean of the m samples of the batch:
//
//   μ' = μ + (x − μ)·m / (n + m)
//
// UpdateMean computes this. The batch may be the samples that a device has
// rendered now (include/umbra/render/backend/pixel/accumulation.h). It may also
// be a whole film: joining two films is the same step, with the second film as
// the batch.
//
// Every sample counts the same. The pixel filter decides where a pixel's
// samples land, and needs no weights
// (include/umbra/render/backend/pixel/pixel_filter.h). So the plain mean is the
// pixel's value.
//
// A film could hold sums instead. A mean has two advantages. The film is an
// image at any moment, with no division left to do. And its numbers stay as
// large as the values themselves, however many samples there are.
//
// Counts. Each pixel has a count of its own, because the pixels of one film may
// hold different numbers of samples. A device drops a sample whose value is not
// a finite number, so that pixel holds one sample fewer than its neighbors
// (include/umbra/render/backend/integrator/pixel_sums.h). Whatever joins two
// films weighs each pixel by its own counts
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). Adaptive
// sampling, which gives some pixels more samples than others on purpose, would
// need the same
// (docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md).
// umbra gives every pixel the same number of passes.
//
// A count is a whole number in a float32. A float32 holds every whole number up
// to 2²⁴, which is 16,777,216, and skips some beyond. So a film counts at most
// that many samples per pixel (kMostSamplesCounted).
//
// The memory of a film may still hold the numbers of an earlier image. While
// the film holds no pass, a device takes every count as 0, whatever the count
// plane says. Its first batch then replaces the old numbers. So a device never
// has to clear its film.
//
// Fold kinds. To fold is to join two films of one product into one. A fold kind
// says how a plane does it:
//
// - Running means. Each number is a mean, and folds on its own with UpdateMean.
//   Every var that umbra renders is of this kind.
// - Ranked entries. The numbers of a pixel are a list, such as "the ball covers
//   70% of this pixel, and the floor 30%", with the largest share first. In
//   another film, the floor may come first. Averaging first with first would
//   then mix the ball with the floor. So the fold has to match the entries by
//   name, over the whole list of the pixel, and keep the K largest. No film
//   holds a plane of this kind: PlanFilm refuses it. The kind is that of
//   Cryptomatte, a list of the objects in a pixel
//   (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md), and of
//   deep pixels, a list of the surfaces in a pixel
//   (docs/adr/0051-deep-pixels-hold-ranked-surfaces.md).
//
// Because of the second kind, no fold ever splits the numbers of a pixel.
//
// A film holds color as CIE XYZ, a way to write a color as three numbers. The
// color becomes ACEScg, the color space of the image file, once the product
// film is whole (include/umbra/coordinator/image/film_color.h).
//
// The code is single-source, so CPUs and GPUs share it
// (include/umbra/base/core/single_source.h). The code that a device runs does
// not allocate (docs/adr/0003-no-allocations-on-the-hot-path.md). Each device
// keeps its film in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). Passes, and how
// the devices share them, are in
// include/umbra/contract/pass/image_tile_counter.h and
// docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md.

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

// The most render vars a film holds a plane for. With this bound, FilmLayout
// is plain data of a fixed size. A GPU reads the same bytes that the host
// writes.
inline constexpr std::uint32_t kMaxFilmPlanes = 16;

// The most samples per pixel a film counts. A float32 holds every whole number
// up to 2²⁴, and rounds 2²⁴ + 1 to 2²⁴.
inline constexpr base::quantity::SampleCount kMostSamplesCounted(
    std::uint32_t{1} << 24U);

// Is the tag of a film's floats: those of the count plane, then those of the
// var planes.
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

  // The count plane: one float per pixel, at the film's start. The defaults of
  // FilmPlane describe it: offset 0 and one channel. The defaults serve because
  // the CUDA translation units that include this header take no designators.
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

// The layout of the planes of `layout` over `pixels` pixels, rather than
// over the data window: the same planes in the same order, each with its
// channels, its source and its fold. A film of zones is laid out so, over the
// pixels of its zones (include/umbra/contract/film/zone_pixels.h). Host code.
[[nodiscard]] FilmLayout LayoutOver(const FilmLayout& layout,
                                    base::quantity::PixelCount pixels);

// Whether `layout` holds a plane of `source`. Host code, once per product.
[[nodiscard]] bool HasPlaneOf(const FilmLayout& layout,
                              product::VarSource source);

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

// A batch of sample passes: the pass numbers from `first` up to `end`, without
// `end` itself. For example, first 4 and end 8 are passes 4, 5, 6 and 7. A
// sample pass is one sample of every pixel. Pass s draws sample s of each pixel
// (include/umbra/render/backend/integrator/camera_samples.h). So a batch is the
// same work on any device.
//
// A pass number is a base::quantity::PassIndex, and a count of a product's
// passes a base::quantity::PassCount
// (include/umbra/base/quantity/numbered.h). Both are 32 bits wide. This
// covers every pass number and every count of a product's passes. A product
// has as many passes as samples per pixel. 32 bits suffice for two reasons:
// - a film counts at most kMostSamplesCounted samples per pixel;
// - a zone crosses the network as two 32-bit numbers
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

// The two counts that a running mean's update weighs: n, the samples that the
// mean holds, and m, the samples of the batch it takes in. Each is at most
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
// - Once μ or x is infinite, the result is infinite, as the mean of samples is
//   when one of them is. A depth is infinite once any sample's ray meets
//   nothing. The formula could give a NaN there, since it may subtract one
//   infinity from another. So the function returns before it.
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
