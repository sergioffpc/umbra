// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How many motion samples a value gets over the shutter, and the value at
// each of them. This file owns motion samples
// (docs/adr/0012-umbra-is-a-hydra-renderer.md). Motion blur itself, and how
// transforms blend, are in include/umbra/render/frontend/delegate/motion.h.
//
// Why umbra resamples. A motion sample is the value of a transform or of a
// mesh's points at one time. Hydra gives the value at the times USD authored
// it. Those times need not be equally spaced, nor fall on the shutter's ends.
// Hydra gives the samples within the shutter [t₀, t₁], and one on each side
// that brackets it. Embree and OptiX take motion as n samples equally spaced
// over the shutter:
//
//   tᵢ = t₀ + i·(t₁ − t₀) / (n − 1)
//
// So umbra resamples the authored values at those times.
//
// The count. A value keeps as many samples as it has keys. A value with k
// authored times strictly inside the shutter gets n = k + 2 samples: one at
// each end, and one per authored time between them. Authored times on the
// shutter's ends count as the ends. n is capped at kMaxMotionSamples. Values
// sampled together, such as a prim's points and transform, take the larger
// of their two counts.
//
// The inner samples land on the authored times only when those times are
// equally spaced over the shutter. One key at the center of a centered
// shutter is such a case. Elsewhere, the inner samples fall between keys and
// blend them.
//
// The value at a time. Two authored samples (τⱼ, vⱼ) and (τⱼ₊₁, vⱼ₊₁)
// bracket a time t. The value at t blends them by how far t lies between
// them:
//
//   v(t) = blend(vⱼ, vⱼ₊₁, w),   w = (t − τⱼ) / (τⱼ₊₁ − τⱼ) ∈ [0, 1]
//
// Before the first authored time, the value holds the first sample's value.
// After the last, it holds the last sample's value. `blend` is linear for
// points and the decomposed blend for transforms. For example, keys 0 at
// τ = −1 and 1 at τ = 0 give 0.75 at t = −0.25.
//
// A value whose resampled samples are all equal does not move. It keeps one
// sample, so devices treat it as still and build no motion for it.
//
// Every time here is a quantity::FrameOffset, in frames relative to the frame
// (include/umbra/base/quantity/shutter_time.h). Hydra holds its times as
// floats. HydraTimeOf and FrameOffsetOf convert between the two.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// Is the tag of a value's motion samples over the shutter. Sample 0 is at
// the shutter's open.
struct MotionSample {
  using Rep = std::uint32_t;
};

// A motion sample's position among a value's samples.
using MotionSampleIndex = base::quantity::Index<MotionSample>;
// How many motion samples a value has.
using MotionSamples = base::quantity::Count<MotionSample>;

// The most motion samples a prim gets, whatever Hydra gives. It is also the
// capacity of the arrays the render delegate reads Hydra's time samples
// into. A value with more samples is resampled down to this many, and a
// warning reports it.
inline constexpr MotionSamples kMaxMotionSamples(16);

// How many motion samples `samples` holds, one element each.
template <typename T>
[[nodiscard]] MotionSamples SamplesIn(const std::vector<T>& samples) {
  UMBRA_ASSERT(samples.size() <= std::numeric_limits<std::uint32_t>::max(),
               "motion samples are counted in 32 bits");
  return MotionSamples(static_cast<std::uint32_t>(samples.size()));
}

// Whether there is motion blur: whether `shutter` spans an interval, with
// open < close. A shutter of a single instant (both 0) renders the frame
// frozen.
[[nodiscard]] bool IsMotionBlurred(const scene::Shutter& shutter);

// What sampling did with the motion of a prim, for the warnings that report
// it. The enumerators go from the least to the most severe. A prim's outcome
// is the most severe outcome of its values.
enum class MotionOutcome : std::uint8_t {
  // The value is sampled as given: still, or with at most kMaxMotionSamples
  // samples.
  kSampled,
  // The value has more than kMaxMotionSamples motion samples over the
  // shutter. Sampling resamples it down to that many.
  kResampledDown,
  // The prim's topology changes within the shutter. The prim keeps only its
  // sample at the frame, without blur.
  kTopologyChanges,
};

// `offset` as Hydra holds a time: a float, in frames relative to the frame.
// Hydra takes the ends it samples between as such floats.
// NOLINTNEXTLINE(umbra-unit-time): Hydra's own time, a float.
[[nodiscard]] inline float HydraTimeOf(base::quantity::FrameOffset offset) {
  return static_cast<float>(offset.Value());
}

// The frame offset of `hydra_time`, a sample time as Hydra gives it: a
// float, in frames relative to the frame.
[[nodiscard]] inline base::quantity::FrameOffset FrameOffsetOf(
    // NOLINTNEXTLINE(umbra-unit-time): Hydra's own time, a float.
    float hydra_time) {
  return base::quantity::FrameOffset(static_cast<double>(hydra_time));
}

// A value sampled at times relative to the frame, as Hydra gives it. It
// holds the samples within the shutter and the two that bracket it.
template <typename T>
struct TimedSamples {
  // When each sample is, strictly ascending. Each is one of Hydra's float
  // times, widened.
  std::vector<base::quantity::FrameOffset> times;
  // The value at each of `times`, as many as there are times.
  std::vector<T> values;
};

