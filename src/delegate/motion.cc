// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors

#include "motion.h"

#include <Imath/ImathFun.h>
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
#include <cmath>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "gf.h"
#include "host_copy.h"
#include "motion_samples.h"

namespace umbra::delegate::internal {
namespace {

// The least magnitude of the determinant of a transform's linear part that
// is not singular, as OpenUSD's GfMatrix4d::Factor takes it.
constexpr double kSingular = 1e-10;

// A transform as scale (with shear), rotation and translation, applied in
// that order to row vectors.
struct Decomposed {
  Imath::M33d stretch;
  Imath::Quatd rotation;
  Imath::V3d translation;
};

// The linear part of `transform`: its upper 3x3.
Imath::M33d LinearPart(const Imath::M44d& transform) {
  Imath::M33d linear;
  for (auto&& [target, source] :
       std::views::zip(std::span(linear.x), std::span(transform.x))) {
    std::ranges::copy(std::span(source).first<3>(), std::span(target).begin());
  }
  return linear;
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
std::optional<Decomposed> Decompose(const Imath::M44d& transform) {
  const Imath::M33d linear = LinearPart(transform);
  if (std::abs(linear.determinant()) < kSingular) {
    return std::nullopt;
  }
  Imath::M33d left;
  Imath::V3d singular(0.0);
  Imath::M33d right;
  Imath::jacobiSVD(linear, left, singular, right);
  Imath::M33d proper = left * right.transposed();
  if (proper.determinant() < 0.0) {
    proper *= -1.0;
  }
  return Decomposed{
      .stretch = linear * proper.transposed(),
      .rotation = Imath::extractQuat(Imath::M44d(proper, Imath::V3d(0.0))),
      .translation = transform.translation(),
  };
}

Imath::M44d Recompose(const Decomposed& parts) {
  return {parts.stretch * parts.rotation.toMatrix33(), parts.translation};
}

// `samples`, which Hydra gives, as Imath's.
TimedSamples<Imath::M44d> MatricesOf(
    const TimedSamples<pxr::GfMatrix4d>& samples) {
  TimedSamples<Imath::M44d> converted{.times = samples.times, .values = {}};
  converted.values.reserve(samples.values.size());
  for (const pxr::GfMatrix4d& value : samples.values) {
    converted.values.push_back(ImathOf(value));
  }
  return converted;
}

// Equally spaced samples, from 0 to 1, as timed samples.
TimedSamples<Imath::M44d> Unit(const TransformMotion& motion) {
  TimedSamples<Imath::M44d> samples;
  const std::size_t count = motion.size();
  for (std::size_t index = 0; index < count; ++index) {
    samples.times.push_back(count == 1 ? 0.0F
                                       : static_cast<float>(index) /
                                             static_cast<float>(count - 1));
  }
  samples.values = motion;
  return samples;
}

// `motion` resampled to `count` equally spaced samples.
TransformMotion ResampleUniform(const TransformMotion& motion,
                                std::size_t count) {
  if (motion.size() == count) {
    return motion;
  }
  return Resample(Unit(motion), host::Shutter{.open = 0.0, .close = 1.0}, count,
                  BlendTransforms);
}

}  // namespace

Imath::M44d BlendTransforms(const Imath::M44d& start, const Imath::M44d& end,
                            double weight) {
  if (start == end) {
    return start;
  }
  const std::optional<Decomposed> first = Decompose(start);
  const std::optional<Decomposed> last = Decompose(end);
  if (!first.has_value() || !last.has_value()) {
    return (start * (1.0 - weight)) + (end * weight);
  }
  // The shortest arc: q and -q are the same rotation.
  return Recompose({
      .stretch = (first->stretch * (1.0 - weight)) + (last->stretch * weight),
      .rotation =
          Imath::slerpShortestArc(first->rotation, last->rotation, weight),
      .translation =
          (first->translation * (1.0 - weight)) + (last->translation * weight),
  });
}

std::vector<Imath::M44d> BlendTransformArrays(
    const std::vector<Imath::M44d>& start, const std::vector<Imath::M44d>& end,
    double weight) {
  std::vector<Imath::M44d> blended;
  const std::size_t count = std::min(start.size(), end.size());
  blended.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    blended.push_back(BlendTransforms(start.at(index), end.at(index), weight));
  }
  return blended;
}

std::vector<Imath::V3f> BlendPoints(const std::vector<Imath::V3f>& start,
                                    const std::vector<Imath::V3f>& end,
                                    double weight) {
  const auto end_weight = static_cast<float>(weight);
  std::vector<Imath::V3f> blended;
  blended.reserve(std::min(start.size(), end.size()));
  for (const auto& [first, last] : std::views::zip(start, end)) {
    blended.push_back(Imath::lerp(first, last, end_weight));
  }
  return blended;
}

TransformMotion ComposeMotion(const TransformMotion& inner,
                              const TransformMotion& outer) {
  const std::size_t count = std::max(inner.size(), outer.size());
  const TransformMotion inner_samples = ResampleUniform(inner, count);
  const TransformMotion outer_samples = ResampleUniform(outer, count);
  TransformMotion composed;
  composed.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    composed.push_back(inner_samples.at(index) * outer_samples.at(index));
  }
  return composed;
}

TimedSamples<Imath::M44d> SampleTransform(pxr::HdSceneDelegate& delegate,
                                          const pxr::SdfPath& prim_id,
                                          const Imath::M44d& frame,
                                          const host::Shutter& shutter) {
  if (IsMotionBlurred(shutter)) {
    pxr::HdTimeSampleArray<pxr::GfMatrix4d, kMaxMotionSamples> sampled;
    delegate.SampleTransform(prim_id, static_cast<float>(shutter.open),
                             static_cast<float>(shutter.close), &sampled);
    TimedSamples<Imath::M44d> samples = MatricesOf(FromArray(sampled));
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

SampledTransform ResampleTransform(const TimedSamples<Imath::M44d>& samples,
                                   const Imath::M44d& frame,
                                   const host::Shutter& shutter) {
  Motion<Imath::M44d> motion = MotionOf(samples, shutter, BlendTransforms);
  if (motion.samples.empty()) {
    return {.motion = {frame}, .outcome = MotionOutcome::kSampled};
  }
  return {.motion = std::move(motion.samples), .outcome = motion.outcome};
}

SampledTransform SampleTransformMotion(pxr::HdSceneDelegate& delegate,
                                       const pxr::SdfPath& prim_id,
                                       const host::Shutter& shutter) {
  const Imath::M44d frame = ImathOf(delegate.GetTransform(prim_id));
  return ResampleTransform(SampleTransform(delegate, prim_id, frame, shutter),
                           frame, shutter);
}

Imath::M44d TransformAtFrame(const TransformMotion& motion,
                             const host::Shutter& shutter) {
  if (motion.empty()) {
    return {};
  }
  if (motion.size() == 1 || !IsMotionBlurred(shutter)) {
    return motion.front();
  }
  TimedSamples<Imath::M44d> samples{.times = {}, .values = motion};
  samples.times.reserve(motion.size());
  for (std::size_t index = 0; index < motion.size(); ++index) {
    samples.times.push_back(
        static_cast<float>(UniformTime(shutter, index, motion.size())));
  }
  return ValueAt(samples, 0.0, BlendTransforms);
}

}  // namespace umbra::delegate::internal
