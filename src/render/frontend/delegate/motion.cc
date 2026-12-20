// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate reads motion from Hydra and blends transforms
// between motion samples. Motion blur, the polar decomposition and slerp
// are in include/umbra/render/frontend/delegate/motion.h.
//
// 1. SampleTransform asks Hydra for a prim's transform over the shutter.
//    Hydra gives the authored samples within the shutter and the two that
//    bracket it. SampleTransform converts them from Gf to umbra's
//    transforms.
// 2. ResampleTransform reads them at the equally spaced times of the motion
//    samples (include/umbra/render/frontend/delegate/motion_samples.h).
//    BlendTransforms blends the two samples that bracket each time.
// 3. BlendTransforms decomposes both transforms by the polar decomposition
//    of the linear part M₃. The singular value decomposition M₃ = U Σ Vᵀ
//    gives the rotation R = U Vᵀ and the stretch S = M₃ Rᵀ = U Σ Uᵀ. Then
//    M₃ = S R. BlendTransforms blends S and t linearly, and R by
//    shortest-arc slerp. It then recomposes the transform.
// 4. ComposeMotion brings two motions to a common count of samples. It
//    resamples the one with fewer samples over a unit shutter. It then
//    multiplies the two sample by sample.

#include "umbra/render/frontend/delegate/motion.h"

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

#include "umbra/base/math/decomposition.h"
#include "umbra/base/math/rotation.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

