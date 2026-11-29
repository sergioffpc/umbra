// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Motion samples (docs/adr/0012-umbra-is-a-hydra-renderer.md): how many a
// value sampled over the shutter gets, and its values at those equally
// spaced times, blended between the samples Hydra gives of it. Motion blur
// itself, and how transforms blend: see src/delegate/motion.h.
//
// Hydra gives a value, a transform or a mesh's points, at the times USD
// authored it, which need not be equally spaced nor fall on the shutter's
// ends: the samples within the shutter [t₀, t₁] and one on each side that
// brackets it. Embree and OptiX take motion as n samples equally spaced over
// [t₀, t₁], tᵢ = t₀ + i (t₁ − t₀) / (n − 1), so umbra resamples.
//
// The count. A value with k authored times strictly inside the shutter gets
// n = k + 2 samples: one at each end, and one per authored time between,
// so that the motion keeps as many samples as it has keys. The inner
// samples land on the authored times only when those are equally spaced
// over the shutter, as with one key at the center of a centered shutter;
// elsewhere they fall between keys and blend them. Authored times on the
// shutter's ends count as the ends. n is capped at kMaxMotionSamples.
// Values sampled together, such as the points and the transform of one
// prim, take the larger count of the two.
//
// The value at a time. Between the two authored samples (τⱼ, vⱼ) and
// (τⱼ₊₁, vⱼ₊₁) that bracket a time t, the value is blend(vⱼ, vⱼ₊₁, w) with
// w = (t − τⱼ) / (τⱼ₊₁ − τⱼ) ∈ [0, 1]; before the first or after the last
// authored time it is held at that sample's value. `blend` is linear for
// points and the decomposed blend for transforms.
//
// A value whose resampled samples are all equal does not move: it keeps
// one, so that devices treat it as still and build no motion for it.

#ifndef UMBRA_DELEGATE_MOTION_SAMPLES_H_
#define UMBRA_DELEGATE_MOTION_SAMPLES_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The most motion samples a prim gets, whatever Hydra gives, and the
// capacity of the time sample arrays the delegate reads Hydra's samples
// into. A value with more is resampled down to this many and reported.
inline constexpr std::size_t kMaxMotionSamples = 16;

// Whether `shutter` spans an interval, open < close: whether there is
// motion blur. A shutter that is a single instant (both 0) renders the
// frame frozen.
[[nodiscard]] bool IsMotionBlurred(const host::Shutter& shutter);

// What sampling did with the motion of a prim, for the warnings that report
// it, from the least to the most severe: a prim's outcome is the most severe
// of its values'.
enum class MotionOutcome : std::uint8_t {
  // Sampled as given: still, or with at most kMaxMotionSamples samples.
  kSampled,
  // It has more than kMaxMotionSamples motion samples over the shutter, and
  // was resampled down to that many.
  kResampledDown,
  // Its topology changes within the shutter: it has its sample at the frame
  // alone, without blur.
  kTopologyChanges,
};

// A value sampled at times relative to the frame, in ascending order, as
// Hydra gives it: the samples within the shutter and those that bracket it.
template <typename T>
struct TimedSamples {
  // In frames relative to the frame, strictly ascending, float as Hydra
  // gives them.
  std::vector<float> times;
  // The value at each of `times`, as many as there are times.
  std::vector<T> values;
};

