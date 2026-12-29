// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sampler gives a render its random numbers. Each number lies in [0, 1): 0
// may come out, and 1 may not. The renderer turns the numbers into choices,
// such as where in a pixel a ray of light is looked for. Every device draws all
// its numbers here. This file owns why a render needs random numbers, and what
// makes some of them better than others: Monte Carlo estimation, noise,
// importance sampling, stratification, the PMJ02 sequence, sampling domains and
// blue noise.
//
// The problem. A pixel is a small square of the image, and shows one color.
// Many rays of light make that color. They cross the pixel at different places,
// pass through different points of the lens, arrive at different moments while
// the shutter is open, and hold different wavelengths. The color is the sum of
// what they all bring. There is no end to the rays, so no program can visit
// each one.
//
// Integrals. A sum over a continuous range, like that one, is an integral. To
// see what it is, take a smaller one: the area under the curve g(x) = x², for x
// from 0 to 1. Cut the range into 4 pieces of width 0.25. Over each piece,
// stand a bar as high as the curve is at the middle of the piece:
//
//   1 ┤         ▁▁▁
//     │         ███
//     │      ▄▄▄███
//     │▁▁▁▄▄▄██████
//   0 └────────────▶ x
//     0           1
//
// The middles are 0.125, 0.375, 0.625 and 0.875. The bars have the heights
// 0.016, 0.141, 0.391 and 0.766, and each has the area of its height times
// 0.25. The four areas add up to 0.328. More and thinner bars come closer to
// the area under the curve, which is exactly 1/3. That exact value is the
// integral. So an integral is a sum over many small pieces: the value on each
// piece, times the size of the piece. It is written ∫ g(x) dx, where dx is the
// size of a small piece.
//
// Why not add up pieces. The curve above has one number to choose, x. A ray has
// many: two for its place in the pixel, two for its point of the lens, one for
// its moment and one for its wavelength. Cutting each of these 6 into 10 pieces
// makes 10⁶ combinations, a million rays for one pixel. Each surface that the
// light meets on its way adds more numbers, and multiplies the rays again.
//
// Monte Carlo estimation. The solution is to visit a few places, chosen at
// random, and to take the mean of what they give. Each place is a sample. For
// the curve, draw four numbers evenly in [0, 1), such as 0.1, 0.4, 0.6 and 0.9.
// The mean of their squares is
//
//   (0.01 + 0.16 + 0.36 + 0.81) / 4 = 0.335
//
// That is close to 1/3 already. Four other numbers would give another result, a
// little too high or a little too low. Such a result is an estimate, and what
// computes it is an estimator.
//
// Uneven samples. The samples need not fall evenly. Suppose they fall three
// times as often in the right half of the range as in the left half. A plain
// mean would then count the right half too much. So each sample is divided by
// its density p, which says how thickly the samples fall where it lies
// (include/umbra/render/backend/density/density.h). Here p is 0.5 in the left
// half and 1.5 in the right half. For the samples 0.25, 0.6, 0.75 and 0.9, the
// estimate is
//
//   (0.0625/0.5 + 0.36/1.5 + 0.5625/1.5 + 0.81/1.5) / 4 = 0.32
//
// A place that is drawn three times as often counts a third as much each time,
// so the two effects cancel.
//
// The estimator. For N samples X₁ to X_N, each drawn with the density p, the
// estimate of the integral I = ∫ g(x) dx is
//
//   ⟨I⟩ = (1/N) Σᵢ g(Xᵢ) / p(Xᵢ)
//
// For a pixel, x stands for all the choices of one ray, and g(x) is the light
// that the ray brings, its radiance
// (include/umbra/render/frontend/delegate/light.h), times how much the ray
// counts in the pixel. The unit of p is one over the unit of what is drawn: per
// pixel² for a place in the pixel, per square meter for a point of a lens, per
// second for a moment. The size of a small piece times its density has no unit,
// and all such products add up to 1.
//
// Unbiased. The estimate is sometimes too high and sometimes too low. An
// estimator is unbiased when its expected value, the mean over many tries, is
// exactly I. This one is, on one condition: p is above 0 wherever g is not 0. A
// place that brings light and is never drawn would be missing from every
// estimate, and the image would be too dark.
//
// Noise. Pixels that should look alike come out a little different, since each
// has samples of its own. That is noise, and the eye sees it as grain. The size
// of a typical error, up or down, is the standard deviation of the estimate.
// Its square is the variance. The errors of the samples partly cancel, since
// some are too high and others too low. So the noise falls as samples are
// added, but slowly: with independent samples, it falls as 1/√N.
//
//   samples per pixel    1     4     16    64
//   noise                1    1/2   1/4   1/8
//
// Four times the samples halve the noise. This holds however many numbers one
// sample takes, which is what adding up pieces cannot do. The variance is that
// of one sample's quotient g/p, divided by N.
//
// Importance sampling. The noise comes from quotients g/p that differ from
// sample to sample. If all were equal, one sample would be enough. So the
// renderer draws more samples where g is large, and lets each count for less,
// which brings the quotients close together. For the curve x², the best density
// is p(x) = 3x². Every sample then gives x² / 3x² = 1/3, the exact answer. The
// catch is that the 3 comes from knowing the answer. A render does not know it,
// but often knows roughly where the light comes from, and that already helps.
// The pixel filter is a case where the shape of p is exact
// (include/umbra/render/backend/pixel/pixel_filter.h).
//
// From numbers to choices. The sampler knows nothing of lenses or lights. It
// gives points spread evenly over [0, 1)ᵈ: d numbers, each in [0, 1). For
// d = 2, that is a point of a square with sides of length 1. The code that
// makes a choice maps the point to it, for example to a point on a round lens,
// and the mapping gives the choice its density. One such mapping is inversion
// (include/umbra/render/backend/density/discrete_choice.h).
//
// Stratification. Where the points fall in the square decides how much noise is
// left. Here are 16 points, drawn in two ways over the same grid of 16 cells:
//
//   independent             one per cell
//   ┌───┬───┬───┬───┐       ┌───┬───┬───┬───┐
//   │ ● │   │●● │  ●│       │●  │ ● │  ●│ ● │
//   ├───┼───┼───┼───┤       ├───┼───┼───┼───┤
//   │●●●│ ● │   │   │       │  ●│●  │ ● │  ●│
//   ├───┼───┼───┼───┤       ├───┼───┼───┼───┤
//   │   │● ●│ ● │●  │       │ ● │  ●│●  │ ● │
//   ├───┼───┼───┼───┤       ├───┼───┼───┼───┤
//   │   │●  │   │●●●│       │●  │ ● │ ● │●  │
//   └───┴───┴───┴───┘       └───┴───┴───┴───┘
//
// Independent points ignore one another. So by chance they clump in some cells
// and leave others empty. What lies in an empty cell is missing from the
// estimate, and what lies in a full one counts several times. Stratified points
// put one point at a random place of each cell, which is also called jittering.
// Every part of the square is then visited. The variance is never higher than
// with independent points, and much lower where g changes smoothly.
//
// Low discrepancy. Points can be spread out more evenly still. Take a box that
// has one corner at the origin of the square, and covers a quarter of it. Of 16
// points, 4 should fall in it. If 6 do, the box is wrong by 2/16. The worst
// such error, over all the boxes with a corner at the origin, is the
// discrepancy of the points. Points made to keep it low are called quasi-Monte
// Carlo points. Their error is at most the discrepancy times how much g goes up
// and down, its variation, which is the Koksma-Hlawka inequality. It falls as
// O((log N)ᵈ / N). That is almost as 1/N, where independent points give 1/√N.
//
// Scrambling. Points that a rule places are the same every time. Every pixel
// would then make the same error, and the errors would show as a pattern. So
// each pixel moves the points at random, in a way that keeps them spread out.
// This makes the estimate unbiased too.
//
// (0, 2)-sequences. One point in each cell of a 4 × 4 grid is not yet the best
// spread. All 4 points of a row of cells could lie at nearly the same height. A
// (0, 2)-sequence avoids this, since it is stratified in several grids at once.
// Here are the same 4 points under three grids:
//
//   4 columns         2 × 2 squares     4 rows
//   ┌──┬──┬──┬──┐     ┌─────┬─────┐     ┌───────────┐
//   │  │● │  │  │     │   ● │     │     │   ●       │
//   │  │  │  │  │     │     │     │     ├───────────┤
//   │  │  │  │● │     │     │   ● │     │         ● │
//   │  │  │  │  │     ├─────┼─────┤     ├───────────┤
//   │● │  │  │  │     │●    │     │     │●          │
//   │  │  │  │  │     │     │     │     ├───────────┤
//   │  │  │● │  │     │     │●    │     │      ●    │
//   └──┴──┴──┴──┘     └─────┴─────┘     └───────────┘
//
// Each cell of each grid holds exactly one point. For 16 points, the same holds
// in five grids: 16 × 1, 8 × 2, 4 × 4, 2 × 8 and 1 × 16. In general, it holds
// for 2ᵏ points in every grid of 2ᵏ equal cells whose sides are 1 divided by a
// power of 2. These cells are called elementary intervals:
//
//   [a/2ʲ, (a+1)/2ʲ) × [b/2ᵏ⁻ʲ, (b+1)/2ᵏ⁻ʲ), for every j from 0 to k
//
// Here j picks the grid, and a and b pick the cell in it. A set of 2ᵏ points
// with one in each cell is a (0, k, 2)-net. In a (0, 2)-sequence in base 2, the
// first 2ᵏ points are such a net for every k, and so is every following block
// of 2ᵏ points.
//
// PMJ02. The sampler's points are a progressive multi-jittered (0, 2) sequence,
// PMJ02 for short. Each word says one thing:
//
// - Jittered: each point lies at a random place of its cell.
// - Multi: this holds in several grids at once, as in the drawing.
// - Progressive: the points come one by one, each in a cell that is still
//   empty. So the points so far are always close to stratified, even when their
//   number is not a power of 2.
//
// So a render can stop after any number of samples per pixel, and those it has
// are well spread.
//
// The tables. umbra takes its sampler from the library OpenQMC, under the name
// PmjBnSampler. The library computes one PMJ02 pattern before the render, by
// the stochastic method of Helmer et al. The pattern is a table of 2¹⁶ = 65536
// points of 4 numbers each. The first two numbers of the points are a
// (0, 2)-sequence. The last two are another one, shuffled against the first. A
// draw takes three steps:
//
// 1. It shuffles the sample's index with a key, and reads the pattern there.
//    The shuffle keeps every prefix of the samples well spread.
// 2. It scrambles the point: it flips some of its bits, by XOR with bits made
//    from the key. Flipping the first bit of x, for example, swaps the left
//    half of the square with the right half. A grid with one point in each cell
//    still has one in each cell.
// 3. It turns the 32-bit integers into floats in [0, 1).
//
// After 65536 samples, a pixel reads the same pattern again with another key.
// Each device fills the tables once, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). After that, a draw
// only reads them. It is single-source
// (include/umbra/base/core/single_source.h), and neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Domains. One sample makes many choices, and each needs numbers of its own. If
// the lens and the shutter used the same number, rays through the left of the
// lens would always see the scene as the shutter opens. So each choice draws in
// a domain: a set of numbers unrelated to those of the other choices
// (SampleDomain). newDomain opens one. It hashes the choice's number into the
// sampler's state, which changes the key of the draw. Each choice then takes
// the first numbers of a pattern of its own. The alternative is one long point,
// with a few numbers for each choice, and the later numbers of such points are
// less well spread.
//
// Blue noise. Some error is always left, and makes a pixel too bright or too
// dark. How bad it looks depends on where such pixels lie. Below, █ is too
// bright and · is too dark:
//
//   white noise     blue noise
//   ███···█·        █·█··█·█
//   ██····██        ·█·██·█·
//   ·█··███·        █·█·█··█
//   █··███··        ·█·█·██·
//
// Both have as many bright pixels as dark ones. In white noise, each pixel's
// error ignores the others, so equal ones clump, and the eye sees blotches. In
// blue noise, a bright pixel tends to lie beside a dark one, and the eye sees a
// fine and even grain. The names tell how the pattern changes across the image.
// White noise changes at every pace, slow and fast: it has every spatial
// frequency. Blue noise has only the high ones.
//
// If each pixel took its key at random, the errors would be white noise. So the
// sampler reads each pixel's key, and a number that changes the order of its
// samples, from two tables of 256 × 256 entries. The entries come from an
// optimization, after Belcour and Heitz, that makes neighboring pixels err in
// opposite directions. The tables repeat across the image, and shift for each
// domain. No pixel becomes more exact. But a filter that averages neighbors,
// such as the denoiser (include/umbra/coordinator/image/denoiser.h), removes
// more of the noise, since a bright pixel and its dark neighbor cancel.
//
// Frames. Each frame of an animation draws other points. With the same points,
// each frame would repeat the same errors. The grain would then stand still on
// the screen while the scene moves under it, and averaging frames would not
// lower it. So OpenQMC hashes the frame's number into the state from which
// every domain starts.
//
// Beyond 65536 samples per pixel, frames share points. Call 65536 consecutive
// samples a block. OpenQMC hashes the frame's number plus the block's number.
// So block b of frame f draws the points of block 0 of frame f + b. For
// example, block 1 of frame 7 draws the points of block 0 of frame 8.
//
// Sources:
// - Per Christensen, Andrew Kensler and Charlie Kilpatrick, "Progressive
//   Multi-Jittered Sample Sequences", Computer Graphics Forum 37(4)
//   (Eurographics Symposium on Rendering), 2018, doi:10.1111/cgf.13472;
//   the PMJ02 sequences.
// - Andrew Helmer, Per Christensen and Andrew Kensler, "Stochastic
//   Generation of (t, s) Sample Sequences", Eurographics Symposium on
//   Rendering, 2021, doi:10.2312/sr.20211287; how OpenQMC generates them.
// - Laurent Belcour and Eric Heitz, "Lessons Learned and Improvements when
//   Building Screen-Space Samplers with Blue-Noise Error Distribution", ACM
//   SIGGRAPH 2021 Talks, 2021, doi:10.1145/3450623.3464645; the
//   optimization OpenQMC's blue-noise tables extend.
// - Josh Bainbridge, "OpenQMC", 2022,
//   https://github.com/AcademySoftwareFoundation/openqmc; the library,
//   whose README gives the two references above.

