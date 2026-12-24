// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sampler hands out the random-looking numbers that a render is made of.
// Every device draws its numbers from it. Each number is in [0, 1): 0 can come
// out, 1 cannot. The renderer turns the numbers into choices, such as where in
// the pixel to look, or which light to ask.
//
// This file owns five ideas, and explains each from zero:
//
// 1. Monte Carlo estimation: averaging random tries to find an answer.
// 2. Importance sampling: trying more often where the answer is large.
// 3. Stratification: spreading the tries, so that none are wasted.
// 4. Quasi-Monte Carlo points: points placed to be spread out.
// 5. Blue noise: arranging the leftover error so that the eye minds it less.
//
// The problem. A pixel is a small square, not a dot. Light reaches it from many
// directions, through every point of the lens, for as long as the shutter is
// open. The pixel's color is the average of all that light, with more weight
// near the pixel's center. There are infinitely many rays of light to average,
// so nobody can add them all up.
//
// Monte Carlo estimation. The answer is to ask a few rays, and average what
// they say. A poll does the same: it asks 1000 people, not the whole country.
// One ray's answer is one sample. A few samples give a rough color, which shows
// as grain, called noise. More samples give a better color.
//
// In mathematics, "add up infinitely many values" is an integral. Write it
// I = ∫_Ω g(x) dx, where:
//
// - x is one choice, such as one point of the lens;
// - Ω is the domain: the set of all the choices;
// - d is the number of dimensions of Ω: how many numbers one choice takes;
// - g(x) is the value found at x. Here it is the radiance that x brings, times
//   its weight in the pixel. Radiance is the light a ray carries, in W/(m²·sr)
//   (see include/umbra/render/frontend/delegate/light.h).
//
// The renderer draws N random choices, X₁ to X_N. The density p(x) says how
// likely each choice is to be drawn (see
// include/umbra/render/backend/density/density.h). It is never negative, and
// ∫_Ω p(x) dx = 1. Its unit is one over the unit of Ω: per pixel² for the
// filter, per m² for a lens, per second for a shutter. The estimate of I is
//
//   ⟨I⟩ = (1/N) Σᵢ g(Xᵢ) / p(Xᵢ)
//
// In words: divide each value by how likely it was, then take the average. The
// division is what makes it fair. A choice drawn twice as often counts half as
// much each time.
//
// An example, small enough to check by hand. Take g(x) = x², for x from 0 to 1.
// The exact answer is 1/3, or 0.333. Draw x evenly, so p = 1. Say the four
// draws are 0.1, 0.4, 0.6 and 0.9:
//
//   (0.01 + 0.16 + 0.36 + 0.81) / 4 = 0.335
//
// Four tries come close to the answer.
//
// The estimate is unbiased: it is sometimes too high and sometimes too low, but
// right on average. That holds as long as p > 0 wherever g ≠ 0. A choice that
// matters must have a chance to be drawn.
//
// The typical size of the mistake is the error, or standard deviation. The
// variance is the error squared. With independent samples, the variance is
// V[g(X)/p(X)] / N, so the error shrinks as 1/√N, whatever d is. Four times the
// samples halve the noise:
//
//   samples per pixel    1     4     16     64
//   noise                1    1/2    1/4    1/8
//
// Importance sampling. Some choices matter more than others. It pays to draw
// them more often: p should have about the same shape as g. Then g/p is nearly
// the same for every sample, and the noise is small.
//
// In the example, large x matter most. Draw x with the density p(x) = 3x². Then
// every sample gives x² / 3x² = 1/3, the exact answer. A perfect p like this is
// rare, but a close one already helps. The pixel filter has a perfect one (see
// include/umbra/render/backend/pixel/pixel_filter.h).
//
// Where the points come from. The sampler does not know about lenses or lights.
// It only gives points in [0, 1)ᵈ: d numbers, each in [0, 1). For d = 2, that
// is a point in a square of side 1. Other code maps the point to a real choice,
// such as a point on a round lens. The mapping gives the choice its density p.
//
// Some sets of points are better than others. There are three kinds:
//
// - Independent random points. Each ignores the others, as dice do. So they
//   clump in some places and leave holes in others. Their error shrinks as
//   1/√N.
// - Stratified points. Cut [0, 1)ᵈ into N cells of equal volume, and put one
//   point at a random place in each cell. This is jittering. No cell is empty,
//   and none is crowded. The variance is never higher than with independent
//   points. It is much lower when g is smooth.
// - Quasi-Monte Carlo points. They are placed on purpose to be spread out. Take
//   any box with one corner at the origin. A box with a quarter of the volume
//   holds about a quarter of the points. The largest miss, over all such boxes,
//   is the discrepancy, and here it is low.
//
// Quasi-Monte Carlo points have the smallest error of the three. It shrinks as
// O((log N)ᵈ / N), which is almost 1/N. The Koksma-Hlawka inequality proves it:
// the error is at most the variation of g times the discrepancy. The variation
// says how much g goes up and down.
//
// Points placed on purpose have one flaw: they are the same every time. Every
// pixel would make the same mistake, and the mistakes would show as a pattern.
// So the sampler randomizes the points, by scrambling them in a way that keeps
// them spread out. The estimate is then unbiased. Each pixel has a scrambling
// of its own, so the mistakes do not line up.
//
// (0, 2)-sequences. A chessboard with one point per square is spread out. But
// all the points of one row could still sit at nearly the same height. A
// (0, 2)-sequence avoids that: it is spread out in many grids at once. Here are
// 4 points, the same ones three times, under three grids:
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
// Every cell of every grid holds exactly one point. With 16 points, the same is
// true of five grids: 16 × 1, 8 × 2, 4 × 4, 2 × 8 and 1 × 16.
//
// The exact rule is for 2ᵏ points. The cells are called elementary intervals,
// and each has the area 2⁻ᵏ:
//
//   [a/2ʲ, (a+1)/2ʲ) × [b/2ᵏ⁻ʲ, (b+1)/2ᵏ⁻ʲ), for every j from 0 to k
//
// Here j picks the grid, and a and b pick the cell in it. A set of 2ᵏ points
// with exactly one in each cell is a (0, k, 2)-net. In a (0, 2)-sequence in
// base 2, the first 2ᵏ points are such a net, for every k. So is each block of
// 2ᵏ points after them.
//
// PMJ02. The sampler's points are a progressive multi-jittered (0, 2) sequence,
// or PMJ02. Each word of the name says one thing:
//
// - jittered: each point sits at a random place inside its cell;
// - multi: that holds in many grids at once, as in the drawing;
// - progressive: points are added one at a time, each into a cell that is still
//   empty. The points so far are always close to well spread, even when their
//   number is not a power of 2.
//
// So a render can stop after any number of samples per pixel, and the samples
// it has are still a good set.
//
// The tables. umbra does not write its own sampler. It uses PmjBnSampler, from
// the library OpenQMC. OpenQMC computes one PMJ02 pattern ahead of time, with
// the stochastic method of Helmer et al. The pattern is a table of 2¹⁶ = 65536
// points, of 4 dimensions each. Dimensions 1 and 2 are one (0, 2)-sequence.
// Dimensions 3 and 4 are another, shuffled against the first. After 65536
// samples, a pixel starts the pattern again.
//
// A draw takes three steps:
//
// 1. It shuffles the sample's index, and reads that point of the pattern.
// 2. It scrambles the point: it XORs the bits with a key. The point moves, but
//    the set stays spread out.
// 3. It turns the 32-bit integers into floats in [0, 1). drawSample does so.
//
// Each device fills its tables once, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). After that, a draw
// only reads them. The same code draws on the CPU and on the GPU. It neither
// allocates nor locks (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Domains. One sample makes several choices: a place in the pixel, a point of
// the lens, a time, a wavelength, a light, and a point on that light. Using the
// same numbers twice would tie two choices together. For example, rays from the
// left of the lens would always see the start of the shutter.
//
// So each choice has a domain of its own (SampleDomain). newDomain opens one.
// It hashes the sampler's state into a new key and a new shuffle. The choice
// then uses the first dimensions of a fresh, well-spread pattern. The other way
// would be one long point with a dimension per choice. Its later dimensions are
// less well spread.
//
// Blue noise. Some error always remains, and pixels end up a little too bright
// or too dark. What matters then is where those pixels are. Here 1 is too
// bright, and 0 is too dark:
//
//   white noise           blue noise
//   1 1 1 0 0 0 1 0       1 0 1 0 0 1 0 1
//   1 1 0 0 0 0 1 1       0 1 0 1 1 0 1 0
//   0 1 0 0 1 1 1 0       1 0 1 0 1 0 0 1
//   1 0 0 1 1 1 0 0       0 1 0 1 0 1 1 0
//
// Both have as many 1s as 0s. In white noise, equal pixels clump by chance, and
// the eye sees blotches. In blue noise, a bright pixel tends to sit beside a
// dark one, and the eye sees fine, even grain. White noise has energy at every
// spatial frequency, low and high. Blue noise has it at high frequencies only.
//
// Independent scramblings would give white noise. So the sampler reads each
// pixel's key and index rank from two tables of 256 × 256 entries. An offline
// optimization, after Belcour and Heitz, chose the entries so that neighbors
// err in opposite directions. The tables repeat across the image, like tiles on
// a floor, and shift for each domain.
//
// Blue noise makes no pixel more exact. It only looks better. Blurring also
// removes it more easily, since a bright pixel and its dark neighbor cancel. So
// it helps the denoiser too (see
// include/umbra/coordinator/image/denoiser.h).
//
// Frames. Each frame of a movie draws different points. With the same points,
// each frame would have the same grain in the same place. The movie would look
// as if filmed through a dirty window. Averaging frames would not remove the
// grain either. So OpenQMC hashes the frame's number into the scrambling.
//
// Beyond 65536 samples per pixel, frames do share points. Call 65536
// consecutive samples a block. OpenQMC hashes the sum of the frame's number and
// the block's number. So block b of frame f draws the points of block 0 of
// frame f + b. For example, block 1 of frame 7 is block 0 of frame 8.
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

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::sampler {

// The source of the numbers of one sample of one pixel. The same inputs always
// give the same numbers. A Sampler is made from:
// - the pixel's column and row;
// - the frame's number, from SamplerNumber;
// - the sample's index within the pixel, from 0 up, from SamplerNumber too;
// - the device's cache, which InitializeSamplerCache fills.
//
// A Sampler is a few words of state, cheap to make and to copy. Each choice of
// the sample draws in a domain of its own (SampleDomain).
using Sampler = oqmc::PmjBnSampler;

// Turns `index`, a frame's or a pass's, into the plain int a Sampler takes. A
// pass is one sample of every pixel, so its index is the sample's index. The
// int must not be negative, so an index too large for an int is a bug, and the
// function asserts it. The index is widened to 64 bits before the check. A
// number cut short first could pass the check by mistake.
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

// The size of the cache, in bytes. The cache is the memory that holds the
// tables, 1.5 MiB in all:
// - the PMJ02 pattern takes 1 MiB: 65536 points × 4 dimensions × 4 bytes;
// - the two blue-noise tables take 0.5 MiB: 2 × 256 × 256 entries × 4 bytes.
inline constexpr std::size_t kSamplerCacheSize = Sampler::cacheSize;

// Fills `cache` with the tables: it generates the PMJ02 pattern, and copies the
// blue-noise tables. Call it once per device, before the device renders. A
// Sampler made from an unfilled cache draws garbage.
//
// The cache lies in the memory of the device that draws from it. It is at least
// kSamplerCacheSize bytes, aligned for std::uint32_t. The function is host
// code, and neither allocates nor fails. Once filled, the cache is only read,
// so every thread may share it.
inline void InitializeSamplerCache(std::span<std::byte> cache) {
  UMBRA_EXPECTS(cache.size() >= kSamplerCacheSize,
                "a device allocates its cache at the size this header gives");
  Sampler::initialiseCache(cache.data());
}

// The choices a path makes, one domain each. A path is the way light takes from
// a light to the camera, followed backwards. It bounces from surface to
// surface, and each point where it bounces is a vertex. newDomain hashes the
// enumerator, so each choice draws numbers unrelated to the others'.
//
// The dimensions are how many numbers the choice takes. A place on a surface
// takes two, as x and y do. A time takes one.
enum class SampleDomain : std::uint8_t {
  // Two dimensions: where in the pixel to look, as an offset from its center.
  kPixelFilter,
  // Two dimensions: the point of the lens the ray leaves from. Many such points
  // together blur what is out of focus.
  kLens,
  // One dimension: the moment, while the shutter is open, at which the ray sees
  // the scene. Many such moments together blur what moves.
  kTime,
  // One dimension: the hero wavelength, as a fraction of the visible range. A
  // path carries four wavelengths, and the hero is the one it draws. See
  // include/umbra/render/backend/spectrum/wavelengths.h.
  kWavelength,
  // One dimension: which light the vertex asks for light.
  kLightChoice,
  // Two dimensions: the point on that light.
  kLightPoint,
  // Two dimensions: the direction in which the path goes on. The surface's BSDF
  // draws it. The BSDF says how much light the surface sends each way: a mirror
  // sends it one way, chalk sends it every way.
  kBsdfDirection,
  // One dimension: whether the path goes on or stops, by Russian roulette. A
  // path that carries little light is likely to stop, which saves work. See
  // include/umbra/render/backend/integrator/path_throughput.h.
  kRoulette,
  // No dimension: it draws nothing, and only leads to the next vertex. Each
  // vertex opens this domain from the last vertex's, and opens its own choices
  // inside it. So the second bounce does not reuse the numbers of the first. A
  // vertex's numbers depend on its pixel, its pass and its bounce.
  kNextVertex,
};

}  // namespace umbra::render::backend::sampler

UMBRA_ASSUME_NONNULL_END
