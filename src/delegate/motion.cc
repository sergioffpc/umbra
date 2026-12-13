// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate reads motion from Hydra and interpolates
// transforms between motion samples. Motion blur, the polar decomposition
// and slerp: see src/delegate/motion.h.
//
// 1. SampleTransform asks Hydra for a prim's transform over the shutter,
//    which gives the authored samples within it and those that bracket it,
//    and converts them from Gf to umbra's transforms.
// 2. ResampleTransform reads them at the equally spaced times of the motion
//    samples (src/delegate/motion_samples.h), blending the two samples that
//    bracket each time by BlendTransforms.
// 3. BlendTransforms decomposes both transforms: the linear part's singular
//    value decomposition M₃ = U Σ Vᵀ gives the rotation R = U Vᵀ and the
//    stretch S = M₃ Rᵀ = U Σ Uᵀ, so that M₃ = S R. It blends S and t
//    linearly and R by shortest-arc slerp, and recomposes.
// 4. ComposeMotion brings two motions to a common count of samples by
//    resampling the one with fewer over a unit shutter, then multiplies
//    them sample by sample.

#include "motion.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathMatrixAlgo.h>
#include <Imath/ImathQuat.h>
#include <Imath/ImathVec.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include "gf.h"
#include "host_copy.h"
#include "motion_samples.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal {
namespace {

// The least magnitude of the determinant of a transform's linear part that
// is not singular, as OpenUSD's GfMatrix4d::Factor takes it.
constexpr double kSingular = 1e-10;

// A transform into `To` as scale (with shear), rotation and translation,
// applied in that order to row vectors: p ↦ p S R + t.
template <typename To>
struct Decomposed {
  // S: symmetric, U Σ Uᵀ, positive definite for a proper transform and
  // negative definite for a mirroring one, whose mirror it holds.
  Imath::M33d stretch;
  // R as a unit quaternion, a proper rotation (determinant +1).
  Imath::Quatd rotation;
  // t, the last row of the transform, in its units: how far it moves the
  // origin.
  math::Vectord<To> translation;
};

// The linear part of the transform whose numbers, row-major, are
// `numbers`: its upper 3 × 3, which holds its rotation, scale and shear,
// without the translation of its last row.
Imath::M33d LinearPart(const std::array<double, 16>& numbers) {
  return {
      numbers.at(0), numbers.at(1), numbers.at(2),  //
      numbers.at(4), numbers.at(5), numbers.at(6),  //
      numbers.at(8), numbers.at(9), numbers.at(10),
  };
}

// `transform` decomposed, or none when it is singular. Its rotation is the
// polar decomposition's, the closest to its linear part, from the linear
// part's singular value decomposition; a mirroring transform leaves an
// improper rotation, whose mirror goes into the stretch instead. It is the
// decomposition OpenUSD's GfMatrix4d::Factor makes, which motion blur
// blended with before Imath, so that a transform blends as it did. Imath
// has none: extractSHRT and extractAndRemoveScalingAndShear orthogonalize
// the axes in turn (Gram-Schmidt), whose rotation differs from the polar
// one under shear or non-uniform scale, and they throw on a singular
// transform unless told not to.
template <typename From, typename To>
std::optional<Decomposed<To>> Decompose(
    const math::Transformd<From, To>& transform) {
  const std::array<double, 16> numbers = math::RowMajor<double>(transform);
  const Imath::M33d linear = LinearPart(numbers);
  if (std::abs(linear.determinant()) < kSingular) {
    return std::nullopt;
  }
  Imath::M33d left;
  Imath::V3d singular(0.0);
  Imath::M33d right;
  Imath::jacobiSVD(linear, left, singular, right);
  // linear = U Σ Vᵀ, so U Vᵀ is the orthogonal matrix closest to it.
  Imath::M33d proper = left * right.transposed();
  // A mirror (determinant −1) is no rotation: negating a 3 × 3 flips its
  // determinant's sign, and the stretch below then takes the −1.
  if (proper.determinant() < 0.0) {
    proper *= -1.0;
  }
  return Decomposed<To>{
      .stretch = linear * proper.transposed(),
      .rotation = Imath::extractQuat(Imath::M44d(proper, Imath::V3d(0.0))),
      .translation = {numbers.at(12), numbers.at(13), numbers.at(14)},
  };
}

// The transform `parts` stand for: linear part S R, translation t. The
// inverse of Decompose; slerp keeps the quaternion unit, so R stays a
// rotation.
template <typename From, typename To>
math::Transformd<From, To> Recompose(const Decomposed<To>& parts) {
  const Imath::M33d linear = parts.stretch * parts.rotation.toMatrix33();
  const math::Vectord<To>& translation = parts.translation;
  const std::array<double, 16> numbers{
      linear.x[0][0],  linear.x[0][1],  linear.x[0][2],  0.0,  //
      linear.x[1][0],  linear.x[1][1],  linear.x[1][2],  0.0,  //
      linear.x[2][0],  linear.x[2][1],  linear.x[2][2],  0.0,  //
      translation.x(), translation.y(), translation.z(), 1.0,
  };
  return TransformOfRows<From, To>(numbers);
}

// `samples`, which Hydra gives, as transforms from `From` to `To`: the same
// times, each matrix converted by TransformOf, still in the stage's units.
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
// samples: a motion over the unit interval, which ResampleUniform reads at
// other counts. A single sample sits at 0.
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
// interval, blended by BlendTransforms; `motion` itself when it already has
// `count`. The interval's ends stay where they are, so only the samples in
// between are new.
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
  const std::optional<Decomposed<To>> first = Decompose(start);
  const std::optional<Decomposed<To>> last = Decompose(end);
  // Singular: no rotation to extract; element by element is all there is.
  if (!first.has_value() || !last.has_value()) {
    return math::Lerp(start, end, weight);
  }
  // The shortest arc: q and -q are the same rotation.
  return Recompose<From, To>({
      .stretch = (first->stretch * (1.0 - weight)) + (last->stretch * weight),
      .rotation =
          Imath::slerpShortestArc(first->rotation, last->rotation, weight),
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
    // A prim with no transform of its own gives no samples: it is still.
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
  // Place the samples back at their times within the shutter and read the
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

// The transforms the delegate samples and blends: a camera's, an object's
// and a light's into the world, and an instancer's, its instances' and
// their parts within the world (see src/delegate/instancer.h).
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