#pragma once

#include <oqmc/pmjbn.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/uniform_number.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::sampler {

// The sampler of one sample of one pixel. The same inputs always give the same
// numbers. A Sampler is made from:
// - the pixel's column and row;
// - the frame's number, through SamplerNumber;
// - the sample's index within the pixel, from 0 up, through SamplerNumber;
// - the device's cache, which InitializeSamplerCache fills.
//
// A Sampler is a few words of state, cheap to make and to copy. The sample
// draws each of its choices in a domain of its own (SampleDomain).
using Sampler = oqmc::PmjBnSampler;

// `index`, a frame's or a pass's, as the int a Sampler takes. A pass draws one
// sample of each pixel, so its index is the sample's index within the pixel. A
// Sampler takes no negative index, so an index too large for an int is an
// error, which a debug build catches. The check widens the index to 64 bits
// first, so no number is cut short before it.
template <base::quantity::Numbered Tag>
UMBRA_HOST_DEVICE [[nodiscard]] int SamplerNumber(
    base::quantity::Index<Tag> index) UMBRA_NONBLOCKING {
  constexpr auto kMost =
      static_cast<std::uint64_t>(std::numeric_limits<int>::max());
  const auto number = static_cast<std::uint64_t>(index.Value());
  UMBRA_EXPECTS(number <= kMost,
                "a film counts at most 2^24 passes, and the time codes of a "
                "run's frames fit one message of 1 MiB");
  return static_cast<int>(number);
}

