// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate reads motion from Hydra and blends transforms
// between motion samples. Motion blur, the polar decomposition and slerp
// are in src/delegate/motion.h.
//
// 1. SampleTransform asks Hydra for a prim's transform over the shutter.
//    Hydra gives the authored samples within the shutter and the two that
//    bracket it. SampleTransform converts them from Gf to umbra's
//    transforms.
// 2. ResampleTransform reads them at the equally spaced times of the motion
//    samples (src/delegate/motion_samples.h). BlendTransforms blends the two
//    samples that bracket each time.
// 3. BlendTransforms decomposes both transforms by the polar decomposition
//    of the linear part M₃. The singular value decomposition M₃ = U Σ Vᵀ
//    gives the rotation R = U Vᵀ and the stretch S = M₃ Rᵀ = U Σ Uᵀ. Then
//    M₃ = S R. BlendTransforms blends S and t linearly, and R by
//    shortest-arc slerp. It then recomposes the transform.
// 4. ComposeMotion brings two motions to a common count of samples. It
//    resamples the one with fewer samples over a unit shutter. It then
//    multiplies the two sample by sample.

#include "motion.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include "gf.h"
#include "host_copy.h"
#include "motion_samples.h"
#include "umbra/math/decomposition.h"
#include "umbra/math/rotation.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal {
namespace {

// Hydra's `samples` as transforms from `From` to `To`. The times stay the
// same. TransformOf converts each matrix, still in the stage's units.
template <typename From, typename To>
TimedSamples<math::Transformd<From, To>> TransformsOf(
    const TimedSamples<pxr::GfMatrix4d>& samples) {
  TimedSamples<math::Transformd<From, To>> converted{
      .times = samples.times,
      .values = {},
  };
  converted.values.reserve(samples.values.size());
  for (const pxr::GfMatrix4d& value : samples.values) {
    converted.values.push_back(TransformOf<From, To>(value));
  }
  return converted;
}

// `motion`'s samples placed at equally spaced times from 0 to 1, as timed
// samples. The result is a motion over the unit interval, which
// ResampleUniform reads at other counts. A single sample sits at 0.
template <typename From, typename To>
TimedSamples<math::Transformd<From, To>> Unit(
    const TransformMotion<From, To>& motion) {
  TimedSamples<math::Transformd<From, To>> samples;
  const std::size_t count = motion.size();
  for (std::size_t index = 0; index < count; ++index) {
    samples.times.push_back(count == 1 ? 0.0F
                                       : static_cast<float>(index) /
                                             static_cast<float>(count - 1));
  }
  samples.values = motion;
  return samples;
}

// `motion` resampled to `count` equally spaced samples over the same
// interval, blended by BlendTransforms. A `motion` that already has `count`
// samples comes back as it is. The interval's ends stay where they are, so
// only the samples between them are new.
template <typename From, typename To>
TransformMotion<From, To> ResampleUniform(
    const TransformMotion<From, To>& motion, std::size_t count) {
  if (motion.size() == count) {
    return motion;
  }
  return Resample(Unit(motion), host::Shutter{.open = 0.0, .close = 1.0}, count,
                  BlendTransforms<From, To>);
}

}  // namespace

template <typename From, typename To>
math::Transformd<From, To> BlendTransforms(
    const math::Transformd<From, To>& start,
    const math::Transformd<From, To>& end, double weight) {
  if (start == end) {
    return start;
  }
  const std::optional<math::Decomposition<From, To, double>> first =
      math::Decompose(start);
  const std::optional<math::Decomposition<From, To, double>> last =
      math::Decompose(end);
  // A singular transform has no rotation to extract. The blend falls back to
  // element by element.
  if (!first.has_value() || !last.has_value()) {
    return math::Lerp(start, end, weight);
  }
  // Slerp takes the shortest arc, since q and −q are the same rotation.
  return math::Recompose<From, To, double>({
      .stretch = math::Lerp(first->stretch, last->stretch, weight),
      .rotation = math::Slerp(first->rotation, last->rotation, weight),
      .translation =
          (first->translation * (1.0 - weight)) + (last->translation * weight),
  });
}

