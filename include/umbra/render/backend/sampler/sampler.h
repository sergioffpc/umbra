// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sampler every device draws its samples from. It is OpenQMC's PmjBnSampler
// behind one alias: progressive multi-jittered (0,2) sequences, with blue noise
// between pixels. Each device initializes the sampler's tables once, in its own
// memory (docs/adr/0013-devices-render-from-their-own-memory.md). Drawing a
// sample is single-source, and neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns Monte Carlo
// estimation, importance sampling, stratification and quasi-Monte Carlo points.
//
// Monte Carlo estimation. A pixel's value is an integral. It integrates the
// radiance that reaches the film over the pixel filter's footprint, the lens
// and the shutter. Once light is transported, it also integrates over every
// path light can take. Radiance is the flux a ray carries per unit of projected
// area and of solid angle, in W/(m²·sr) (see
// include/umbra/render/frontend/delegate/light.h).
//
// Such an integral has no closed form, so the renderer estimates it from random
// samples. Write the integral I = ∫_Ω g(x) dx, over a domain Ω of d dimensions.
// The renderer draws N samples X₁ … X_N with a density p over Ω: how likely
// each point is to be drawn (include/umbra/render/backend/density/density.h
// owns densities). A density is never negative, and ∫_Ω p(x) dx = 1. Its unit
// is one over the measure of Ω: per pixel² for the filter, per m² for a lens,
// per second for a shutter. The estimate is
//
//   ⟨I⟩ = (1/N) Σᵢ g(Xᵢ) / p(Xᵢ)
//
// The estimator is unbiased: its expected value is I, as long as p > 0 wherever
// g ≠ 0. With independent samples, its variance is V[g(X)/p(X)] / N. So its
// error, the standard deviation, falls as 1/√N, whatever d is. Four times the
// samples halve the noise: 16 samples per pixel are half as noisy as 4.
//
// Importance sampling chooses p close in shape to g. Then g/p varies little,
// and the variance is small. The pixel filter does so exactly (see
// include/umbra/render/backend/pixel/pixel_filter.h).
//
// Every sample starts as a uniform point in [0, 1)ᵈ. A mapping, such as the
// inverse of a cumulative distribution, turns that point into a sample of p.
// How the uniform points are chosen sets the error:
//
// - Independent random points clump and leave gaps. Their error is O(1/√N).
// - Stratified points split [0, 1)ᵈ into N cells of equal volume, and put one
//   point at a random place in each cell. This is jittering. The points do not
//   clump, and the variance is lower for every integrand, much lower for a
//   smooth one.
// - Quasi-Monte Carlo points have a low discrepancy: every box anchored at the
//   origin holds a fraction of the points close to its volume. Their error
//   falls almost as 1/N, as O((log N)ᵈ / N), against 1/√N for random points.
//   The Koksma-Hlawka inequality gives this bound: the error of their mean is
//   at most the integrand's variation times the discrepancy.
//
// Randomizing quasi-Monte Carlo points, by scrambling or by shifting them,
// makes the estimator unbiased. A different randomization per pixel makes the
// pixels' errors independent of one another, rather than one pattern repeated
// in every pixel. The blue-noise tables decide how those errors spread across
// the image (below).
//
// (0, 2)-sequences. Their points are stratified in many grids at once. A
// (0, 2)-sequence in base 2 is a sequence of points in [0, 1)². Every prefix of
// 2ᵏ points is a (0, k, 2)-net, and so is every following block of 2ᵏ points.
// In a (0, k, 2)-net, each elementary interval holds exactly one point. The
// elementary intervals are these rectangles, each of area 2⁻ᵏ:
//
//   [a/2ʲ, (a+1)/2ʲ) × [b/2ᵏ⁻ʲ, (b+1)/2ᵏ⁻ʲ), for every j from 0 to k
//
// So the points are stratified in several grids at once:
//
// - in 1D on each axis, where 2ᵏ rows and 2ᵏ columns hold one point each, as
//   n-rooks;
// - in a square grid, when k is even;
// - in every rectangular grid in between.
//
// For example, 16 points (k = 4) fill each cell of a 16 × 1, 8 × 2, 4 × 4,
// 2 × 8 and 1 × 16 grid exactly once.
//
// A progressive multi-jittered (0, 2) sequence, PMJ02, builds such a sequence
// by jittering. Each new point lands at a random place in an elementary
// interval that is still empty. So the points are random within their strata. A
// prefix of any length, not only a power of 2, stays close to stratified. A
// render can therefore stop after any number of samples per pixel and still
// have a good set.
//
// OpenQMC precomputes one PMJ02 pattern of 4 dimensions, for 2¹⁶ sample
// indices. The pattern's first pair of dimensions is a (0, 2)-sequence. Its
// second pair is another (0, 2)-sequence, shuffled against the first. The
// stochastic method of Helmer et al. generates the pattern. A pixel's samples
// beyond 2¹⁶ repeat it.
//
// A draw looks up the pattern at a shuffled index, and scrambles the point by
// XOR with a key. The scrambling randomizes the points and keeps their
// stratification. drawSample turns the 32-bit integers into floats in [0, 1).
//
// A sample needs several quantities: the filter offset, the lens point, the
// time, the wavelength, the light and the point on that light. Each quantity
// draws in a domain of its own.
// newDomain opens a domain with a key of its own (SampleDomain). It hashes the
// sampler's state into a new key and shuffle. So each quantity draws its first
// dimensions from an independent, well-stratified pattern, rather than from the
// higher dimensions of one long point.
//
// Blue noise. The blue-noise tables make the image's error look finer. Each
// pixel's points are a randomized PMJ02 sequence, so each pixel converges as
// fast as the sequence allows. If neighboring pixels had independent
// randomizations, their errors would be white noise. White noise has as much
// energy at low spatial frequencies as at high ones, and reads as blotches.
//
// The blue-noise variant takes each pixel's key and index rank from two
// 256 × 256 tables. The tables tile the image, and shift per domain. An offline
// optimization, after Belcour and Heitz, makes neighboring pixels' errors
// anticorrelated. The error between pixels is then blue noise, with its energy
// at high frequencies only. Blue noise lowers no pixel's error, but it looks
// finer. A spatial filter, such as the denoiser (see
// include/umbra/coordinator/image/denoiser.h), also removes more of it.
//
// Frames. A frame's number seeds its points, so that the errors of two frames
// are independent. If every frame's pixels drew the same points, every frame
// would repeat one error. That noise stands still on the screen while the scene
// moves under it, and averaging frames does not lower it. So OpenQMC hashes the
// frame's number into the randomization every domain starts from.
//
// OpenQMC hashes the sum of the frame's number and the block's number. A block
// is 2¹⁶ consecutive sample indices. So block b of frame f draws the points of
// block 0 of frame f + b. Consecutive frames share whole blocks of points only
// beyond 2¹⁶ samples per pixel.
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