// Hydra's `samples` as transforms from `From` to `To`. The times stay the
// same. TransformOf converts each matrix, still in the stage's units.
template <typename From, typename To>
TimedSamples<base::math::Transformd<From, To>> TransformsOf(
    const TimedSamples<pxr::GfMatrix4d>& samples) {
  TimedSamples<base::math::Transformd<From, To>> converted{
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
TimedSamples<base::math::Transformd<From, To>> Unit(
    const TransformMotion<From, To>& motion) {
  TimedSamples<base::math::Transformd<From, To>> samples;
  const std::size_t count = motion.size();
  for (std::size_t index = 0; index < count; ++index) {
    samples.times.emplace_back(count == 1 ? 0.0
                                          : static_cast<double>(index) /
                                                static_cast<double>(count - 1));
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
    const TransformMotion<From, To>& motion, MotionSamples count) {
  if (SamplesIn(motion) == count) {
    return motion;
  }
  return Resample(Unit(motion),
                  scene::Shutter{
                      .open = base::quantity::FrameOffset(0.0),
                      .close = base::quantity::FrameOffset(1.0),
                  },
                  count, BlendTransforms<From, To>);
}

}  // namespace

template <typename From, typename To>
base::math::Transformd<From, To> BlendTransforms(
    const base::math::Transformd<From, To>& start,
    const base::math::Transformd<From, To>& end, double weight) {
  if (start == end) {
    return start;
  }
  const std::optional<base::math::Decomposition<From, To, double>> first =
      base::math::Decompose(start);
  const std::optional<base::math::Decomposition<From, To, double>> last =
      base::math::Decompose(end);
  // A singular transform has no rotation to extract. The blend falls back to
  // element by element.
  if (!first.has_value() || !last.has_value()) {
    return base::math::Lerp(start, end, weight);
  }
  // Slerp takes the shortest arc, since q and −q are the same rotation.
  return base::math::Recompose<From, To, double>({
      .stretch = base::math::Lerp(first->stretch, last->stretch, weight),
      .rotation = base::math::Slerp(first->rotation, last->rotation, weight),
      .translation =
          (first->translation * (1.0 - weight)) + (last->translation * weight),
  });
}

template <typename From, typename To>
std::vector<base::math::Transformd<From, To>> BlendTransformArrays(
    const std::vector<base::math::Transformd<From, To>>& start,
    const std::vector<base::math::Transformd<From, To>>& end, double weight) {
  std::vector<base::math::Transformd<From, To>> blended;
  const std::size_t count = std::min(start.size(), end.size());
  blended.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    blended.push_back(BlendTransforms(start.at(index), end.at(index), weight));
  }
  return blended;
}

std::vector<base::math::Pointf<base::math::Object>> BlendPoints(
    const std::vector<base::math::Pointf<base::math::Object>>& start,
    const std::vector<base::math::Pointf<base::math::Object>>& end,
    double weight) {
  const auto end_weight = static_cast<float>(weight);
  std::vector<base::math::Pointf<base::math::Object>> blended;
  blended.reserve(std::min(start.size(), end.size()));
  for (const auto& [first, last] : std::views::zip(start, end)) {
    blended.push_back(base::math::Lerp(first, last, end_weight));
  }
  return blended;
}

template <typename From, typename Between, typename To>
TransformMotion<From, To> ComposeMotion(
    const TransformMotion<From, Between>& inner,
    const TransformMotion<Between, To>& outer) {
  const MotionSamples count = std::max(SamplesIn(inner), SamplesIn(outer));
  const TransformMotion<From, Between> inner_samples =
      ResampleUniform(inner, count);
  const TransformMotion<Between, To> outer_samples =
      ResampleUniform(outer, count);
  TransformMotion<From, To> composed;
  composed.reserve(count.Value());
  for (std::size_t index = 0; index < count.Value(); ++index) {
    // Row vectors: the inner transform applies first, then the outer.
    composed.push_back(inner_samples.at(index) * outer_samples.at(index));
  }
  return composed;
}

template <typename From, typename To>
TimedSamples<base::math::Transformd<From, To>> SampleTransform(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const base::math::Transformd<From, To>& frame,
    const scene::Shutter& shutter) {
  if (IsMotionBlurred(shutter)) {
    pxr::HdTimeSampleArray<pxr::GfMatrix4d, kMaxMotionSamples.Value()> sampled;
    delegate.SampleTransform(prim_id, HydraTimeOf(shutter.open),
                             HydraTimeOf(shutter.close), &sampled);
    TimedSamples<base::math::Transformd<From, To>> samples =
        TransformsOf<From, To>(FromArray(sampled));
    // A prim with no transform of its own gives no samples. It is still.
    if (!samples.values.empty()) {
      return samples;
    }
  }
  return {.times = {base::quantity::FrameOffset()}, .values = {frame}};
}

TimedSamples<pxr::VtValue> SamplePrimvar(pxr::HdSceneDelegate& delegate,
                                         const pxr::SdfPath& prim_id,
                                         const pxr::TfToken& name,
                                         const scene::Shutter& shutter) {
  pxr::HdTimeSampleArray<pxr::VtValue, kMaxMotionSamples.Value()> sampled;
  delegate.SamplePrimvar(prim_id, name, HydraTimeOf(shutter.open),
                         HydraTimeOf(shutter.close), &sampled);
  return FromArray(sampled);
}

template <typename From, typename To>
SampledTransform<From, To> ResampleTransform(
    const TimedSamples<base::math::Transformd<From, To>>& samples,
    const base::math::Transformd<From, To>& frame,
    const scene::Shutter& shutter) {
  Motion<base::math::Transformd<From, To>> motion =
      MotionOf(samples, shutter, BlendTransforms<From, To>);
  if (motion.samples.empty()) {
    return {.motion = {frame}, .outcome = MotionOutcome::kSampled};
  }
  return {.motion = std::move(motion.samples), .outcome = motion.outcome};
}

template <typename Space>
SampledTransform<Space, base::math::World> SampleTransformMotion(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const scene::Shutter& shutter) {
  const base::math::Transformd<Space, base::math::World> frame =
      TransformOf<Space, base::math::World>(delegate.GetTransform(prim_id));
  return ResampleTransform(SampleTransform(delegate, prim_id, frame, shutter),
                           frame, shutter);
}

template <typename From, typename To>
base::math::Transformd<From, To> TransformAtFrame(
    const TransformMotion<From, To>& motion, const scene::Shutter& shutter) {
  if (motion.empty()) {
    return {};
  }
  if (motion.size() == 1 || !IsMotionBlurred(shutter)) {
    return motion.front();
  }
  // Place the samples back at their times within the shutter. Then read the
  // motion at the frame, at no offset.
  TimedSamples<base::math::Transformd<From, To>> samples{
      .times = {},
      .values = motion,
  };
  samples.times.reserve(motion.size());
  const MotionSamples count = SamplesIn(motion);
  for (MotionSampleIndex index; index < MotionSampleIndex() + count; ++index) {
    samples.times.push_back(UniformTime(shutter, index, count));
  }
  return ValueAt(samples, base::quantity::FrameOffset(),
                 BlendTransforms<From, To>);
}

// The transforms the render delegate samples and blends. They are a
// camera's, an object's and a light's into the world. They are also an
// instancer's, its instances' and their parts' within the world (see
// include/umbra/render/frontend/delegate/instancer.h).
template base::math::Transformd<base::math::World, base::math::World>
BlendTransforms<base::math::World, base::math::World>(
    const base::math::Transformd<base::math::World, base::math::World>& start,
    const base::math::Transformd<base::math::World, base::math::World>& end,
    double weight);
template std::vector<
    base::math::Transformd<base::math::World, base::math::World>>
BlendTransformArrays<base::math::World, base::math::World>(
    const std::vector<
        base::math::Transformd<base::math::World, base::math::World>>& start,
    const std::vector<
        base::math::Transformd<base::math::World, base::math::World>>& end,
    double weight);
template TransformMotion<base::math::World, base::math::World>
ComposeMotion<base::math::World, base::math::World, base::math::World>(
    const TransformMotion<base::math::World, base::math::World>& inner,
    const TransformMotion<base::math::World, base::math::World>& outer);
template TransformMotion<base::math::Object, base::math::World>
ComposeMotion<base::math::Object, base::math::World, base::math::World>(
    const TransformMotion<base::math::Object, base::math::World>& inner,
    const TransformMotion<base::math::World, base::math::World>& outer);
template TransformMotion<base::math::Light, base::math::World>
ComposeMotion<base::math::Light, base::math::World, base::math::World>(
    const TransformMotion<base::math::Light, base::math::World>& inner,
    const TransformMotion<base::math::World, base::math::World>& outer);
template TimedSamples<
    base::math::Transformd<base::math::Camera, base::math::World>>
SampleTransform<base::math::Camera, base::math::World>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const base::math::Transformd<base::math::Camera, base::math::World>& frame,
    const scene::Shutter& shutter);