template <typename From, typename To>
std::vector<math::Transformd<From, To>> BlendTransformArrays(
    const std::vector<math::Transformd<From, To>>& start,
    const std::vector<math::Transformd<From, To>>& end, double weight) {
  std::vector<math::Transformd<From, To>> blended;
  const std::size_t count = std::min(start.size(), end.size());
  blended.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    blended.push_back(BlendTransforms(start.at(index), end.at(index), weight));
  }
  return blended;
}

std::vector<math::Pointf<math::Object>> BlendPoints(
    const std::vector<math::Pointf<math::Object>>& start,
    const std::vector<math::Pointf<math::Object>>& end, double weight) {
  const auto end_weight = static_cast<float>(weight);
  std::vector<math::Pointf<math::Object>> blended;
  blended.reserve(std::min(start.size(), end.size()));
  for (const auto& [first, last] : std::views::zip(start, end)) {
    blended.push_back(math::Lerp(first, last, end_weight));
  }
  return blended;
}

template <typename From, typename Between, typename To>
TransformMotion<From, To> ComposeMotion(
    const TransformMotion<From, Between>& inner,
    const TransformMotion<Between, To>& outer) {
  const std::size_t count = std::max(inner.size(), outer.size());
  const TransformMotion<From, Between> inner_samples =
      ResampleUniform(inner, count);
  const TransformMotion<Between, To> outer_samples =
      ResampleUniform(outer, count);
  TransformMotion<From, To> composed;
  composed.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    // Row vectors: the inner transform applies first, then the outer.
    composed.push_back(inner_samples.at(index) * outer_samples.at(index));
  }
  return composed;
}

template <typename From, typename To>
TimedSamples<math::Transformd<From, To>> SampleTransform(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const math::Transformd<From, To>& frame, const host::Shutter& shutter) {
  if (IsMotionBlurred(shutter)) {
    pxr::HdTimeSampleArray<pxr::GfMatrix4d, kMaxMotionSamples> sampled;
    delegate.SampleTransform(prim_id, static_cast<float>(shutter.open),
                             static_cast<float>(shutter.close), &sampled);
    TimedSamples<math::Transformd<From, To>> samples =
        TransformsOf<From, To>(FromArray(sampled));
    // A prim with no transform of its own gives no samples. It is still.
    if (!samples.values.empty()) {
      return samples;
    }
  }
  return {.times = {0.0F}, .values = {frame}};
}

TimedSamples<pxr::VtValue> SamplePrimvar(pxr::HdSceneDelegate& delegate,
                                         const pxr::SdfPath& prim_id,
                                         const pxr::TfToken& name,
                                         const host::Shutter& shutter) {
  pxr::HdTimeSampleArray<pxr::VtValue, kMaxMotionSamples> sampled;
  delegate.SamplePrimvar(prim_id, name, static_cast<float>(shutter.open),
                         static_cast<float>(shutter.close), &sampled);
  return FromArray(sampled);
}

template <typename From, typename To>
SampledTransform<From, To> ResampleTransform(
    const TimedSamples<math::Transformd<From, To>>& samples,
    const math::Transformd<From, To>& frame, const host::Shutter& shutter) {
  Motion<math::Transformd<From, To>> motion =
      MotionOf(samples, shutter, BlendTransforms<From, To>);
  if (motion.samples.empty()) {
    return {.motion = {frame}, .outcome = MotionOutcome::kSampled};
  }
  return {.motion = std::move(motion.samples), .outcome = motion.outcome};
}