// How many motion samples a value gets, and whether it was resampled down.
struct MotionSampleCount {
  // n, from 1 (still) to kMaxMotionSamples; never 0.
  std::size_t count = 1;
  // kResampledDown when k + 2 exceeded kMaxMotionSamples and n was capped.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// How many motion samples a value sampled at `times` gets over `shutter`:
// the shutter's ends and as many as its times strictly within it, at most
// kMaxMotionSamples. With one time within a shutter centered on it, the
// middle sample is its value at that time. Its times at the ends count as the
// ends: Hydra gives the ends of the interval as sample times for some values,
// authored or not. One when there is no motion blur or a single sample.
[[nodiscard]] MotionSampleCount CountMotionSamples(
    std::span<const float> times, const host::Shutter& shutter);

// The count two values sampled together get, such as a prim's points and
// its transform: the larger, so that neither loses detail, with the more
// severe outcome.
[[nodiscard]] MotionSampleCount Merge(const MotionSampleCount& lhs,
                                      const MotionSampleCount& rhs);

// The time of sample `index` of `count` equally spaced over `shutter`,
// tᵢ = t₀ + i (t₁ − t₀) / (count − 1), in frames relative to the frame: the
// shutter's open for index 0 and its close for index count − 1. The frame
// itself, 0, when count is below 2.
[[nodiscard]] double UniformTime(const host::Shutter& shutter,
                                 std::size_t index, std::size_t count);

// The value of `samples` at `time`, blended by `blend` between the two
// samples that bracket it at the weight w of the description above; the
// first or the last sample outside them, held rather than extrapolated.
// `samples` is not empty. `blend(start, end, w)` returns T.
template <typename T, typename Blend>
T ValueAt(const TimedSamples<T>& samples, double time, const Blend& blend) {
  const auto after = std::ranges::upper_bound(
      samples.times, time, std::ranges::less{},
      [](float sample_time) { return static_cast<double>(sample_time); });
  // The index of the first sample strictly after `time`.
  const auto next =
      static_cast<std::size_t>(std::distance(samples.times.begin(), after));
  if (next == 0) {
    return samples.values.front();
  }
  if (next == samples.times.size()) {
    return samples.values.back();
  }
  const auto start = static_cast<double>(samples.times.at(next - 1));
  const auto end = static_cast<double>(samples.times.at(next));
  // Exactly on a sample: its value as it is, without a blend.
  if (time <= start) {
    return samples.values.at(next - 1);
  }
  return blend(samples.values.at(next - 1), samples.values.at(next),
               (time - start) / (end - start));
}

// The values of `samples` at `count` equally spaced times over `shutter`, by
// ValueAt at each UniformTime: the motion samples.
template <typename T, typename Blend>
std::vector<T> Resample(const TimedSamples<T>& samples,
                        const host::Shutter& shutter, std::size_t count,
                        const Blend& blend) {
  std::vector<T> resampled;
  resampled.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    resampled.push_back(
        ValueAt(samples, UniformTime(shutter, index, count), blend));
  }
  return resampled;
}

// Whether every sample of `samples` is as long as the first: whether the
// topology they give is the same throughout.
template <typename T>
bool HasSameSizes(const std::vector<T>& samples) {
  return std::ranges::all_of(samples, [&](const T& sample) {
    return sample.size() == samples.front().size();
  });
}

// `samples` cut down to their first when they are all equal: a value that
// does not move has one sample.
template <typename T>
void CollapseStill(std::vector<T>& samples) {
  if (samples.size() > 1 && std::ranges::all_of(samples, [&](const T& sample) {
        return sample == samples.front();
      })) {
    samples.resize(1);
  }
}

// A value's motion samples, equally spaced over the shutter, and what
// sampling did.
template <typename T>
struct Motion {
  // None when there is no motion blur or the value does not move; otherwise
  // at least two, the first at the shutter's open and the last at its close.
  // The caller then uses the value at the frame.
  std::vector<T> samples;
  // See MotionOutcome; kSampled when `samples` is empty.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The motion samples of a value sampled at `samples` over `shutter`,
// blended by `blend` between them: CountMotionSamples, Resample, then
// CollapseStill, which turns a value that does not move into none.
template <typename T, typename Blend>
Motion<T> MotionOf(const TimedSamples<T>& samples, const host::Shutter& shutter,
                   const Blend& blend) {
  const MotionSampleCount count = CountMotionSamples(samples.times, shutter);
  if (count.count < 2) {
    return {};
  }
  std::vector<T> resampled = Resample(samples, shutter, count.count, blend);
  CollapseStill(resampled);
  if (resampled.size() == 1) {
    return {};
  }
  return {.samples = std::move(resampled), .outcome = count.outcome};
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_MOTION_SAMPLES_H_