// The size, in bytes, of a sampler's cache, the memory that holds the tables.
// It is 1.5 MiB in all:
// - the PMJ02 pattern takes 1 MiB: 65536 points of 4 numbers of 4 bytes;
// - the two blue-noise tables take 0.5 MiB: 256 × 256 entries of 4 bytes each.
inline constexpr std::size_t kSamplerCacheSize = Sampler::cacheSize;

// Fills `cache`, in the memory of the device that draws from it: generates the
// PMJ02 pattern, and copies the blue-noise tables. The cache is at least
// kSamplerCacheSize bytes, aligned for std::uint32_t. The function is host
// code, called once per device before the device renders. It neither allocates
// nor fails. From then on the cache is only read, so every thread may share it.
inline void InitializeSamplerCache(std::span<std::byte> cache) {
  UMBRA_EXPECTS(cache.size() >= kSamplerCacheSize,
                "a device allocates its cache at the size this header gives");
  Sampler::initialiseCache(cache.data());
}

// The choices that a path makes, each with a domain of its own. A path is the
// chain of rays that one sample follows from the camera toward a light. Each
// point where it meets a surface is a vertex
// (include/umbra/render/backend/integrator/indirect_light.h). newDomain hashes
// the enumerator, so each choice draws numbers unrelated to the others':
//
//   camera ray      kPixelFilter, kLens, kTime, kWavelength
//   first vertex    kLightChoice, kLightPoint, kBsdfDirection, kRoulette,
//                   and kGuiding where a guiding field guides the bounce
//       │ kNextVertex
//       ▼
//   second vertex   kLightChoice, kLightPoint, kBsdfDirection, kRoulette
//       │ kNextVertex
//       ▼
//
// The dimensions of a choice are how many numbers it takes. A point of a
// surface takes two, and a moment takes one.
enum class SampleDomain : std::uint8_t {
  // Two dimensions: the offset from the pixel's center.
  kPixelFilter,
  // Two dimensions: the point of the lens a ray leaves from.
  kLens,
  // One dimension: the time within the shutter.
  kTime,
  // One dimension: the hero wavelength, as a fraction of the visible range. It
  // is the first of the four wavelengths a path carries
  // (include/umbra/render/backend/spectrum/wavelengths.h).
  kWavelength,
  // One dimension: the light a vertex of the path is lit by.
  kLightChoice,
  // Two dimensions: the point on that light.
  kLightPoint,
  // Two dimensions: the direction the path goes on in. The BSDF draws it, which
  // says where the surface sends its light
  // (include/umbra/render/backend/material/bsdf_sample.h).
  kBsdfDirection,
  // One dimension: whether the path goes on, by Russian roulette, which ends
  // dim paths early
  // (include/umbra/render/backend/integrator/path_throughput.h).
  kRoulette,
  // No dimension: it draws nothing, and leads to the next vertex. Each vertex
  // opens it from the last, and opens its own choices inside it. So the second
  // vertex does not repeat the numbers of the first: a vertex's numbers depend
  // on its pixel, its frame, its pass and its bounce.
  kNextVertex,
  // Two dimensions, drawn only by a device that holds a guiding field: the
  // region of the field that the bounce reads, and whether the field or the
  // BSDF draws the direction
  // (include/umbra/render/backend/integrator/guided_bsdf.h). It comes last, so
  // that the enumerators before it, and the numbers they draw, stay as they
  // are.
  kGuiding,
};

// The first uniform number of `domain` of `sampler`, the best spread of the
// domain's numbers (include/umbra/base/quantity/uniform_number.h). OpenQMC
// keeps every number it draws below 1.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::UniformNumber
DrawUniform(const Sampler& sampler, SampleDomain domain) UMBRA_NONBLOCKING {
  std::array<float, 1> drawn{};
  sampler.newDomain(static_cast<int>(domain)).drawSample<1>(drawn.data());
  return base::quantity::UniformNumber(drawn.front());
}

// The first two uniform numbers of `domain` of `sampler`, as a point of the
// unit square.
UMBRA_HOST_DEVICE
[[nodiscard]] inline base::math::Point2f<base::math::UnitSquare>
DrawUniformPair(const Sampler& sampler, SampleDomain domain) UMBRA_NONBLOCKING {
  std::array<float, 2> drawn{};
  sampler.newDomain(static_cast<int>(domain)).drawSample<2>(drawn.data());
  return {drawn.front(), drawn.back()};
}

}  // namespace umbra::render::backend::sampler

UMBRA_ASSUME_NONNULL_END