// The sampler of one sample of one pixel. A Sampler is made from the pixel's
// column and row, the frame's number, the sample's index within the pixel
// (from 0 up) and the device's cache. SamplerNumber gives the frame's number
// and the index. A Sampler is a few words of state, cheap to make and to copy.
// The sample draws each of its quantities in a domain of its own.
using Sampler = oqmc::PmjBnSampler;

// `index`, a frame's or a pass's, as the int a Sampler takes for its frame
// and for its index. That int must not be negative. The index is widened
// before the check, so that no number narrows before it.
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

// The size, in bytes, of a sampler's cache: 1.5 MiB in all. The PMJ02 pattern
// takes 1 MiB: 2¹⁶ indices of 4 dimensions of 32 bits. The two blue-noise
// tables take 0.5 MiB: 256 × 256 32-bit entries each.
inline constexpr std::size_t kSamplerCacheSize = Sampler::cacheSize;

// Initializes `cache` in the memory of the device that draws from it. The cache
// is at least kSamplerCacheSize bytes, aligned for std::uint32_t. The function
// generates the PMJ02 pattern and copies the blue-noise tables. It is host
// code, run once per device before the device renders. It neither allocates nor
// fails. From then on the cache is read-only, so every thread may share it.
inline void InitializeSamplerCache(std::span<std::byte> cache) {
  UMBRA_EXPECTS(cache.size() >= kSamplerCacheSize,
                "a device allocates its cache at the size this header gives");
  Sampler::initialiseCache(cache.data());
}

// The domains of a path's samples. Each domain is a key that newDomain hashes,
// and gives its quantity a pattern independent of the other quantities'.
enum class SampleDomain : std::uint8_t {
  // Two dimensions: the offset from the pixel's center.
  kPixelFilter,
  // Two dimensions: the point of the lens a ray leaves from.
  kLens,
  // One dimension: the time within the shutter.
  kTime,
  // One dimension: the hero wavelength, as a fraction of the visible range.
  kWavelength,
  // One dimension: the light a vertex of the path is lit by.
  kLightChoice,
  // Two dimensions: the point on that light.
  kLightPoint,
  // Two dimensions: the direction the BSDF draws for the path to go on in.
  kBsdfDirection,
  // One dimension: whether the path goes on, by Russian roulette.
  kRoulette,
  // No dimension: the key of the next vertex's domains. Each vertex opens it
  // from the last, so a vertex's numbers depend on its pixel, its pass and its
  // bounce.
  kNextVertex,
};

}  // namespace umbra::render::backend::sampler

UMBRA_ASSUME_NONNULL_END