template <typename Space>
SampledTransform<Space, math::World> SampleTransformMotion(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const host::Shutter& shutter) {
  const math::Transformd<Space, math::World> frame =
      TransformOf<Space, math::World>(delegate.GetTransform(prim_id));
  return ResampleTransform(SampleTransform(delegate, prim_id, frame, shutter),
                           frame, shutter);
}

template <typename From, typename To>
math::Transformd<From, To> TransformAtFrame(
    const TransformMotion<From, To>& motion, const host::Shutter& shutter) {
  if (motion.empty()) {
    return {};
  }
  if (motion.size() == 1 || !IsMotionBlurred(shutter)) {
    return motion.front();
  }
  // Place the samples back at their times within the shutter. Then read the
  // motion at the frame, time 0.
  TimedSamples<math::Transformd<From, To>> samples{
      .times = {},
      .values = motion,
  };
  samples.times.reserve(motion.size());
  for (std::size_t index = 0; index < motion.size(); ++index) {
    samples.times.push_back(
        static_cast<float>(UniformTime(shutter, index, motion.size())));
  }
  return ValueAt(samples, 0.0, BlendTransforms<From, To>);
}

// The transforms the render delegate samples and blends. They are a
// camera's, an object's and a light's into the world. They are also an
// instancer's, its instances' and their parts' within the world (see
// src/delegate/instancer.h).
template math::Transformd<math::World, math::World>
BlendTransforms<math::World, math::World>(
    const math::Transformd<math::World, math::World>& start,
    const math::Transformd<math::World, math::World>& end, double weight);
template std::vector<math::Transformd<math::World, math::World>>
BlendTransformArrays<math::World, math::World>(
    const std::vector<math::Transformd<math::World, math::World>>& start,
    const std::vector<math::Transformd<math::World, math::World>>& end,
    double weight);
template TransformMotion<math::World, math::World>
ComposeMotion<math::World, math::World, math::World>(
    const TransformMotion<math::World, math::World>& inner,
    const TransformMotion<math::World, math::World>& outer);
template TransformMotion<math::Object, math::World>
ComposeMotion<math::Object, math::World, math::World>(
    const TransformMotion<math::Object, math::World>& inner,
    const TransformMotion<math::World, math::World>& outer);
template TransformMotion<math::Light, math::World>
ComposeMotion<math::Light, math::World, math::World>(
    const TransformMotion<math::Light, math::World>& inner,
    const TransformMotion<math::World, math::World>& outer);
template TimedSamples<math::Transformd<math::Camera, math::World>>
SampleTransform<math::Camera, math::World>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const math::Transformd<math::Camera, math::World>& frame,
    const host::Shutter& shutter);
template TimedSamples<math::Transformd<math::World, math::World>>
SampleTransform<math::World, math::World>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const math::Transformd<math::World, math::World>& frame,
    const host::Shutter& shutter);
template SampledTransform<math::Camera, math::World>
ResampleTransform<math::Camera, math::World>(
    const TimedSamples<math::Transformd<math::Camera, math::World>>& samples,
    const math::Transformd<math::Camera, math::World>& frame,
    const host::Shutter& shutter);
template SampledTransform<math::World, math::World>
ResampleTransform<math::World, math::World>(
    const TimedSamples<math::Transformd<math::World, math::World>>& samples,
    const math::Transformd<math::World, math::World>& frame,
    const host::Shutter& shutter);
template SampledTransform<math::Object, math::World>
SampleTransformMotion<math::Object>(pxr::HdSceneDelegate& delegate,
                                    const pxr::SdfPath& prim_id,
                                    const host::Shutter& shutter);
template SampledTransform<math::Light, math::World>
SampleTransformMotion<math::Light>(pxr::HdSceneDelegate& delegate,
                                   const pxr::SdfPath& prim_id,
                                   const host::Shutter& shutter);
template math::Transformd<math::Light, math::World>
TransformAtFrame<math::Light, math::World>(
    const TransformMotion<math::Light, math::World>& motion,
    const host::Shutter& shutter);

}  // namespace umbra::delegate::internal