template TimedSamples<
    base::math::Transformd<base::math::World, base::math::World>>
SampleTransform<base::math::World, base::math::World>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const base::math::Transformd<base::math::World, base::math::World>& frame,
    const scene::Shutter& shutter);
template SampledTransform<base::math::Camera, base::math::World>
ResampleTransform<base::math::Camera, base::math::World>(
    const TimedSamples<
        base::math::Transformd<base::math::Camera, base::math::World>>& samples,
    const base::math::Transformd<base::math::Camera, base::math::World>& frame,
    const scene::Shutter& shutter);
template SampledTransform<base::math::World, base::math::World>
ResampleTransform<base::math::World, base::math::World>(
    const TimedSamples<
        base::math::Transformd<base::math::World, base::math::World>>& samples,
    const base::math::Transformd<base::math::World, base::math::World>& frame,
    const scene::Shutter& shutter);
template SampledTransform<base::math::Object, base::math::World>
SampleTransformMotion<base::math::Object>(pxr::HdSceneDelegate& delegate,
                                          const pxr::SdfPath& prim_id,
                                          const scene::Shutter& shutter);
template SampledTransform<base::math::Light, base::math::World>
SampleTransformMotion<base::math::Light>(pxr::HdSceneDelegate& delegate,
                                         const pxr::SdfPath& prim_id,
                                         const scene::Shutter& shutter);
template base::math::Transformd<base::math::Light, base::math::World>
TransformAtFrame<base::math::Light, base::math::World>(
    const TransformMotion<base::math::Light, base::math::World>& motion,
    const scene::Shutter& shutter);

}  // namespace umbra::render::frontend::delegate