// How many motion samples a value gets, and whether it was resampled down.
struct MotionSampleCount {
  // n, from 1 (still) to kMaxMotionSamples; never 0.
  MotionSamples count{1};
  // kResampledDown when k + 2 exceeds kMaxMotionSamples and n is capped.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// How many motion samples a value sampled at `times` gets over `shutter`.
// The count is the shutter's two ends plus each time strictly within it, at
// most kMaxMotionSamples. Times at the ends count as the ends. Hydra gives
// the ends as sample times for some values, authored or not. With one time
// at the center of the shutter, the middle sample is the value at that time.
// The count is 1 without motion blur, or with a single sample.
[[nodiscard]] MotionSampleCount CountMotionSamples(
    std::span<const base::quantity::FrameOffset> times,
    const scene::Shutter& shutter);

// The count for two values sampled together, such as a prim's points and
// its transform. It takes the larger count, so neither value loses detail,
// and the more severe outcome.
[[nodiscard]] MotionSampleCount Merge(const MotionSampleCount& lhs,
                                      const MotionSampleCount& rhs);

// The time of sample `index` of `count` equally spaced over `shutter`:
// tᵢ = t₀ + i·(t₁ − t₀) / (count − 1). Index 0 is the shutter's open, and
// index count − 1 its close. When count is below 2, the time is the frame
// itself, at no offset.
[[nodiscard]] base::quantity::FrameOffset UniformTime(
    const scene::Shutter& shutter, MotionSampleIndex index,
    MotionSamples count);

// The value of `samples` at `time`. `blend` mixes the two samples that
// bracket `time`, at the weight w of the file's description. Outside the
// samples, the first or last value holds, without extrapolation. `samples`
// is not empty. `blend(start, end, w)` returns T.
template <typename T, typename Blend>
T ValueAt(const TimedSamples<T>& samples, base::quantity::FrameOffset time,
          const Blend& blend) {
  const auto after = std::ranges::upper_bound(samples.times, time);
  // The index of the first sample strictly after `time`.
  const auto next =
      static_cast<std::size_t>(std::distance(samples.times.begin(), after));
  if (next == 0) {
    return samples.values.front();
  }
  if (next == samples.times.size()) {
    return samples.values.back();
  }
  const base::quantity::FrameOffset start = samples.times.at(next - 1);
  const base::quantity::FrameOffset end = samples.times.at(next);
  // A time exactly on a sample takes that sample's value, without a blend.
  if (time <= start) {
    return samples.values.at(next - 1);
  }
  return blend(samples.values.at(next - 1), samples.values.at(next),
               (time - start) / (end - start));
}

// The motion samples: the values of `samples` at `count` equally spaced
// times over `shutter`. It calls ValueAt at each UniformTime.
template <typename T, typename Blend>
std::vector<T> Resample(const TimedSamples<T>& samples,
                        const scene::Shutter& shutter, MotionSamples count,
                        const Blend& blend) {
  std::vector<T> resampled;
  resampled.reserve(count.Value());
  const MotionSampleIndex end = MotionSampleIndex() + count;
  for (MotionSampleIndex index; index < end; ++index) {
    resampled.push_back(
        ValueAt(samples, UniformTime(shutter, index, count), blend));
  }
  return resampled;
}

// Whether every sample of `samples` is as long as the first. Equal lengths
// mean the topology stays the same throughout.
template <typename T>
bool HasSameSizes(const std::vector<T>& samples) {
  return std::ranges::all_of(samples, [&](const T& sample) {
    return sample.size() == samples.front().size();
  });
}

// Cuts `samples` down to the first when all are equal. A value that does
// not move has one sample.
template <typename T>
void CollapseStill(std::vector<T>& samples) {
  if (samples.size() > 1 && std::ranges::all_of(samples, [&](const T& sample) {
        return sample == samples.front();
      })) {
    samples.resize(1);
  }
}

// A value's motion samples, equally spaced over the shutter, and what
// sampling did with them.
template <typename T>
struct Motion {
  // Empty when there is no motion blur or the value does not move. The
  // caller then uses the value at the frame. Otherwise there are at least
  // two: the first at the shutter's open and the last at its close.
  std::vector<T> samples;
  // See MotionOutcome; kSampled when `samples` is empty.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The motion samples of `samples` over `shutter`, blended by `blend`. It
// runs CountMotionSamples, Resample, then CollapseStill. A value that does
// not move gets no samples.
template <typename T, typename Blend>
Motion<T> MotionOf(const TimedSamples<T>& samples,
                   const scene::Shutter& shutter, const Blend& blend) {
  const MotionSampleCount count = CountMotionSamples(samples.times, shutter);
  if (count.count < MotionSamples(2)) {
    return {};
  }
  std::vector<T> resampled = Resample(samples, shutter, count.count, blend);
  CollapseStill(resampled);
  if (resampled.size() == 1) {
    return {};
  }
  return {.samples = std::move(resampled), .outcome = count.outcome};
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
